#pragma once
#include"file_io.h"
#include"Slice.h"
#include"page.h"
#include"FixedBuffer.h"

#include<cstddef>
#include<cstdint>
#include<cstring>
#include<string>
#include<functional>

//先好日志 再改数据

//常量
inline constexpr uint32_t k_wal_magic = 0x314C4157u;//WAL1
inline constexpr uint32_t k_wal_version = 1u;

inline constexpr uint32_t k_wal_block = 512u;//预留

inline constexpr size_t k_wal_read_chunk = 4096u;
inline constexpr size_t k_wal_default_threshold = 4u * 1024u * 1024u;
inline constexpr uint32_t k_wal_max_body = k_page_size + 64u;//64u预留 可用来检查

using lsn_t = uint64_t;//日志序号
inline constexpr lsn_t k_lsn_none = 0;

using txn_id_t = uint64_t;//事务ID
inline constexpr txn_id_t k_txn_none = 0;

enum class wal_type :uint16_t
{
	invalid = 0,
	begin = 1,//事务开始
	commit = 2,//提交 事务才算做到位
	abort = 3,//回滚 事务失败
	page_update = 4,//物理重做
	checkpoint = 5,//检查点
	last = 6,//边界
};
inline const char* wal_type_name(wal_type t)
{
	switch (t)
	{
	case wal_type::begin:return "begin";
	case wal_type::commit:return"commit";
	case wal_type::abort:return "abort";
	case wal_type::page_update:return "page_update";
	case wal_type::checkpoint:return"checkpoint";
	case wal_type::last:return "last";
	default:return"invalid";
	}
}

//日志文件头
struct wal_file_header
{
	uint32_t magic;
	uint32_t version;
	uint32_t header_bytes;//k_wal_block = 512u
	uint32_t flags;
	uint64_t base_lsn;//第一条lsn
	uint64_t last_lsn;//已经落盘的最后一条 0是没有
	uint64_t record_count;//已经落盘的数量
	uint64_t write_off;//下一条记录写在哪里
	uint64_t reserved[4];//预留
};
static_assert(sizeof(wal_file_header) == 80, "日志文件头的大小必须为80B");

//每条日志固定头
struct wal_record_header
{
	uint64_t lsn;//日志号
	uint64_t txn;//事务号
	uint32_t page_id;//page_update才有意义 其余都没有意义 k_invalid_page
	uint32_t body_len;//本条日志后面多长的字节
	uint32_t crc;//校验和 crc+body 
	uint16_t type;//wal_type
	uint16_t flags;//预留
};
static_assert(sizeof(wal_record_header) == 32, "每条日志固定头的大小必须为32B");

//计算校验和 和page.h里面的一样
inline uint32_t wal_fnv1a(const void* data, size_t len, uint32_t seed = k_fnv_offset_basis)
{
	uint32_t h = seed;
	const unsigned char* p = static_cast<const unsigned char*>(data);
	for (size_t i = 0; i < len; i++)
	{
		h ^= static_cast<uint32_t>(p[i]);//异或
		h *= k_fnv_prime;
	}
	return h;
}
inline uint32_t wal_record_crc(const wal_record_header& rh, slice body)
{
	wal_record_header tem = rh;
	tem.crc = 0;
	uint32_t h = wal_fnv1a(&tem, sizeof(tem));//头和内容的物理地址不一致 算两次
	if (body.getlen() > 0 && body.getdate() != nullptr)
	{
		h = wal_fnv1a(body.getdate(), body.getlen(), h);
	}
	return h;
}

class wal
{
public:
	//计数器
	struct stat_t
	{
		uint64_t appends = 0;//append_*调用了几次
		uint64_t writes = 0;//落到file::wirte_all的次数
		uint64_t bytes_written = 0;//落到的字节
		uint64_t sync = 0;//flushfilebuffers调用了几次
		uint64_t reads = 0;//从文件读取的次数
		uint64_t bytes_read = 0;//读了多少字节
		uint64_t replayed = 0;//最近一次replay了几条
		uint64_t bad_tail = 0;//replay了几条坏的
	};
	//交给record看的记录
	struct record
	{
		lsn_t lsn = k_lsn_none;//日志号
		txn_id_t txn_id = k_txn_none;//事务号
		wal_type type = wal_type::invalid;//类型
		uint16_t flags = 0;//记录头的flags字段
		page_id pid = k_invalid_page;//page_update时用
		slice body;//body的视图
	};

	using replay_fn = std::function<bool(const record&)>;

	wal() = default;
	~wal() = default;
	wal(const wal&) = delete;
	wal& operator=(const wal&) = delete;

	void close()
	{
		f_.close();
		path_.clear();
	}

	bool create(const std::string& path)
	{
		//状态清零
		close();
		st_ = stat_t{};
		path_ = path;

		if (!f_.open(path, file_mode::create_always))
		{
			err_ = "create 文件无法打开： " + f_.last_err_text();
			return false;
		}

		//打开后 初始化
		hdr_ = wal_file_header{};
		hdr_.magic = k_wal_magic;
		hdr_.version = k_wal_version;
		hdr_.header_bytes = k_wal_block;
		hdr_.flags = 0;
		hdr_.base_lsn = 1;
		hdr_.last_lsn = k_lsn_none;
		hdr_.record_count = 0;
		hdr_.write_off = k_wal_block;

		base_lsn_ = 1;
		next_lsn_ = 1;
		pending_count_ = 0;
		pending_last_lsn_ = k_lsn_none;
		buf_.retrieve_all();
		rbuf_.retrieve_all();

		if (!write_header())
		{
			//err在函数中写了
			f_.close();
			return false;
		}
		if (!f_.sync())
		{
			err_ = "落盘失败：" + f_.last_err_text();
			f_.close();
			return false;
		}
		st_.sync++;
		return true;
	}

	bool open(const std::string& path)
	{
		//状态清零
		close();
		st_ = stat_t{};
		path_ = path;

		if (!f_.open(path, file_mode::read_write))
		{
			err_ = "open 文件无法打开： " + f_.last_err_text();
			return false;
		}

		if (!read_header())
		{
			err_ = "open 读文件头失败";
			f_.close();
			return false;
		}

		if (hdr_.magic != k_wal_magic || hdr_.version != k_wal_version)
		{
			err_ = "程序不支持其他程序";
			f_.close();
			return false;
		}

		if (hdr_.header_bytes != k_wal_block)
		{
			err_ = "文件头长度不认（版本不匹配？）";
			f_.close();
			return false;
		}

		base_lsn_ = (hdr_.base_lsn == 0 ? 1 : hdr_.base_lsn);
		pending_count_ = 0;
		pending_last_lsn_ = k_lsn_none;
		buf_.retrieve_all();
		rbuf_.retrieve_all();

		if (!scan_from_scratch())
		{
			err_ = "open 扫描文件失败";
			f_.close();
			return false;
		}

		return true;
	}

	//小工具
	bool valid()const { return f_.valid(); }
	const std::string& path()const { return path_; }
	const std::string& last_err()const { return err_; }
	const wal_file_header& header()const { return hdr_; }

	lsn_t base_lsn()const { return base_lsn_; }
	lsn_t next_lsn()const { return next_lsn_; }
	uint64_t record_count()const { return hdr_.record_count; }
	size_t pending_bytes()const { return buf_.readable_byte(); }

	size_t flush_threshold()const { return flush_threshold_; }
	void set_flush_threshold(size_t n) { flush_threshold_ = n; }

	const stat_t& stat()const { return st_; }
	void reset_stat() { st_ = stat_t{}; }

	//写 需要写到flush_threshold才能正常添加
	lsn_t append(wal_type t, txn_id_t txn, page_id pid, slice body)
	{
		if (!f_.valid())
		{
			err_ = "append 文件无法打开： " + f_.last_err_text();
			return k_lsn_none;
		}

		if (t == wal_type::invalid || t >= wal_type::last)
		{
			err_ = "非法类型";
			return k_lsn_none;
		}

		if (body.getlen() > static_cast<size_t>(k_wal_max_body))
		{
			err_ = "append 记录过大";
			return k_lsn_none;
		}

		if (body.getlen() > 0 && body.getdate() == nullptr)
		{
			err_ = "append body 指针为空但长度为非 0";
			return k_lsn_none;
		}

		if (flush_threshold_ > 0 && pending_bytes() >= flush_threshold_)
		{
			if (!flush()) { return k_lsn_none; }
		}

		//添加
		wal_record_header rh{};
		rh.type = static_cast<uint16_t>(t);
		rh.lsn = next_lsn_;
		rh.txn = txn;
		rh.page_id = pid;
		rh.body_len = static_cast<uint32_t>(body.getlen());
		rh.flags = 0;
		rh.crc = wal_record_crc(rh, body);

		buf_.append(reinterpret_cast<const char*>(&rh), sizeof(rh));
		if (body.getlen() > 0) { buf_.append(body.getdate(), body.getlen()); }

		next_lsn_++;
		pending_count_++;
		pending_last_lsn_ = rh.lsn;
		st_.appends++;
		return rh.lsn;
	}

	lsn_t append_begin(txn_id_t txn)
	{
		return append(wal_type::begin, txn, k_invalid_page, slice());
	}
	lsn_t append_commit(txn_id_t txn)
	{
		return append(wal_type::commit, txn, k_invalid_page, slice());
	}
	lsn_t append_abort(txn_id_t txn)
	{
		return append(wal_type::abort, txn, k_invalid_page, slice());
	}
	lsn_t append_checkpoint()
	{
		return append(wal_type::checkpoint, k_txn_none, k_invalid_page, slice(reinterpret_cast<const char*>(&hdr_.last_lsn), sizeof(uint64_t)));
	}
	lsn_t append_page_update(txn_id_t txn, page& p)
	{
		const lsn_t l = append(wal_type::page_update, txn, p.id(), slice(reinterpret_cast<const char*>(p.raw()), k_page_size));
		if (l == k_lsn_none) { return k_lsn_none; }
		p.set_lsn(static_cast<uint32_t>(l));
		return l;
	}

	bool flush()
	{
		if (!f_.valid())
		{
			err_ = "flush 文件打不开";
			return false;
		}

		const size_t n = buf_.readable_byte();
		if (n == 0) { return true; }

		const slice pending = buf_.peek();
		size_t put = 0;
		if (!f_.write_all(hdr_.write_off, pending.getdate(), pending.getlen(), &put) || put != pending.getlen())
		{
			err_ = "flush 落盘失败： " + f_.last_err_text();
			return false;
		}

		st_.writes++;
		st_.bytes_written += put;

		//记账
		hdr_.write_off += put;
		hdr_.record_count += pending_count_;
		if (pending_last_lsn_ != k_lsn_none) { hdr_.last_lsn = pending_last_lsn_; }

		pending_count_ = 0;
		pending_last_lsn_ = k_lsn_none;
		buf_.retrieve_all();

		return write_header();
	}

	//只有flush+flushbufferpool 再加这个sync才是真正落盘
	bool sync()
	{
		if (!flush()) { return false; }
		if (!f_.valid()) { return false; }
		if (!f_.sync())
		{
			err_ = "sync 落盘失败" + f_.last_err_text();
			return false;
		}
		st_.sync++;
		return true;
	}

	//读
	bool replay(const replay_fn& fn)
	{
		if (!f_.valid())
		{
			err_ = "replay 文件无法打开： " + f_.last_err_text();
			return false;
		}
		rbuf_.retrieve_all();

		uint64_t filled = k_wal_block;//跳过头
		uint64_t consumed = 0;
		const uint64_t fsize = f_.size();

		lsn_t last_good_lsn = k_lsn_none;
		uint64_t good_count = 0;
		st_.replayed = 0;
		st_.bad_tail = 0;

		for (;;)
		{
			//先读头
			while (rbuf_.readable_byte() < sizeof(wal_record_header) && filled < fsize)
			{
				if (!fill_read_buffer(filled, fsize)) { break; }
			}
			if (rbuf_.readable_byte() < sizeof(wal_record_header)) { break; }

			//把读到头拿出来
			wal_record_header rh{};
			std::memcpy(&rh, rbuf_.peek().getdate(), sizeof(rh));

			//筛选好坏
			if (rh.body_len > k_wal_max_body) { break; }
			if (rh.type == 0 || rh.type >= static_cast<uint16_t>(wal_type::last)) { break; }
			if (rh.lsn == k_lsn_none) { break; }
			if (rh.lsn < base_lsn_) { break; }
			if (rh.lsn <= last_good_lsn) { break; }

			//确保header body都有
			const size_t need = sizeof(wal_record_header) + static_cast<size_t>(rh.body_len);
			while (rbuf_.readable_byte() < need && filled < fsize)
			{
				if (!fill_read_buffer(filled, fsize)) { break; }
			}
			if (rbuf_.readable_byte() < need) { break; }

			//通过校验和判断
			const char* base = rbuf_.peek().getdate();
			const slice body(base + sizeof(wal_record_header), static_cast<size_t>(rh.body_len));
			if (rh.crc != wal_record_crc(rh, body)) { break; }

			const record r{ rh.lsn,rh.txn,static_cast<wal_type>(rh.type),rh.flags,rh.page_id,body };
			if (fn && !fn(r)) { break; }

			st_.replayed++;
			last_good_lsn = rh.lsn;
			good_count++;

			rbuf_.retrieve(need);
			consumed += need;
		}
		hdr_.write_off = k_wal_block + consumed;
		hdr_.record_count = good_count;
		hdr_.last_lsn = last_good_lsn;
		next_lsn_ = (last_good_lsn == k_lsn_none) ? base_lsn_ : last_good_lsn + 1;
		if (hdr_.write_off < fsize) { st_.bad_tail++; }
		return true;
	}

	//切掉没写完的
	bool truncate_tail()
	{
		if (!f_.valid())
		{
			err_ = "truncate_tail 无法打开文件： " + f_.last_err_text();
			return false;
		}

		if (f_.size() != hdr_.write_off)
		{
			if (!f_.set_size(hdr_.write_off))
			{
				err_ = "尾部截断失败： " + f_.last_err_text();
				return false;
			}
		}
		return write_header();
	}

	bool reset()
	{
		if (!f_.valid())
		{
			err_ = "reset 文件无法打开： " + f_.last_err_text();
			return false;
		}

		//把写缓冲里的记录先落盘，保证"已经发给上层的 LSN"都真的在文件里
		if (!flush()) { return false; }

		const lsn_t nxt = next_lsn_;
		hdr_.base_lsn = nxt;
		hdr_.last_lsn = k_lsn_none;
		hdr_.record_count = 0;
		hdr_.write_off = k_wal_block;
		base_lsn_ = nxt;

		if (!write_header()) { return false; }
		if (!f_.sync())
		{
			err_ = "reset 落盘失败： " + f_.last_err_text();
			return false;
		}
		st_.sync++;

		if (f_.size() != k_wal_block)
		{
			if (!f_.set_size(k_wal_block))
			{
				err_ = "reset 收缩失败： " + f_.last_err_text();
				return false;
			}
			if (!f_.sync())
			{
				err_ = "reset 落盘失败： " + f_.last_err_text();
				return false;
			}
			st_.sync++;
		}
		return true;
	}

	//扫描入口
	bool scan_from_scratch()
	{
		return replay(replay_fn());
	}

private:
	//从filled fsize读到缓冲
	bool fill_read_buffer(uint64_t& filled, uint64_t fsize)
	{
		if (filled > fsize) { return true; }//已经读完了

		uint64_t want = fsize - filled;
		if (want > k_wal_read_chunk) { want = k_wal_read_chunk; }

		char tmp[k_wal_read_chunk];
		size_t got = 0;
		const bool ok = f_.read_exact(filled, tmp, static_cast<size_t>(want), &got);

		if (got > 0)
		{
			st_.reads++;
			st_.bytes_read += got;
			rbuf_.append(tmp, got);
			filled += got;
		}
		return ok && got > 0;
	}

	//从文件读头
	bool read_header()
	{
		char block[k_wal_block];
		size_t got = 0;
		if (!f_.read_exact(0, block, sizeof(block), &got) || got != sizeof(block))
		{
			return false;
		}
		st_.reads++;
		st_.bytes_read += got;
		std::memcpy(&hdr_, block, sizeof(hdr_));//写到hdr_
		return true;
	}

	//向文件写头
	bool write_header()
	{
		if (!f_.valid()) { return false; }//空间不够

		char block[k_wal_block];
		std::memset(block, 0, sizeof(block));
		std::memcpy(block, &hdr_, sizeof(hdr_));

		size_t put = 0;
		if (!f_.write_all(0, block, sizeof(block), &put) || put != sizeof(block))
		{
			err_ = "写文件头失败" + f_.last_err_text();
			return false;
		}
		st_.writes++;
		st_.bytes_written += put;
		return true;
	}

	file f_;//直接对象 
	std::string path_; //WAL文件路径
	wal_file_header hdr_{};//文件头副本

	fixedbuffer buf_{ 64 * 1024 };//写缓冲
	fixedbuffer rbuf_{ 64 * 1024 };//读缓冲

	lsn_t base_lsn_ = 1;//第一条记录的lsn
	lsn_t next_lsn_ = 1;//下一条
	uint64_t pending_count_ = 0;//缓冲里面的还有几条
	lsn_t pending_last_lsn_ = k_lsn_none;//缓冲里面的最后一条
	size_t flush_threshold_ = k_wal_default_threshold;//字节达到就刷盘

	std::string err_;//最近一次错误信息
	stat_t st_{};//计数器
};

inline bool wal_redo_page(page& target, const wal::record& r)
{
	if (r.type != wal_type::page_update) { return false; }
	if (r.body.getlen() != static_cast<size_t>(k_page_size)) { return false; }
	if (!target.id_is(r.pid)) { return false; }
	if (static_cast<uint32_t>(r.lsn) <= target.lsn()) { return true; }//做过了

	std::memcpy(target.raw(), r.body.getdate(), k_page_size);
	target.set_lsn(static_cast<uint32_t>(r.lsn));
	return true;
}

inline bool wal_protect_page(wal& w, page& p, file& data)
{
	if (w.append_page_update(k_txn_none, p) == k_lsn_none) { return false; }
	if (!w.sync()) { return false; }
	return data.write_page(p);
}