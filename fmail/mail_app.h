#pragma once
//		POST /api/register		注册
//		POST /api/login			登录
//		GET  /api/inbox			收件箱列表
//		POST /api/send			发信
//		GET  /api/mail/:id		邮件详情
//		POST /api/attach/new	上传附件（建槽）
//		POST /api/attach/put	上传附件（收一片，边收边写）
//		POST /api/attach/seal	上传附件（收尾）
//		GET  /api/attach/:mid/:idx	下载附件
//		GET  /api/search		搜索
//	外加：/api/me、/api/unread、/api/read、/api/delete、/api/logout

#include"http_server.h"
#include"app_context.h"
#include"store.h"
#include"session.h"
#include"rate_limiter.h"
#include"password_hash.h"
#include"sanitizer.h"
#include"thread_loop.h"
#include"timer.h"
#include"web_pages.h"

#include<algorithm>
#include<chrono>
#include<cstdio>
#include<cstring>
#include<memory>
#include<set>
#include<string>
#include<utility>
#include<vector>

class mail_app
{
public:
	struct options
	{
		uint16_t port = 8080;//端口号
		std::string data_path = "fmail.db";
		std::string wal_path = "fmail.wal";
		bool fresh = false;//true=每次都从空库开始
		size_t workers = 4;//线程数
		bool log_requests = false;//请求日志开关
		size_t max_body = 8u * 1024u * 1024u;//单条请求上限
		uint64_t request_deadline_ms = 15000;//一条请求从开始收到收完的总时限
		size_t max_conns = 1024;//最大并发连接数
		size_t auto_checkpoint_bytes = database::k_default_auto_checkpoint;//自动checkpoint
	};

	mail_app() = default;
	~mail_app() { close(); }
	mail_app(const mail_app&) = delete;
	mail_app& operator=(const mail_app&) = delete;

	//开关
	bool start(const options& o)
	{
		opt_ = o;
		err_.clear();

		if (db_.is_open()) { err_ = "mail_app 已经启动了"; return false; }

		const bool opened = o.fresh
			? db_.open(o.data_path, o.wal_path, true)
			: db_.open(o.data_path, o.wal_path);
		if (!opened)
		{
			err_ = "打开数据库失败：" + db_.last_err();
			return false;
		}

		db_.db().set_auto_checkpoint(o.auto_checkpoint_bytes);

		pool_.reset(new thread_pool(o.workers == 0 ? 4 : o.workers, 4096));
		if (!pool_->start())
		{
			err_ = "工人线程起不来";
			pool_.reset();
			db_.close();
			return false;
		}

		http_server::options ho;
		ho.server_name = "fmail/1.0";
		ho.log_requests = o.log_requests;
		ho.max_body = o.max_body;
		ho.idle_timeout_ms = 60000;
		ho.request_deadline_ms = o.request_deadline_ms;
		ho.max_conns = o.max_conns;

		srv_.reset(new http_server(ho));

		ctx_.db = &db_;
		ctx_.sess = &sess_;
		ctx_.limit = &limit_;
		ctx_.pool = pool_.get();
		ctx_.loop = &srv_->loop();

		if (!srv_->open_wakeup())
		{
			err_ = "唤醒管道建立失败（异步登录需要它）";
			pool_.reset();
			srv_.reset();
			db_.close();
			return false;
		}

		srv_->routes().set_context(&ctx_);
		register_routes();

		if (!srv_->listen_on(o.port))
		{
			err_ = "监听端口失败：" + std::to_string(o.port);
			pool_.reset();
			srv_.reset();
			db_.close();
			return false;
		}
		return true;
	}

	void close()
	{
		//工人手上的活算完要post回event_loop
		if (pool_) { pool_.reset(); }
		if (srv_) { srv_->stop(); srv_.reset(); }
		if (db_.is_open()) { db_.close(); }
	}

	bool run_once(int timeout_ms = 200)
	{
		if (!srv_) { return false; }
		srv_->run_once(timeout_ms);
		return true;
	}
	void run(int timeout_ms = 1000)
	{
		if (srv_) { srv_->run(timeout_ms); }
	}
	void stop()
	{
		if (srv_) { srv_->stop(); }
	}

	bool is_open()const { return db_.is_open(); }
	uint16_t port()const { return srv_ ? srv_->port() : 0; }
	const std::string& last_err()const { return err_; }

	store& db() { return db_; }
	session& sess() { return sess_; }
	rate_limiter& limit() { return limit_; }
	http_server* server() { return srv_.get(); }

	std::string stats_text()const
	{
		std::string o = "port=" + std::to_string(port());
		o += " keys=" + std::to_string(db_.size());
		o += " " + sess_.stats_text();
		o += " " + limit_.stats_text();
		if (srv_) { o += " " + srv_->stats_text(); }
		return o;
	}

private:
	//大写转小写
	static char lc(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

	//墙钟毫秒
	static uint64_t wall_ms()
	{
		return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>
			(std::chrono::system_clock::now().time_since_epoch()).count());
	}

	//JSON字符串转义
	static std::string jesc(const std::string& s)
	{
		std::string o;
		o.reserve(s.size() + 16);
		for (size_t i = 0; i < s.size(); i++)
		{
			const unsigned char c = static_cast<unsigned char>(s[i]);
			switch (c)
			{
			case '"':  o += "\\\""; break;
			case '\\': o += "\\\\"; break;
			case '\b': o += "\\b"; break;
			case '\f': o += "\\f"; break;
			case '\n': o += "\\n"; break;
			case '\r': o += "\\r"; break;
			case '\t': o += "\\t"; break;
			default:
				if (c < 0x20)
				{
					char b[8] = {};
					std::snprintf(b, sizeof(b), "\\u%04x", static_cast<unsigned>(c));
					o += b;
				}
				else { o.push_back(static_cast<char>(c)); }
			}
		}
		return o;
	}
	//json转义后添加双引号 保证合法
	static std::string jstr(const std::string& s) { return "\"" + jesc(s) + "\""; }

	//UTF-8
	//给定字符串和位置i，从i开始的一个占有几个字节
	static size_t utf8_char_len(const std::string& s, size_t i)
	{
		const unsigned char c = static_cast<unsigned char>(s[i]);
		size_t n = 0;
		if (c < 0x80) { n = 0; }
		else if ((c & 0xE0) == 0xC0 && c >= 0xC2) { n = 1; }
		else if ((c & 0xF0) == 0xE0) { n = 2; }
		else if ((c & 0xF8) == 0xF0 && c <= 0xF4) { n = 3; }
		else { return 0; }

		if (i + n >= s.size()) { return 0; }
		for (size_t k = 1; k <= n; k++)
		{
			if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) { return 0; }
		}
		return n + 1;
	}
	// UTF-8 合法性
	static bool utf8_ok(const std::string& s)
	{
		size_t i = 0;
		while (i < s.size())
		{
			const size_t n = utf8_char_len(s, i);
			if (n == 0) { return false; }
			i += n;
		}
		return true;
	}
	//把非法UTF-8字节换成?
	static std::string clean_utf8(const std::string& s)
	{
		if (utf8_ok(s)) { return s; }

		std::string o;
		o.reserve(s.size());

		size_t i = 0;
		while (i < s.size())
		{
			const size_t n = utf8_char_len(s, i);
			if (n == 0) { o.push_back('?'); i++; continue; }
			o.append(s, i, n);
			i += n;
		}
		return o;
	}
	//错误响应
	static std::string err_json(const std::string& msg)
	{
		return "{\"ok\":false,\"err\":" + jstr(clean_utf8(msg)) + "}";
	}
	//十进制转为size_t
	static size_t str_to_size(const std::string& s)
	{
		size_t v = 0;
		for (size_t i = 0; i < s.size(); i++)
		{
			if (s[i] < '0' || s[i] > '9') { return 0; }
			if (v > (static_cast<size_t>(-1) - static_cast<size_t>(s[i] - '0')) / 10) { return 0; }
			v = v * 10 + static_cast<size_t>(s[i] - '0');
		}
		return v;
	}

	//表单字段值的解码上限。
	static constexpr size_t k_max_form_value = 8u * 1024u * 1024u;

	//从a=1&b=2这种串里取一个键 值做url解码
	static bool kv_lookup(const std::string& s, const char* key, std::string& out)
	{
		out.clear();
		if (s.empty() || key == nullptr) { return false; }
		const size_t klen = std::strlen(key);

		size_t i = 0;
		while (i <= s.size())
		{
			size_t end = s.find('&', i);
			if (end == std::string::npos) { end = s.size(); }

			const size_t eq = s.find('=', i);
			if (eq != std::string::npos && eq < end && (eq - i) == klen && s.compare(i, klen, key) == 0)
			{
				const std::string raw = s.substr(eq + 1, end - eq - 1);
				return sanitizer::url_decode(raw, out, true, k_max_form_value);
			}
			if (end >= s.size()) { break; }
			i = end + 1;
		}
		return false;
	}
	//表单参数
	static std::string form_get(const http_request& req, const char* key)
	{
		std::string v;
		kv_lookup(req.body.str(), key, v);
		return v;
	}
	//查询串参数
	static std::string query_get(const http_request& req, const char* key)
	{
		std::string v;
		kv_lookup(req.query.str(), key, v);
		return v;
	}

	//Cookie里取一项
	static std::string cookie_get(const http_request& req, const char* name)
	{
		const std::string ck = req.get("Cookie");
		if (ck.empty()) { return std::string(); }
		const size_t klen = std::strlen(name);

		size_t i = 0;
		while (i < ck.size())
		{
			while (i < ck.size() && (ck[i] == ' ' || ck[i] == ';' || ck[i] == '\t')) { i++; }
			size_t end = ck.find(';', i);
			if (end == std::string::npos) { end = ck.size(); }

			const size_t eq = ck.find('=', i);
			if (eq != std::string::npos && eq < end && (eq - i) == klen && ck.compare(i, klen, name) == 0)
			{
				return ck.substr(eq + 1, end - eq - 1);
			}
			i = end + 1;
		}
		return std::string();
	}

	//限流中找IP
	static std::string ip_of(const std::string& peer)
	{
		const size_t c = peer.rfind(':');//从后面找
		return (c == std::string::npos) ? peer : peer.substr(0, c);
	}

	//不敏感包含
	static bool contains_ci(const std::string& hay, const std::string& needle)
	{
		if (needle.empty()) { return true; }
		if (hay.size() < needle.size()) { return false; }

		const size_t last = hay.size() - needle.size();
		for (size_t i = 0; i <= last; i++)
		{
			size_t k = 0;
			while (k < needle.size() && lc(hay[i + k]) == lc(needle[k])) { k++; }
			if (k == needle.size()) { return true; }
		}
		return false;
	}

	//避免中文乱码 
	//主要是为了%
	static std::string pct_encode(const std::string& s)
	{
		static const char* k_hex = "0123456789ABCDEF";

		std::string o;
		o.reserve(s.size() * 3);
		for (size_t i = 0; i < s.size(); i++)
		{
			const unsigned char c = static_cast<unsigned char>(s[i]);
			if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
				|| c == '-' || c == '_' || c == '.' || c == '~')
			{
				o.push_back(static_cast<char>(c));
			}
			else
			{
				o.push_back('%');
				o.push_back(k_hex[c >> 4]);//取高四位
				o.push_back(k_hex[c & 0x0fu]);//取低四位
			}
		}
		return o;
	}
	//给老浏览器看的ASCII回退名
	static std::string ascii_name(const std::string& s)
	{
		std::string o;
		for (size_t i = 0; i < s.size(); i++)
		{
			const unsigned char c = static_cast<unsigned char>(s[i]);
			o.push_back((c < 0x20 || c > 0x7e || c == '"' || c == '\\' || c == ';') ? '_' : static_cast<char>(c));
		}
		return o.empty() ? std::string("download") : o;
	}

	//从route_ctx安全地取出app_context
	static app_context* as_ctx(route_ctx& base, http_response& r)
	{
		app_context* c = app_context::from(base);
		if (c == nullptr)
		{
			r.set_status(500);
			r.set_json(err_json("服务器没有装配上下文"));
		}
		return c;
	}

	//cookie 里的sid换成登录用户
	bool auth(const http_request& req, app_context* c, session::record& out, http_response& r)
	{
		const std::string sid = cookie_get(req, "sid");
		if (sid.empty())
		{
			r.set_status(401);
			r.set_json(err_json("还没登录"));
			return false;
		}

		if (!c->sess->get(sid, out))
		{
			r.set_status(401);
			r.set_json(err_json("登录已过期，请重新登录"));
			return false;
		}

		//比指纹续期
		store::user_rec u;
		if (!c->db->get_user(out.user, u))
		{
			r.set_status(401);
			r.set_json(err_json("账号不存在或已停用"));
			return false;
		}
		if (!c->sess->touch(sid, u.pass, session::k_default_ttl_ms))
		{
			r.set_status(401);
			r.set_json(err_json("登录已过期，请重新登录"));
			return false;
		}
		return true;
	}

	//让浏览器拔下一个登录cookie
	static std::string cookie_sid(const std::string& sid, bool erase)
	{
		if (erase)
		{
			return "sid=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0";
		}
		return "sid=" + sid + "; Path=/; HttpOnly; SameSite=Lax; Max-Age=604800";
	}

	//路由注册
	//const http_request& q, route_ctx& b, const route_params& p, http_response& r
	void register_routes()
	{
		//页面
		srv_->get("/", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_static(q, b, p, r); });
		srv_->get("/index.html", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_static(q, b, p, r); });
		srv_->get("/app.css", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_static(q, b, p, r); });
		srv_->get("/app.js", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_static(q, b, p, r); });
		srv_->get("/favicon.ico", [](const http_request&, route_ctx&, const route_params&, http_response& r) { r.set_status(204); });//浏览器自动请求的网站图标 返回204

		//账号
		srv_->post("/api/register", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_register(q, b, p, r); });
		srv_->post("/api/login", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_login(q, b, p, r); });
		srv_->post("/api/logout", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_logout(q, b, p, r); });
		srv_->get("/api/me", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_me(q, b, p, r); });

		//邮件
		srv_->get("/api/inbox", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_inbox(q, b, p, r); });
		srv_->get("/api/unread", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_unread(q, b, p, r); });
		srv_->post("/api/send", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_send(q, b, p, r); });
		srv_->get("/api/mail/:id", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_mail(q, b, p, r); });
		srv_->post("/api/read", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_read(q, b, p, r); });
		srv_->post("/api/delete", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_delete(q, b, p, r); });
		srv_->get("/api/search", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_search(q, b, p, r); });

		//附件 分片上传 new put xN seal
		srv_->post("/api/attach/new", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_attach_new(q, b, p, r); });
		srv_->post("/api/attach/put", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_attach_put(q, b, p, r); });
		srv_->post("/api/attach/seal", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_attach_seal(q, b, p, r); });
		srv_->get("/api/attach/:mid/:idx", [this](const http_request& q, route_ctx& b, const route_params& p, http_response& r) { h_attach_get(q, b, p, r); });
	}

	//页面
	void h_static(const http_request& req, route_ctx&, const route_params&, http_response& r)
	{
		const std::string p = req.path.str();
		if (p == "/" || p == "/index.html")
		{
			r.set_body(std::string(web_pages::k_index_html), "text/html;charset=utf-8");
			return;
		}
		if (p == "/app.css")
		{
			r.set_body(std::string(web_pages::k_app_css), "text/css;charset=utf-8");
			return;
		}
		if (p == "/app.js")
		{
			r.set_body(std::string(web_pages::k_app_js), "application/javascript;charset=utf-8");
			return;
		}
		r.set_status(404);
		r.set_html("<h1>404</h1><p>没有这个地址</p>");
	}
	//账号
	//注册
	void h_register(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		//按IP限流
		if (!c->limit->allow("reg:" + ip_of(base.peer), 20, 10u * 60u * 1000u))
		{
			r.set_status(429);
			r.set_header("Retry-After", "60");
			r.set_json(err_json("注册太频繁了，请过一会儿再试"));
			return;
		}

		const std::string name = form_get(req, "name");
		const std::string pass = form_get(req, "pass");
		const std::string nick = form_get(req, "nick");

		if (name.empty() || name.size() > store::k_max_name) { r.set_status(400); r.set_json(err_json("用户名长度不对（1~64 字节）")); return; }
		if (!store::valid_name(name)) { r.set_status(400); r.set_json(err_json("用户名只能用字母、数字和 . _ + -")); return; }
		if (pass.size() < 6 || pass.size() > 128) { r.set_status(400); r.set_json(err_json("密码长度要 6~128")); return; }
		if (nick.size() > store::k_max_nick) { r.set_status(400); r.set_json(err_json("昵称太长")); return; }

		//先查一次重名
		if (db_.user_exists(name))
		{
			r.set_status(409);
			r.set_json(err_json("这个用户名已经被占用了"));
			return;
		}

		//挂起
		app_context* ctx = c;
		response_sink* sink = base.sink;
		const uint64_t conn_id = base.conn_id;

		std::shared_ptr<std::string> stored = std::make_shared<std::string>();

		const bool started = ctx->offload(
			[pass, stored]() { *stored = password_hash::make_stored(pass); },//工人线程
			[ctx, sink, conn_id, name, nick, stored]()
			{
				http_response out;
				if (stored->empty())
				{
					out.set_status(500);
					out.set_json(err_json("口令哈希算不出来"));
				}
				else if (!ctx->db->create_user(name, *stored, nick, wall_ms()))
				{
					//如果失败 刚好被人抢先注册 写库出错
					const std::string why = ctx->db->last_err();
					const bool taken = ctx->db->user_exists(name);
					out.set_status(taken ? 409 : 500);
					out.set_json(err_json(why));
				}
				else
				{
					out.set_json("{\"ok\":true,\"user\":" + jstr(clean_utf8(name)) + "}");
				}
				if (sink != nullptr) { sink->reply(conn_id, out); }
			});

		if (!started)
		{
			r.set_status(503);
			r.set_json(err_json("服务器忙（算哈希的队列满了），请稍后再试"));
			return;
		}
		r.deferred = true;
	}
	//登录
	void h_login(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		const std::string ip = ip_of(base.peer);
		if (!c->limit->allow("login:" + ip, 20, 60u * 1000u))
		{
			r.set_status(429);
			r.set_header("Retry-After", "60");
			r.set_json(err_json("尝试太频繁了，请过一分钟再来"));
			return;
		}

		const std::string name = form_get(req, "name");
		const std::string pass = form_get(req, "pass");
		if (name.empty() || pass.empty()) { r.set_status(400); r.set_json(err_json("用户名和密码都要填")); return; }
		if (pass.size() > 128) { r.set_status(400); r.set_json(err_json("密码太长")); return; }

		//按用户名再限一次
		std::string nkey;
		if (!store::normalize_user(name, nkey)) { nkey = name; }
		if (!c->limit->allow("login:u:" + nkey, 10, 10u * 60u * 1000u))
		{
			r.set_status(429);
			r.set_header("Retry-After", "60");
			r.set_json(err_json("这个账号试得太多了，请过十分钟再来"));
			return;
		}

		store::user_rec u;
		const bool found = c->db->get_user(name, u) && !u.disabled;

		//堵用户枚举漏洞
		const std::string stored = found ? u.pass
			: std::string("pbkdf2$sha256$210000$AAAAAAAAAAAAAAAAAAAAAA==$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=");
		const std::string uname = found ? u.key : std::string();

		app_context* ctx = c;
		response_sink* sink = base.sink;
		const uint64_t conn_id = base.conn_id;

		std::shared_ptr<bool> ok = std::make_shared<bool>(false);

		const bool started = ctx->offload(
			[pass, stored, ok]() { *ok = password_hash::verify(pass, stored); },//工人线程
			[ctx, sink, conn_id, ok, found, uname, stored]()//poll 线程
			{
				http_response out;
				if (!found || !*ok)
				{
					out.set_status(401);
					out.set_json(err_json("用户名或密码不对"));
				}
				else
				{
					const std::string sid = ctx->sess->create(uname, stored, session::k_default_ttl_ms);
					if (sid.empty())
					{
						out.set_status(503);
						out.set_json(err_json("会话已满，请稍后再试"));
					}
					else
					{
						ctx->limit->reset("login:u:" + uname);
						out.set_header("Set-Cookie", cookie_sid(sid, false));
						out.set_json("{\"ok\":true,\"user\":" + jstr(clean_utf8(uname)) + "}");
					}
				}
				if (sink != nullptr) { sink->reply(conn_id, out); }
			});

		if (!started)
		{
			r.set_status(503);
			r.set_json(err_json("服务忙，请稍后再试"));
			return;
		}
		r.deferred = true;
	}
	//登出
	void h_logout(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		//服务器清
		const std::string sid = cookie_get(req, "sid");
		if (!sid.empty()) { c->sess->destroy(sid); }
		//服务端清
		r.set_header("Set-Cookie", cookie_sid(std::string(), true));
		r.set_json("{\"ok\":true}");
	}
	//查我是谁
	void h_me(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		store::user_rec u;
		const bool has = db_.get_user(sr.user, u);

		std::string j = "{\"ok\":true,\"user\":" + jstr(clean_utf8(sr.user));
		j += ",\"nick\":" + jstr(clean_utf8(has ? u.nick : sr.user));
		j += "}";
		r.set_json(j);
	}

	// 邮件
	//摘要写成json
	static std::string box_json(const store::box_item& b)
	{
		std::string o = "{";
		o += "\"id\":" + jstr(b.mail_id);
		o += ",\"from\":" + jstr(clean_utf8(b.from));
		o += ",\"to\":" + jstr(clean_utf8(b.to));
		o += ",\"subject\":" + jstr(clean_utf8(b.subject));
		o += ",\"ts\":" + std::to_string(b.ts_ms);
		o += ",\"size\":" + std::to_string(b.body_size);
		o += ",\"att\":" + std::to_string(b.attach_count);
		o += ",\"read\":" + std::string(b.read ? "true" : "false");
		o += ",\"sent\":" + std::string(b.sent ? "true" : "false");//在收件箱还是发件箱
		o += "}";
		return o;
	}
	//收件箱列表
	void h_inbox(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		const std::string box = query_get(req, "box");
		size_t limit = str_to_size(query_get(req, "limit"));
		if (limit == 0 || limit > 500) { limit = 200; }

		std::vector<store::box_item> items;
		const bool ok = (box == "sent") ? db_.list_sent(sr.user, items, limit)
			: db_.list_inbox(sr.user, items, limit);
		if (!ok) { r.set_status(500); r.set_json(err_json(db_.last_err())); return; }

		std::string arr = "[";
		for (size_t i = 0; i < items.size(); i++)
		{
			if (i != 0) { arr += ","; }
			arr += box_json(items[i]);
		}
		arr += "]";

		size_t unread = 0;
		db_.count_unread(sr.user, unread);

		std::string j = "{\"ok\":true,\"box\":" + jstr(box == "sent" ? "sent" : "inbox");
		j += ",\"unread\":" + std::to_string(unread);
		j += ",\"items\":" + arr + "}";
		r.set_json(j);
	}
	//未读数
	void h_unread(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		size_t unread = 0;
		db_.count_unread(sr.user, unread);
		r.set_json("{\"ok\":true,\"unread\":" + std::to_string(unread) + "}");
	}
	//发邮件
	void h_send(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		if (!c->limit->allow("send:" + sr.user, 30, 60u * 1000u))
		{
			r.set_status(429);
			r.set_json(err_json("发信太频繁了，歇一分钟"));
			return;
		}

		const std::string to_s = form_get(req, "to");
		const std::string subject = form_get(req, "subject");
		const std::string body = form_get(req, "body");
		const std::string atts_s = form_get(req, "atts");

		//逗号 分号 空白都当分隔符
		std::vector<std::string> to;
		{
			std::string cur;
			for (size_t i = 0; i <= to_s.size(); i++)
			{
				const char ch = (i < to_s.size()) ? to_s[i] : ',';
				if (ch == ',' || ch == ';' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r')
				{
					if (!cur.empty()) { to.push_back(cur); cur.clear(); }
				}
				else { cur.push_back(ch); }
			}
		}
		if (to.empty()) { r.set_status(400); r.set_json(err_json("至少要有一个收件人")); return; }
		if (to.size() > store::k_max_recipients) { r.set_status(400); r.set_json(err_json("收件人太多了")); return; }
		if (subject.size() > store::k_max_subject) { r.set_status(400); r.set_json(err_json("主题太长了")); return; }
		if (body.size() > store::k_max_body) { r.set_status(400); r.set_json(err_json("正文太长了（上限 128KB）")); return; }

		std::vector<std::string> atts;
		if (!atts_s.empty())
		{
			size_t i = 0;
			size_t cur = 0;
			while (i <= atts_s.size())
			{
				size_t end = atts_s.find(',', i);
				if (end == std::string::npos) { end = atts_s.size(); }
				const std::string a = atts_s.substr(i, end - i);
				if (!a.empty()) { atts.push_back(a); }
				if (end >= atts_s.size()) { break; }
				cur++;
				i = end + 1;
			}
			if (atts.size() > store::k_max_attach) { r.set_status(400); r.set_json(err_json("附件太多了")); return; }
			(void)cur;
		}

		store::send_result sr_out;
		if (!db_.send_mail(sr.user, to, subject, body, wall_ms(), &sr_out, atts))
		{
			r.set_status(400);
			r.set_json(err_json(db_.last_err()));
			return;
		}

		std::string j = "{\"ok\":true,\"id\":" + jstr(sr_out.mail_id);
		j += ",\"delivered\":" + std::to_string(sr_out.delivered);
		j += ",\"batches\":" + std::to_string(sr_out.batches);
		j += "}";
		r.set_json(j);
	}
	//看某一封
	void h_mail(const http_request& req, route_ctx& base, const route_params& params, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		const std::string mid = params.get("id");

		store::box_item bi;
		bool sent_box = false;
		if (db_.get_box_item(sr.user, mid, false, bi)) { sent_box = false; }
		else if (db_.get_box_item(sr.user, mid, true, bi)) { sent_box = true; }
		else { r.set_status(404); r.set_json(err_json("没有这封信（或者不是你的）")); return; }

		store::mail_rec m;
		if (!db_.get_mail(mid, m)) { r.set_status(500); r.set_json(err_json(db_.last_err())); return; }

		//附件清单
		std::string atts = "[";
		for (size_t i = 0; i < m.atts.size(); i++)
		{
			store::attach_rec a;
			if (!db_.get_attachment(m.atts[i], a)) { continue; }
			if (atts.size() > 1) { atts += ","; }
			atts += "{\"idx\":" + std::to_string(i);
			atts += ",\"name\":" + jstr(clean_utf8(a.name));
			atts += ",\"size\":" + std::to_string(a.size);
			atts += ",\"mime\":" + jstr(clean_utf8(a.mime));
			atts += "}";
		}
		atts += "]";

		std::string j = "{\"ok\":true";
		j += ",\"id\":" + jstr(m.id);
		j += ",\"from\":" + jstr(clean_utf8(m.from));
		j += ",\"subject\":" + jstr(clean_utf8(m.subject));
		j += ",\"body\":" + jstr(clean_utf8(m.body));
		j += ",\"ts\":" + std::to_string(m.ts_ms);
		j += ",\"to\":" + jstr(clean_utf8(bi.to));
		j += ",\"read\":" + std::string(bi.read ? "true" : "false");
		j += ",\"sent\":" + std::string(sent_box ? "true" : "false");
		j += ",\"atts\":" + atts;
		j += "}";
		r.set_json(j);
	}
	//标记已读
	void h_read(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		const std::string mid = form_get(req, "id");
		const std::string rv = form_get(req, "read");
		const bool read = (rv.empty() || rv == "1" || rv == "true");

		if (!db_.set_read(sr.user, mid, read)) { r.set_status(400); r.set_json(err_json(db_.last_err())); return; }
		r.set_json("{\"ok\":true}");
	}
	//删除
	void h_delete(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		const std::string mid = form_get(req, "id");
		if (!db_.delete_from_inbox(sr.user, mid)) { r.set_status(400); r.set_json(err_json(db_.last_err())); return; }
		r.set_json("{\"ok\":true}");
	}
	//搜索
	void h_search(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		const std::string q = query_get(req, "q");
		const std::string deep_s = query_get(req, "deep");
		const bool deep = (deep_s == "1" || deep_s == "true");

		if (q.empty() || q.size() > 64) { r.set_status(400); r.set_json(err_json("搜索词要 1~64 字节")); return; }

		//搜索限流
		{
			const size_t slimit = deep ? 15u : 60u;
			const std::string skey = std::string(deep ? "search:deep:" : "search:") + sr.user;
			if (!c->limit->allow(skey, slimit, 60u * 1000u))
			{
				r.set_status(429);
				r.set_header("Retry-After", "60");
				r.set_json(err_json("搜索太频繁了，请过一分钟再试"));
				return;
			}
		}

		const size_t k_max_scan = 50000;
		const size_t k_max_hits = 500;
		const size_t k_max_deep_fetch = 2000;

		std::vector<store::box_item> items;
		{
			std::vector<store::box_item> sent;
			if (!db_.list_inbox(sr.user, items, k_max_scan)) { r.set_status(500); r.set_json(err_json(db_.last_err())); return; }
			if (!db_.list_sent(sr.user, sent, k_max_scan)) { r.set_status(500); r.set_json(err_json(db_.last_err())); return; }
			for (size_t i = 0; i < sent.size(); i++) { items.push_back(std::move(sent[i])); }
		}

		std::sort(items.begin(), items.end(),
			[](const store::box_item& a, const store::box_item& b) { return a.ts_ms > b.ts_ms; });

		//去重
		{
			std::set<std::string> seen;
			std::vector<store::box_item> uniq;
			uniq.reserve(items.size());
			for (size_t i = 0; i < items.size(); i++)
			{
				if (!seen.insert(items[i].mail_id).second) { continue; }
				uniq.push_back(std::move(items[i]));
			}
			items.swap(uniq);
		}

		std::string arr = "[";
		size_t hits = 0;
		size_t scanned = 0;
		size_t deep_fetched = 0;
		for (size_t i = 0; i < items.size() && i < k_max_scan; i++)
		{
			scanned++;
			bool hit = contains_ci(items[i].subject, q);
			if (!hit && deep && deep_fetched < k_max_deep_fetch)
			{
				deep_fetched++;
				store::mail_rec m;
				if (db_.get_mail(items[i].mail_id, m)) { hit = contains_ci(m.body, q); }
			}
			if (!hit) { continue; }

			if (hits != 0) { arr += ","; }
			arr += box_json(items[i]);
			hits++;
			if (hits >= k_max_hits) { break; }
		}
		arr += "]";

		std::string j = "{\"ok\":true,\"q\":" + jstr(clean_utf8(q));
		j += ",\"deep\":" + std::string(deep ? "true" : "false");
		j += ",\"scanned\":" + std::to_string(scanned);
		j += ",\"total\":" + std::to_string(items.size());
		j += ",\"limit\":" + std::to_string(k_max_scan);
		j += ",\"deep_fetched\":" + std::to_string(deep_fetched);
		j += ",\"deep_limit\":" + std::to_string(k_max_deep_fetch);
		j += ",\"hits\":" + arr + "}";
		r.set_json(j);
	}

	//附件
	//开一个上传会话
	void h_attach_new(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		if (!c->limit->allow("up:" + sr.user, 400, 60u * 1000u))
		{
			r.set_status(429);
			r.set_json(err_json("上传太频繁了"));
			return;
		}

		std::string name = form_get(req, "name");
		const std::string mime = form_get(req, "mime");
		const std::string size_s = form_get(req, "size");

		//文件名只清控制字符
		name = sanitizer::strip_control(name);

		bool size_ok = (!size_s.empty() && size_s.size() <= 9);
		for (size_t i = 0; size_ok && i < size_s.size(); i++)
		{
			if (size_s[i] < '0' || size_s[i] > '9') { size_ok = false; }
		}
		if (!size_ok) { r.set_status(400); r.set_json(err_json("附件大小不对")); return; }

		std::string aid;
		if (!db_.create_attachment(name, mime, str_to_size(size_s), aid, sr.user))
		{
			r.set_status(400);
			r.set_json(err_json(db_.last_err()));
			return;
		}

		std::string j = "{\"ok\":true,\"aid\":" + jstr(aid);
		j += ",\"slice\":" + std::to_string(store::k_upload_slice);
		j += ",\"max\":" + std::to_string(store::k_max_attach_size);
		j += "}";
		r.set_json(j);
	}
	//传一片
	void h_attach_put(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		const std::string aid = query_get(req, "aid");
		const std::string chunk_s = query_get(req, "chunk");
		const size_t first = str_to_size(chunk_s);

		const char* d = req.body.p;
		const size_t n = req.body.n;

		size_t next = first;
		if (!db_.put_attachment_data(aid, first, d, n, next, sr.user))
		{
			r.set_status(400);
			r.set_json(err_json(db_.last_err()));
			return;
		}

		r.set_json("{\"ok\":true,\"next\":" + std::to_string(next) + "}");
	}
	//收尾合并
	void h_attach_seal(const http_request& req, route_ctx& base, const route_params&, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		const std::string aid = form_get(req, "aid");
		const uint64_t size = static_cast<uint64_t>(str_to_size(form_get(req, "size")));

		if (!db_.seal_attachment(aid, size, sr.user))
		{
			r.set_status(400);
			r.set_json(err_json(db_.last_err()));
			return;
		}
		r.set_json("{\"ok\":true,\"size\":" + std::to_string(size) + "}");
	}
	//下载某封邮件的第 idx 个附件
	void h_attach_get(const http_request& req, route_ctx& base, const route_params& params, http_response& r)
	{
		app_context* c = as_ctx(base, r);
		if (c == nullptr) { return; }

		session::record sr;
		if (!auth(req, c, sr, r)) { return; }

		const std::string mid = params.get("mid");

		const std::string idx_s = params.get("idx");
		bool idx_ok = (!idx_s.empty() && idx_s.size() <= 6);
		for (size_t i = 0; idx_ok && i < idx_s.size(); i++)
		{
			if (idx_s[i] < '0' || idx_s[i] > '9') { idx_ok = false; }
		}
		if (!idx_ok) { r.set_status(404); r.set_json(err_json("附件序号不对")); return; }

		const size_t idx = str_to_size(idx_s);

		store::box_item bi;
		if (!db_.get_box_item(sr.user, mid, false, bi) && !db_.get_box_item(sr.user, mid, true, bi))
		{
			r.set_status(404);
			r.set_json(err_json("没有这封信（或者不是你的）"));
			return;
		}

		store::mail_rec m;
		if (!db_.get_mail(mid, m)) { r.set_status(500); r.set_json(err_json(db_.last_err())); return; }
		if (idx >= m.atts.size()) { r.set_status(404); r.set_json(err_json("没有这个附件")); return; }

		store::attach_rec a;
		if (!db_.get_attachment(m.atts[idx], a)) { r.set_status(500); r.set_json(err_json(db_.last_err())); return; }

		std::string content;
		content.reserve(static_cast<size_t>(a.size));
		for (size_t i = 0; i < a.chunk_count; i++)
		{
			std::string blk;
			if (!db_.get_attachment_chunk(m.atts[idx], i, blk))
			{
				r.set_status(500);
				r.set_json(err_json("附件内容缺了一块：" + db_.last_err()));
				return;
			}
			content += blk;
		}
		if (content.size() != static_cast<size_t>(a.size))
		{
			r.set_status(500);
			r.set_json(err_json("附件长度对不上（存的时候坏了）"));
			return;
		}

		const std::string nm = clean_utf8(a.name);
		r.set_header("Content-Disposition",
			"attachment; filename=\"" + ascii_name(nm) + "\"; filename*=UTF-8''" + pct_encode(nm));
		r.set_header("X-Content-Type-Options", "nosniff");
		r.set_body(std::move(content), a.mime.empty() ? "application/octet-stream" : a.mime.c_str());
	}

	options opt_;
	std::string err_;

	store db_;
	session sess_;
	rate_limiter limit_;
	std::unique_ptr<thread_pool> pool_;
	std::unique_ptr<http_server> srv_;
	app_context ctx_;
};
