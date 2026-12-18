#pragma once
#include"database.h"
#include"win_header.h"
#include"timer.h"

#include<cstddef>
#include<cstdint>
#include<cstdio>
#include<cstring>
#include<string>
#include<vector>

class store
{
public:
	static constexpr size_t k_max_name = 64;//用户名上限
	static constexpr size_t k_max_nick = 64;//昵称上限
	static constexpr size_t k_max_subject = 512;//主题上限
	static constexpr size_t k_body_chunk = 1024;//正文一块多少字节
	static constexpr size_t k_max_body_chunks = 128;//最多几块 正文上限
	static constexpr size_t k_max_body = k_body_chunk * k_max_body_chunks;
	static constexpr size_t k_max_recipients = 64;//单封邮件收件人上限
	static constexpr size_t k_max_attach = 16;//单封邮件最多几个附件
	static constexpr size_t k_max_attach_name = 200;//附件文件名上限
	static constexpr size_t k_max_attach_mime = 128;//附件类型串上限
	static constexpr size_t k_max_attach_size = 8u * 1024u * 1024u;//单个附件上限 8MB
	static constexpr size_t k_max_attach_chunks = k_max_attach_size / k_body_chunk;//附件最多切几块
	static constexpr size_t k_mail_id_len = 24;//邮件 id 固定 24 位十六进制
	static constexpr size_t k_chunk_seq_len = 8;//块号固定 8 位十六进制
	static constexpr char k_sep = '\x01';//键里的分段符

	// ---------------- 表定义（7 张表 + 1 张归属索引）----------------
	//	键 = 前缀 + 主键。所有扫描都是"扫一段前缀 + 上界"，不做全表扫，
	//
	//	 前缀  表          编码      键                                   值
	//	 u:    账号        结构化    u:<归一化名>                          name/key/pass/nick/created_ms/disabled
	//	 m:    邮件元数据   结构化    m:<24位id>                            id/from/subject/ts_ms/body_size/chunk_count[/atts]
	//	 d:    收件箱      结构化    d:<用户名>\x01<24位id>                   mail_id/from/to/subject/ts_ms/body_size/attach_count/read
	//	 s:    发件箱      结构化    s:<用户名>\x01<24位id>                   与 d: 同构（encode/decode 共用一对函数）
	//	 a:    附件元数据   结构化    a:<aid>                               aid/name/mime/size/chunk_count
	//	 b:    正文块      裸字节    b:<24位id>\x01<块号8位hex>               正文切片
	//	 c:    附件内容块   裸字节    c:<aid>\x01<块号8位hex>                  附件切片
	//	 o:    附件归属    裸字符串  o:<aid>                               建槽人的归一化名

	static constexpr const char* k_user_prefix = "u:";
	static constexpr const char* k_mail_prefix = "m:";
	static constexpr const char* k_body_prefix = "b:";
	static constexpr const char* k_deliver_prefix = "d:";
	static constexpr const char* k_sent_prefix = "s:";
	static constexpr const char* k_attach_prefix = "a:";
	static constexpr const char* k_ablob_prefix = "c:";
	static constexpr const char* k_attach_own_prefix = "o:";

	//账号
	struct user_rec
	{
		std::string name;//原样用户名
		std::string key;//归一化后的用户名
		std::string pass;//password_hash 产出的存档串
		std::string nick;//昵称
		uint64_t created_ms = 0;//注册时间
		bool disabled = false;//停用标记
	};
	//邮件
	struct mail_rec
	{
		std::string id;//邮件id
		std::string from;//发件人 key
		std::string subject;//邮件主题
		std::string body;//正文原文（存原文，显示时才净化）
		uint64_t ts_ms = 0;
		size_t body_size = 0;//正文字节数
		size_t chunk_count = 0;//正文切成几块（库里存的字段，不是算出来的）
		std::vector<std::string> atts;//附件组
	};
	//列表
	struct box_item
	{
		std::string mail_id;//列表id
		std::string from;//发件人 key
		std::string to;//收件箱里 = 自己；发件箱里 = 收件人列表（逗号分隔）
		std::string subject;//主题
		uint64_t ts_ms = 0;
		size_t body_size = 0;//主题+正文的字节数（列表页显示大小用）
		size_t attach_count = 0;//附件个数
		bool read = false;//是否已读
		bool sent = false;//是否从发件箱
	};
	//发送结果
	struct send_result
	{
		std::string mail_id;//邮件id
		size_t delivered = 0;//实际投递了几个收件人（去重之后）
		size_t chunks = 0;//正文切了几块
		size_t batches = 0;//提交了几个事务（正常情况应该是 1）
	};
	//附件
	struct attach_rec
	{
		std::string aid;//附件id
		std::string name;//文件名（原样存，显示时过 sanitizer）
		std::string mime;//内容类型
		uint64_t size = 0;//字节数
		size_t chunk_count = 0;//切成几块
	};

	bool open(const std::string& data_path, const std::string& wal_path, bool fresh)
	{
		err_.clear();
		if (!db_.open(data_path, wal_path, fresh))
		{
			err_ = "store::open 数据库打开失败：" + db_.last_err();
			return false;
		}
		return true;
	}
	bool open(const std::string& data_path, const std::string& wal_path)
	{
		err_.clear();
		if (!db_.open(data_path, wal_path))
		{
			err_ = "store::open 数据库打开失败：" + db_.last_err();
			return false;
		}
		return true;
	}
	bool close() { return db_.close(); }
	bool is_open() const { return db_.is_open(); }

	database& db() { return db_; }
	const database& db() const { return db_; }

	//注册
	bool create_user(const std::string& name, const std::string& pass_stored,
		const std::string& nick, uint64_t now_ms)
	{
		err_.clear();

		std::string key;
		if (!norm_name(name, key))
		{
			err_ = "user 用户名不合法";
			return false;
		}

		if (!looks_stored(pass_stored))
		{
			err_ = "user 口令存档串不像 password_hash 的产物";
			return false;
		}

		const std::string k = std::string(k_user_prefix) + key;
		if (db_.exist(k))
		{
			err_ = "user 用户名已被占用";
			return false;
		}

		user_rec u;
		u.name = name;
		u.key = key;
		u.pass = pass_stored;
		u.nick = nick.empty() ? name : nick;
		u.created_ms = now_ms;
		u.disabled = false;

		std::string v;
		enc_user(u, v);
		if (!db_.put(k, v))
		{
			err_ = "user 写入失败：" + db_.last_err();
			return false;
		}
		return true;
	}

	//取账号 不分大小写
	bool get_user(const std::string& name, user_rec& out) const
	{
		err_.clear();
		out = user_rec();

		std::string key;
		if (!norm_name(name, key))
		{
			err_ = "get_user 用户名不合法";
			return false;
		}

		std::string v;
		if (!db_.get(std::string(k_user_prefix) + key, v))
		{
			err_ = "get_user 没有这个人";
			return false;
		}
		if (!dec_user(sl_(v), out))
		{
			err_ = "get_user 记录损坏";
			return false;
		}
		return true;
	}

	bool user_exists(const std::string& name) const
	{
		std::string key;
		if (!norm_name(name, key)) { return false; }
		return db_.exist(std::string(k_user_prefix) + key);
	}

	//用户名合法性
	static bool valid_name(const std::string& name)
	{
		std::string key;
		return norm_name(name, key);
	}

	// 改口令存档串（改密码）。
	bool set_user_pass(const std::string& name, const std::string& pass_stored)
	{
		err_.clear();
		if (!looks_stored(pass_stored))
		{
			err_ = "set_user_pass 口令存档串不合法";
			return false;
		}

		std::string key;
		if (!norm_name(name, key))
		{
			err_ = "set_user_pass 用户名不合法";
			return false;
		}

		const std::string k = std::string(k_user_prefix) + key;
		std::string v;
		if (!db_.get(k, v))
		{
			err_ = "set_user_pass 没有这个人";
			return false;
		}

		user_rec u;
		if (!dec_user(sl_(v), u))
		{
			err_ = "set_user_pass 记录损坏";
			return false;
		}
		u.pass = pass_stored;

		std::string nv;
		enc_user(u, nv);
		if (!db_.upsert(k, nv))
		{
			err_ = "set_user_pass 写入失败：" + db_.last_err();
			return false;
		}
		return true;
	}

	bool set_user_nick(const std::string& name, const std::string& nick)
	{
		err_.clear();
		if (nick.size() > k_max_nick)
		{
			err_ = "set_user_nick 昵称太长";
			return false;
		}

		std::string key;
		if (!norm_name(name, key))
		{
			err_ = "set_user_nick 用户名不合法";
			return false;
		}

		const std::string k = std::string(k_user_prefix) + key;
		std::string v;
		if (!db_.get(k, v))
		{
			err_ = "set_user_nick 没有这个人";
			return false;
		}

		user_rec u;
		if (!dec_user(sl_(v), u))
		{
			err_ = "set_user_nick 记录损坏";
			return false;
		}
		u.nick = nick;

		std::string nv;
		enc_user(u, nv);
		if (!db_.upsert(k, nv))
		{
			err_ = "set_user_nick 写入失败：" + db_.last_err();
			return false;
		}
		return true;
	}

	// 列出所有账号（调试 / 后台用）
	bool list_users(std::vector<user_rec>& out)
	{
		err_.clear();
		out.clear();

		const std::string pre = k_user_prefix;
		std::string hi = pre;
		hi.push_back('\x7f');

		bool bad = false;
		db_.scan(sl_(pre), sl_(hi),
			[&](slice k, slice v) -> bool
			{
				(void)k;
				user_rec u;
				if (!dec_user(v, u)) { bad = true; return false; }
				out.push_back(std::move(u));
				return true;
			});

		if (bad)
		{
			out.clear();
			err_ = "list_users 记录损坏";
			return false;
		}
		return true;
	}

	// 发信
	bool send_mail(const std::string& from, const std::vector<std::string>& to,
		const std::string& subject, const std::string& body,
		uint64_t now_ms, send_result* out,
		const std::vector<std::string>& atts = std::vector<std::string>())
	{
		err_.clear();
		if (out != nullptr) { *out = send_result(); }

		std::string fkey;
		if (!norm_name(from, fkey)) { err_ = "send 发件人不合法"; return false; }
		if (!db_.exist(std::string(k_user_prefix) + fkey)) { err_ = "send 发件人不存在"; return false; }

		if (to.empty()) { err_ = "send 没有收件人"; return false; }
		if (to.size() > k_max_recipients) { err_ = "send 收件人太多"; return false; }
		if (subject.size() > k_max_subject) { err_ = "send 主题太长"; return false; }
		if (body.size() > k_max_body) { err_ = "send 正文太长"; return false; }
		if (atts.size() > k_max_attach) { err_ = "send 附件太多"; return false; }

		for (size_t i = 0; i < atts.size(); i++)
		{
			if (!is_hex_id(atts[i])) { err_ = "send 附件 id 不合法"; return false; }
			if (!db_.exist(attach_key(atts[i]))) { err_ = "send 附件不存在：" + atts[i]; return false; }

			std::string own;
			if (db_.get(attach_own_key(atts[i]), own) && own != fkey)
			{
				err_ = "send 附件不属于你：" + atts[i];
				return false;
			}
		}

		// 收件人：归一化 + 去重（同一个人写两遍只算一封）
		std::vector<std::string> rcpts;
		rcpts.reserve(to.size());
		for (size_t i = 0; i < to.size(); i++)
		{
			std::string k;
			if (!norm_name(to[i], k)) { err_ = "send 收件人不合法：" + to[i]; return false; }

			bool dup = false;
			for (size_t j = 0; j < rcpts.size(); j++) { if (rcpts[j] == k) { dup = true; break; } }
			if (!dup) { rcpts.push_back(k); }
		}

		// 存在性：有一个不存在就整封拒
		for (size_t i = 0; i < rcpts.size(); i++)
		{
			if (!db_.exist(std::string(k_user_prefix) + rcpts[i]))
			{
				err_ = "send 收件人不存在：" + rcpts[i];
				return false;
			}
		}

		// 邮件 id：倒序时间 + 随机。撞车概率极低，撞了就换一个（最多试 8 次）。
		std::string mid;
		if (!new_mail_id(now_ms, mid)) { err_ = "send 随机数生成失败"; return false; }
		for (int t = 0; t < 8 && db_.exist(std::string(k_mail_prefix) + mid); t++)
		{
			if (!new_mail_id(now_ms, mid)) { err_ = "send 随机数生成失败"; return false; }
		}
		if (db_.exist(std::string(k_mail_prefix) + mid)) { err_ = "send 邮件 id 冲突"; return false; }

		// 一行要写多少个事务：把行数直接当 chunk 传给 put_many ⇒ 只提交一个事务。
		// （put_many 默认按 100 条切块，一封带附件的信行数很容易越过去，
		//   那就可能"信写进去了、一半人没收到"。）
		const size_t nchunks = (body.size() + k_body_chunk - 1) / k_body_chunk;
		const size_t msize = subject.size() + body.size();

		std::vector<database::row> rows;
		rows.reserve(nchunks + rcpts.size() + 2);

		// 1) 邮件元数据
		{
			mail_rec m;
			m.id = mid;
			m.from = fkey;
			m.subject = subject;
			m.ts_ms = now_ms;
			m.body_size = body.size();
			m.chunk_count = nchunks;
			m.atts = atts;

			std::string v;
			enc_meta(m, v);
			rows.push_back(database::row(std::string(k_mail_prefix) + mid, v));
		}

		// 2) 正文分块
		for (size_t c = 0; c < nchunks; c++)
		{
			const size_t off = c * k_body_chunk;
			rows.push_back(database::row(chunk_key(mid, c), body.substr(off, chunk_len(body.size(), c))));
		}

		// 3) 发件箱
		{
			std::string tos;
			for (size_t i = 0; i < rcpts.size(); i++)
			{
				if (i != 0) { tos += ','; }
				tos += rcpts[i];
			}

			box_item b;
			b.mail_id = mid;
			b.from = fkey;
			b.to = tos;
			b.subject = subject;
			b.ts_ms = now_ms;
			b.body_size = msize;
			b.attach_count = atts.size();
			b.read = true;//自己发出去的，对自己当然算"已读"

			std::string v;
			enc_box(b, v);
			rows.push_back(database::row(sent_key(fkey, mid), v));
		}

		// 4) 每个收件人一条投递记录
		for (size_t i = 0; i < rcpts.size(); i++)
		{
			box_item b;
			b.mail_id = mid;
			b.from = fkey;
			b.to = rcpts[i];
			b.subject = subject;
			b.ts_ms = now_ms;
			b.body_size = msize;
			b.attach_count = atts.size();
			b.read = false;

			std::string v;
			enc_box(b, v);
			rows.push_back(database::row(deliver_key(rcpts[i], mid), v));
		}

		database::batch_result br;
		if (!db_.put_many(rows, rows.size(), &br))
		{
			err_ = "send 写入失败：" + db_.last_err();
			return false;
		}

		if (out != nullptr)
		{
			out->mail_id = mid;
			out->delivered = rcpts.size();
			out->chunks = nchunks;
			out->batches = br.batches;
		}
		return true;
	}

	//读信
	bool get_mail(const std::string& mail_id, mail_rec& out)
	{
		err_.clear();
		out = mail_rec();

		if (!is_mail_id(mail_id))
		{
			err_ = "get_mail 邮件 id 不合法";
			return false;
		}

		std::string v;
		if (!db_.get(std::string(k_mail_prefix) + mail_id, v))
		{
			err_ = "get_mail 没有这封信";
			return false;
		}
		if (!dec_meta(sl_(v), out))
		{
			err_ = "get_mail 元数据损坏";
			return false;
		}

		out.body.clear();
		if (out.chunk_count == 0)
		{
			if (out.body_size != 0)
			{
				err_ = "get_mail 元数据与正文不一致（说好的正文找不到了）";
				return false;
			}
			return true;
		}

		const std::string base = std::string(k_body_prefix) + mail_id;
		const std::string pre = base + std::string(1, k_sep);
		std::string hi = base;
		hi.push_back('\x02');

		out.body.reserve(out.body_size);

		bool bad = false;
		size_t got = 0;
		uint64_t expect = 0;
		db_.scan(sl_(pre), sl_(hi),
			[&](slice k, slice val) -> bool
			{
				uint64_t seq = 0;
				if (!parse_chunk_seq(k, pre.size(), seq)) { bad = true; return false; }
				if (seq != expect) { bad = true; return false; }
				if (val.getlen() > k_body_chunk) { bad = true; return false; }

				if (val.getlen() > 0) { out.body.append(val.getdate(), val.getlen()); }
				got += val.getlen();
				expect++;
				return true;
			});

		if (bad) { out.body.clear(); err_ = "get_mail 正文块损坏"; return false; }
		if (expect != static_cast<uint64_t>(out.chunk_count) || got != out.body_size)
		{
			out.body.clear();
			err_ = "get_mail 正文不完整（块数或长度对不上）";
			return false;
		}
		return true;
	}

	//收件箱
	bool list_inbox(const std::string& user, std::vector<box_item>& out, size_t max_items = 0)
	{
		return list_box(k_deliver_prefix, user, out, max_items);
	}
	//发件箱
	bool list_sent(const std::string& user, std::vector<box_item>& out, size_t max_items = 0)
	{
		return list_box(k_sent_prefix, user, out, max_items);
	}

	//未读数
	bool count_unread(const std::string& user, size_t& unread)
	{
		err_.clear();
		unread = 0;

		std::string ukey;
		if (!norm_name(user, ukey))
		{
			err_ = "count 用户名不合法";
			return false;
		}

		const std::string base = std::string(k_deliver_prefix) + ukey;
		const std::string pre = base + std::string(1, k_sep);
		std::string hi = base;
		hi.push_back('\x02');

		std::string tmp;
		bool bad = false;

		db_.scan(sl_(pre), sl_(hi),
			[&](slice, slice val) -> bool
			{
				freader r(val.getdate(), val.getlen());

				for (int i = 0; i < 7; i++)
				{
					if (!r.next(tmp)) { bad = true; return false; }
				}

				bool rd = false;
				if (!r.next_bool(rd)) { bad = true; return false; }
				if (!rd) { unread++; }
				return true;
			});

		if (bad)
		{
			err_ = "count 记录损坏";
			return false;
		}
		return true;
	}

	//改状态
	bool set_read(const std::string& user, const std::string& mail_id, bool read)
	{
		err_.clear();

		std::string ukey;
		if (!norm_name(user, ukey))
		{
			err_ = "set_read 用户名不合法";
			return false;
		}
		if (!is_mail_id(mail_id))
		{
			err_ = "set_read 邮件 id 不合法";
			return false;
		}

		const std::string k = deliver_key(ukey, mail_id);
		std::string v;
		if (!db_.get(k, v))
		{
			err_ = "set_read 收件箱里没有这封信";
			return false;
		}

		box_item b;
		if (!dec_box(sl_(v), b))
		{
			err_ = "set_read 记录损坏";
			return false;
		}
		if (b.read == read) { return true; }

		b.read = read;
		std::string nv;
		enc_box(b, nv);
		if (!db_.upsert(k, nv))
		{
			err_ = "set_read 写入失败：" + db_.last_err();
			return false;
		}
		return true;
	}

	//删信
	bool delete_from_inbox(const std::string& user, const std::string& mail_id)
	{
		err_.clear();

		std::string ukey;
		if (!norm_name(user, ukey))
		{
			err_ = "delete 用户名不合法";
			return false;
		}
		if (!is_mail_id(mail_id))
		{
			err_ = "delete 邮件 id 不合法";
			return false;
		}

		if (!db_.del(deliver_key(ukey, mail_id)))
		{
			err_ = "delete 收件箱里没有这封信";
			return false;
		}
		return true;
	}

	//取条目
	bool get_box_item(const std::string& user, const std::string& mail_id, bool sent, box_item& out) const
	{
		err_.clear();
		out = box_item();

		std::string ukey;
		if (!norm_name(user, ukey))
		{
			err_ = "get_box_item 用户名不合法";
			return false;
		}
		if (!is_mail_id(mail_id))
		{
			err_ = "get_box_item 邮件 id 不合法";
			return false;
		}

		const std::string k = sent ? sent_key(ukey, mail_id) : deliver_key(ukey, mail_id);
		std::string v;
		if (!db_.get(k, v))
		{
			err_ = "get_box_item 不在这个箱子里";
			return false;
		}
		if (!dec_box(sl_(v), out))
		{
			err_ = "get_box_item 记录损坏";
			return false;
		}
		return true;
	}

	static constexpr size_t k_upload_slice = 256u * 1024u;//前端一片传多少字节

	//建附件槽
	bool create_attachment(const std::string& name, const std::string& mime,
		uint64_t total_size, std::string& aid, const std::string& owner = std::string())
	{
		err_.clear();
		aid.clear();

		if (name.empty() || name.size() > k_max_attach_name)
		{
			err_ = "attach 文件名不合法（1~200 字节）";
			return false;
		}
		if (mime.size() > k_max_attach_mime)
		{
			err_ = "attach 类型串太长";
			return false;
		}
		if (total_size > k_max_attach_size)
		{
			err_ = "attach 文件太大（上限 8MB）";
			return false;
		}

		std::string id;
		if (!new_hex_id(id))
		{
			err_ = "attach 随机数生成失败";
			return false;
		}

		attach_rec a;
		a.aid = id;
		a.name = name;
		a.mime = mime.empty() ? std::string("application/octet-stream") : mime;
		if (!header_safe(a.mime)) { a.mime = "application/octet-stream"; }
		a.size = total_size;
		a.chunk_count = 0;

		std::string v;
		enc_attach(a, v);

		std::vector<database::row> rows;
		rows.push_back(database::row(attach_key(id), v));
		if (!owner.empty())
		{
			std::string okey;
			if (!norm_name(owner, okey))
			{
				err_ = "attach 属主名不合法";
				return false;
			}
			rows.push_back(database::row(attach_own_key(id), okey));
		}

		database::batch_result br;
		if (!db_.put_many(rows, rows.size(), &br))
		{
			err_ = "attach 建立失败：" + db_.last_err();
			return false;
		}

		aid = id;
		return true;
	}

	//边收边写
	bool put_attachment_data(const std::string& aid, size_t first_chunk,
		const char* data, size_t len, size_t& next_chunk, const std::string& owner = std::string())
	{
		err_.clear();
		next_chunk = first_chunk;

		if (!is_hex_id(aid))
		{
			err_ = "attach aid 不合法";
			return false;
		}
		if (data == nullptr && len != 0)
		{
			err_ = "attach 参数错";
			return false;
		}
		if (len == 0) { return true; }
		if (len > k_upload_slice)
		{
			err_ = "attach 一片太大了";
			return false;
		}

		std::string meta;
		if (!db_.get(attach_key(aid), meta))
		{
			err_ = "attach 没有这个 aid";
			return false;
		}

		attach_rec a;
		if (!dec_attach(sl_(meta), a))
		{
			err_ = "attach 元数据损坏";
			return false;
		}
		if (!own_ok(aid, owner)) { return false; }

		const size_t nch = (len + k_body_chunk - 1) / k_body_chunk;
		if (first_chunk + nch > k_max_attach_chunks)
		{
			err_ = "attach 超过块数上限";
			return false;
		}

		std::vector<database::row> rows;
		rows.reserve(nch);
		for (size_t i = 0; i < nch; i++)
		{
			const size_t off = i * k_body_chunk;
			rows.push_back(database::row(ablob_key(aid, first_chunk + i), std::string(data + off, chunk_len(len, i))));
		}

		database::batch_result br;
		if (!db_.put_many(rows, rows.size(), &br))
		{
			err_ = "attach 写入失败：" + db_.last_err();
			return false;
		}
		next_chunk = first_chunk + nch;
		return true;
	}

	//收尾
	bool seal_attachment(const std::string& aid, uint64_t real_size,
		const std::string& owner = std::string())
	{
		err_.clear();
		if (!is_hex_id(aid))
		{
			err_ = "seal aid 不合法";
			return false;
		}
		if (real_size > k_max_attach_size)
		{
			err_ = "seal 文件太大";
			return false;
		}

		std::string meta;
		if (!db_.get(attach_key(aid), meta))
		{
			err_ = "seal 没有这个 aid";
			return false;
		}

		attach_rec a;
		if (!dec_attach(sl_(meta), a))
		{
			err_ = "seal 元数据损坏";
			return false;
		}
		if (!own_ok(aid, owner)) { return false; }

		const std::string base = std::string(k_ablob_prefix) + aid;
		const std::string pre = base + std::string(1, k_sep);
		std::string hi = base;
		hi.push_back('\x02');

		bool bad = false;
		uint64_t expect = 0;
		uint64_t got = 0;
		db_.scan(sl_(pre), sl_(hi),
			[&](slice k, slice v) -> bool
			{
				uint64_t seq = 0;
				if (!parse_chunk_seq(k, pre.size(), seq))
				{
					bad = true;
					return false;
				}
				if (seq != expect)
				{
					bad = true;
					return false;
				}
				if (v.getlen() > k_body_chunk)
				{
					bad = true;
					return false;
				}

				got += v.getlen();
				expect++;
				return true;
			});

		if (bad)
		{
			err_ = "seal 附件块损坏";
			return false;
		}
		if (got != real_size)
		{
			err_ = "seal 附件长度对不上（块拼起来不是这个字节数）";
			return false;
		}

		a.size = real_size;
		a.chunk_count = static_cast<size_t>(expect);

		std::string nv;
		enc_attach(a, nv);
		if (!db_.upsert(attach_key(aid), nv))
		{
			err_ = "seal 写入失败：" + db_.last_err();
			return false;
		}
		return true;
	}

	//读附件元数据
	bool get_attachment(const std::string& aid, attach_rec& out)
	{
		err_.clear();
		out = attach_rec();

		if (!is_hex_id(aid))
		{
			err_ = "attach aid 不合法";
			return false;
		}

		std::string v;
		if (!db_.get(attach_key(aid), v))
		{
			err_ = "attach 没有这个附件";
			return false;
		}
		if (!dec_attach(sl_(v), out))
		{
			err_ = "attach 元数据损坏";
			return false;
		}
		return true;
	}

	//读一块
	bool get_attachment_chunk(const std::string& aid, size_t chunk_index, std::string& out)
	{
		err_.clear();
		out.clear();

		if (!is_hex_id(aid))
		{
			err_ = "attach aid 不合法";
			return false;
		}
		if (!db_.get(ablob_key(aid, chunk_index), out))
		{
			err_ = "attach 没有这一块";
			return false;
		}
		return true;
	}

	uint64_t size() const { return db_.size(); }
	std::string stats_text() const { return "keys=" + std::to_string(size()); }
	static bool normalize_user(const std::string& in, std::string& out) { return norm_name(in, out); }
	const std::string& last_err() const { return err_; }

private:
	//给定p len读取器
	struct freader
	{
		const char* p = nullptr;//指向对象
		size_t n = 0;//对象长度
		size_t pos = 0;//读的位置

		freader() = default;
		freader(const char* d, size_t len) : p(d), n(len) {}

		//5:alice 先读长度 读到: 再读值
		//支持string
		bool next(std::string& out)
		{
			out.clear();
			if (p == nullptr || pos >= n) { return false; }
			if (p[pos] < '0' || p[pos] > '9') { return false; }//一开始就应该是数字开头

			size_t v = 0;//读到的长度
			//是数字的时候
			while (pos < n && p[pos] >= '0' && p[pos] <= '9')
			{
				v = v * 10 + static_cast<size_t>(p[pos] - '0');
				if (v > (static_cast<size_t>(1) << 30)) { return false; }//字段不可能 >1GB
				pos++;
			}
			if (pos >= n || p[pos] != ':') { return false; }
			pos++;//跳过:
			if (v > n - pos) { return false; }

			out.assign(p + pos, v);
			pos += v;
			return true;
		}

		//支持数字
		bool next_u64(uint64_t& out)
		{
			std::string s;
			if (!next(s)) { return false; }
			if (s.empty() || s.size() > 20) { return false; }

			uint64_t r = 0;
			for (size_t i = 0; i < s.size(); i++)
			{
				if (s[i] < '0' || s[i] > '9') { return false; }
				r = r * 10 + static_cast<uint64_t>(s[i] - '0');
			}
			out = r;
			return true;
		}

		//next_u64读出来的转为size_t
		bool next_size(size_t& out)
		{
			uint64_t v = 0;
			if (!next_u64(v)) { return false; }
			out = static_cast<size_t>(v);
			return true;
		}

		//要求字段内容是0或1
		bool next_bool(bool& out)
		{
			std::string s;
			if (!next(s)) { return false; }
			if (s.size() != 1 || (s[0] != '0' && s[0] != '1')) { return false; }
			out = (s[0] == '1');
			return true;
		}
	};

	//按照 5:slice 拼成
	static void put_field(std::string& out, const std::string& s)
	{
		out += std::to_string(s.size());
		out += ':';
		out += s;
	}
	static void put_u64(std::string& out, uint64_t v) { put_field(out, std::to_string(v)); }
	static void put_bool(std::string& out, bool b) { put_field(out, b ? "1" : "0"); }

	static slice sl_(const std::string& s) { return slice(s.data(), s.size()); }

	//	记录编解码
	static void enc_user(const user_rec& u, std::string& out)
	{
		out.clear();
		put_field(out, u.name);
		put_field(out, u.key);
		put_field(out, u.pass);
		put_field(out, u.nick);
		put_u64(out, u.created_ms);
		put_bool(out, u.disabled);
	}
	static bool dec_user(slice v, user_rec& out)
	{
		freader r(v.getdate(), v.getlen());
		out = user_rec();

		//要按照同样的顺序
		if (!r.next(out.name)) { return false; }
		if (!r.next(out.key)) { return false; }
		if (!r.next(out.pass)) { return false; }
		if (!r.next(out.nick)) { return false; }
		if (!r.next_u64(out.created_ms)) { return false; }
		if (!r.next_bool(out.disabled)) { return false; }
		return true;
	}

	// 元数据：不含正文（正文在 b: 表里），也不含附件内容（附件在 c: 表里）
	static void enc_meta(const mail_rec& m, std::string& out)
	{
		out.clear();

		put_field(out, m.id);
		put_field(out, m.from);
		put_field(out, m.subject);
		put_u64(out, m.ts_ms);
		put_u64(out, static_cast<uint64_t>(m.body_size));
		put_u64(out, static_cast<uint64_t>(m.chunk_count));
		put_u64(out, static_cast<uint64_t>(m.atts.size()));
		for (size_t i = 0; i < m.atts.size(); i++) { put_field(out, m.atts[i]); }
	}
	static bool dec_meta(slice v, mail_rec& out)
	{
		freader r(v.getdate(), v.getlen());
		out = mail_rec();

		//同理
		if (!r.next(out.id)) { return false; }
		if (!r.next(out.from)) { return false; }
		if (!r.next(out.subject)) { return false; }
		if (!r.next_u64(out.ts_ms)) { return false; }
		if (!r.next_size(out.body_size)) { return false; }
		if (!r.next_size(out.chunk_count)) { return false; }

		size_t na = 0;
		if (r.next_size(na))
		{
			if (na > k_max_attach) { return false; }
			out.atts.reserve(na);
			for (size_t i = 0; i < na; i++)
			{
				std::string a;
				if (!r.next(a)) { return false; }
				if (!is_hex_id(a)) { return false; }//判断是不是合法的aid
				out.atts.push_back(std::move(a));
			}
		}
		return true;
	}

	static void enc_box(const box_item& b, std::string& out)
	{
		out.clear();
		put_field(out, b.mail_id);
		put_field(out, b.from);
		put_field(out, b.to);
		put_field(out, b.subject);
		put_u64(out, b.ts_ms);
		put_u64(out, static_cast<uint64_t>(b.body_size));
		put_u64(out, static_cast<uint64_t>(b.attach_count));
		put_bool(out, b.read);
	}
	static bool dec_box(slice v, box_item& out)
	{
		freader r(v.getdate(), v.getlen());
		out = box_item();
		if (!r.next(out.mail_id)) { return false; }

		if (!key_part_ok(out.mail_id)) { return false; }
		if (!r.next(out.from)) { return false; }
		if (!r.next(out.to)) { return false; }
		if (!r.next(out.subject)) { return false; }
		if (!r.next_u64(out.ts_ms)) { return false; }
		if (!r.next_size(out.body_size)) { return false; }
		if (!r.next_size(out.attach_count)) { return false; }
		if (!r.next_bool(out.read)) { return false; }
		return true;
	}

	// 附件元数据
	static void enc_attach(const attach_rec& a, std::string& out)
	{
		out.clear();
		put_field(out, a.aid);
		put_field(out, a.name);
		put_field(out, a.mime);
		put_u64(out, a.size);
		put_u64(out, static_cast<uint64_t>(a.chunk_count));
	}
	static bool dec_attach(slice v, attach_rec& out)
	{
		freader r(v.getdate(), v.getlen());
		out = attach_rec();
		if (!r.next(out.aid)) { return false; }

		if (!key_part_ok(out.aid)) { return false; }
		if (!r.next(out.name)) { return false; }
		if (!r.next(out.mime)) { return false; }
		if (!r.next_u64(out.size)) { return false; }
		if (!r.next_size(out.chunk_count)) { return false; }
		return true;
	}

	//键的构造

	//用户名归一化 统一小写
	static bool norm_name(const std::string& in, std::string& out)
	{
		out.clear();
		if (in.empty() || in.size() > k_max_name) { return false; }

		for (size_t i = 0; i < in.size(); i++)
		{
			const unsigned char c = static_cast<unsigned char>(in[i]);
			if (c >= 'A' && c <= 'Z') { out.push_back(static_cast<char>(c - 'A' + 'a')); continue; }
			if (c >= 'a' && c <= 'z') { out.push_back(static_cast<char>(c)); continue; }
			if (c >= '0' && c <= '9') { out.push_back(static_cast<char>(c)); continue; }
			if (c == '.' || c == '_' || c == '+' || c == '-') { out.push_back(static_cast<char>(c)); continue; }
			return false;
		}
		if (out[0] == '.') { return false; }
		return true;
	}

	//检测不像password_hash的存档串
	static bool looks_stored(const std::string& s)
	{
		if (s.size() < 16) { return false; }
		size_t dollars = 0;
		for (size_t i = 0; i < s.size(); i++)
		{
			const char c = s[i];
			if (c == '$') { dollars++; continue; }
			if (c == '\0' || c == '\r' || c == '\n') { return false; }
		}
		return dollars >= 4;
	}

	//键
	static std::string deliver_key(const std::string& ukey, const std::string& mail_id)
	{
		std::string k = std::string(k_deliver_prefix) + ukey;
		k.push_back(k_sep);
		k += mail_id;
		return k;
	}
	static std::string sent_key(const std::string& ukey, const std::string& mail_id)
	{
		std::string k = std::string(k_sent_prefix) + ukey;
		k.push_back(k_sep);
		k += mail_id;
		return k;
	}
	static std::string chunk_key(const std::string& mail_id, size_t seq)
	{
		std::string k = std::string(k_body_prefix) + mail_id;
		k.push_back(k_sep);
		k += seq_hex(seq);
		return k;
	}
	//附件不需要块号
	static std::string attach_key(const std::string& aid)
	{
		return std::string(k_attach_prefix) + aid;
	}
	static std::string attach_own_key(const std::string& aid)
	{
		return std::string(k_attach_own_prefix) + aid;
	}

	//核对附件归属 aid是否属于owner
	bool own_ok(const std::string& aid, const std::string& owner) const
	{
		if (owner.empty()) { return true; }

		std::string own;
		if (!db_.get(attach_own_key(aid), own)) { return true; }//老附件没有记录

		std::string okey;
		if (!norm_name(owner, okey)) { err_ = "attach 属主名不合法"; return false; }
		if (own != okey) { err_ = "attach 不属于你：" + aid; return false; }
		return true;
	}
	//附件键构造
	static std::string ablob_key(const std::string& aid, size_t chunk)
	{
		std::string k = std::string(k_ablob_prefix) + aid;
		k.push_back(k_sep);
		k += seq_hex(chunk);
		return k;
	}

	//小工具
	//十六进制转十进制
	static int hex_val(char c)
	{
		if (c >= '0' && c <= '9') { return c - '0'; }
		if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
		return -1;
	}
	//符不符合十六进制
	static bool is_hex_c(char c) { return hex_val(c) >= 0; }

	//时间倒序编码
	static std::string rev_hex(uint64_t ts_ms)
	{
		const uint64_t r = ~ts_ms;//倒序
		char buf[17] = {};
		std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(r));//r转为16位小写十六进制
		return std::string(buf, 16);
	}

	//块号固定为8位十六进制
	static std::string seq_hex(size_t seq)
	{
		char buf[9] = {};
		std::snprintf(buf, sizeof(buf), "%08llx", static_cast<unsigned long long>(seq));//8位
		return std::string(buf, 8);
	}

	// 响应头值是否安全
	static bool header_safe(const std::string& s)
	{
		for (size_t i = 0; i < s.size(); i++)
		{
			const unsigned char c = static_cast<unsigned char>(s[i]);
			if (c == '\r' || c == '\n' || c == 0) { return false; }
		}
		return true;
	}

	//键片段合法性
	static bool key_part_ok(const std::string& s)
	{
		if (s.empty() || s.size() > 4096) { return false; }
		for (size_t i = 0; i < s.size(); i++)
		{
			const unsigned char c = static_cast<unsigned char>(s[i]);
			if (c == k_sep || c == 0x02 || c < 0x20 || c == 0x7f) { return false; }//不能有分隔符和控制字符
		}
		return true;
	}

	//id检查
	static bool is_hex_id(const std::string& id)
	{
		if (id.size() != k_mail_id_len) { return false; }
		for (size_t i = 0; i < id.size(); i++)
		{
			if (!is_hex_c(id[i])) { return false; }
		}
		return true;
	}

	// 从键尾解析出块号
	static bool parse_chunk_seq(slice k, size_t off, uint64_t& out)//off是块号在键的起始位置
	{
		if (k.getlen() != off + k_chunk_seq_len) { return false; }

		uint64_t seq = 0;
		for (size_t i = 0; i < k_chunk_seq_len; i++)
		{
			const int d = hex_val(k.getdate()[off + i]);
			if (d < 0) { return false; }
			seq = (seq << 4) | static_cast<uint64_t>(d);//腾出16进制的空间
		}
		out = seq;
		return true;
	}

	//第i块该切多长
	static size_t chunk_len(size_t total, size_t i)
	{
		const size_t off = i * k_body_chunk;//已经切了的
		if (off >= total) { return 0; }
		const size_t n = total - off;
		return (n > k_body_chunk) ? k_body_chunk : n;
	}
	//id是否合法
	static bool is_mail_id(const std::string& id) { return is_hex_id(id); }

	//随机id 附件aid用
	static bool new_hex_id(std::string& out)
	{
		unsigned char r[(k_mail_id_len + 1) / 2] = {};
		if (!BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, r, sizeof(r), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
		{
			out.clear();
			return false;
		}

		static const char* k_hex = "0123456789abcdef";
		out.clear();
		out.reserve(k_mail_id_len);
		for (size_t i = 0; i < sizeof(r); i++)
		{
			out.push_back(k_hex[(r[i] >> 4) & 0x0fu]);
			out.push_back(k_hex[r[i] & 0x0fu]);
		}
		return true;
	}
	//邮件id=倒序时间16位+随机8位
	static bool new_mail_id(uint64_t now_ms, std::string& out)
	{
		unsigned char r[4] = {};
		if (!BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, r, sizeof(r), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
		{
			out.clear();
			return false;
		}

		static const char* k_hex = "0123456789abcdef";

		out = rev_hex(now_ms);

		for (size_t i = 0; i < sizeof(r); i++)
		{
			out.push_back(k_hex[(r[i] >> 4) & 0x0fu]);
			out.push_back(k_hex[r[i] & 0x0fu]);
		}
		return true;
	}

	//列表页的公共扫描
	bool list_box(const char* prefix, const std::string& user, std::vector<box_item>& out, size_t max_items)
	{
		err_.clear();
		out.clear();

		std::string ukey;
		if (!norm_name(user, ukey)) { err_ = "list 用户名不合法"; return false; }

		const std::string base = std::string(prefix) + ukey;
		const std::string pre = base + std::string(1, k_sep);
		std::string hi = base;
		hi.push_back('\x02');

		bool bad = false;
		db_.scan(sl_(pre), sl_(hi),
			[&](slice k, slice v) -> bool
			{
				(void)k;
				box_item b;
				if (!dec_box(v, b)) { bad = true; return false; }
				b.sent = (std::strcmp(prefix, k_sent_prefix) == 0);
				out.push_back(std::move(b));
				if (max_items != 0 && out.size() >= max_items) { return false; }//凑够了就提前停
				return true;
			});

		if (bad)
		{
			out.clear();
			err_ = "list 记录损坏";
			return false;
		}
		return true;
	}

	database db_;
	mutable std::string err_;
};