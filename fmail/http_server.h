#pragma once
// 浏览器字节-- > event_loop 收进 connection.in_
//             --> 拷进 http_parser.buf_  （feed）
//             --> http_parser.next() 吐出一个 http_request
//             --> router.dispatch() 找到处理函数
//             --> http_response.serialize() 拼成字节
//             --> connection.send() 挂到发送缓冲，由 event_loop 负责真的写出去

#include"win_header.h"
#include"net_common.h"
#include"event_loop.h"
#include"socket.h"
#include"poller.h"
#include"http_parser.h"
#include"router.h"

#include<cstdint>
#include<cstring>
#include<ctime>
#include<cstdio>
#include<unordered_map>
#include<vector>

//Date 头：Sun, 06 Nov 1994 08:49:37 GMT
inline std::string http_date_now()
{
	const std::time_t t = std::time(nullptr);
	std::tm g{};
	gmtime_s(&g, &t);

	static const char* k_wday[7] = { "Sun","Mon","Tue","Wed","Thu","Fri","Sat" };
	static const char* k_mon[12] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };

	const int wd = (g.tm_wday >= 0 && g.tm_wday < 7) ? g.tm_wday : 0;
	const int mo = (g.tm_mon >= 0 && g.tm_mon < 12) ? g.tm_mon : 0;

	char buf[64] = { 0 };
	std::snprintf(buf, sizeof(buf), "%s, %02d %s %04d %02d:%02d:%02d GMT",
		k_wday[wd], g.tm_mday, k_mon[mo], 1900 + g.tm_year, g.tm_hour, g.tm_min, g.tm_sec);
	return std::string(buf);
}

class http_server
{
public:
	//服务器行为的所有可调参数集中在一个地方
	struct options
	{
		size_t max_body = http_parser::k_default_max_body;//单条请求上限
		const char* server_name = "fmail/0.1";//http 响应头 不用修改 
		bool send_data = true;//控制是否在 HTTP 响应里加 Date: <RFC7231 格式> 头
		bool log_requests = false;//是否打印访问日志
		size_t max_requests_per_conn = 0;// 0 = 不限；设了就是一个连接最多服务这么多条
		size_t max_pipeline_per_round = 256;//一轮事件最多多少条
		int backlog = 64;//已完成/未完成连接队列长度上限
		uint64_t idle_timeout_ms = 60000;//空闲超时
		uint64_t request_deadline_ms = 15000;//单请求接收时限
		size_t max_conns = 1024;//并发连接总数上限
	};

	http_server() { wire(); }
	explicit http_server(const options& o) :opt_(o) { wire(); }
	~http_server()
	{
		//和private里面的注释一样
		loop_.close_all();
		conns_.clear();
	}

	http_server(const http_server&) = delete;
	http_server& operator=(const http_server&) = delete;

	//路由注册 转发给router
	router& routes() { return routes_; }
	const router& routes()const { return routes_; }

	// 三参：不关心上下文（阶段2 的写法，照旧）
	void get(const char* p, http_handler h) { routes_.get(p, std::move(h)); }
	void post(const char* p, http_handler h) { routes_.post(p, std::move(h)); }
	void put(const char* p, http_handler h) { routes_.put(p, std::move(h)); }
	void del(const char* p, http_handler h) { routes_.del(p, std::move(h)); }
	void patch(const char* p, http_handler h) { routes_.patch(p, std::move(h)); }
	void any(const char* p, http_handler h) { routes_.any(p, std::move(h)); }
	// 四参：拿得到上下文（ctx）—— 邮箱的八个接口用这个
	void get(const char* p, http_handler_ctx h) { routes_.get(p, std::move(h)); }
	void post(const char* p, http_handler_ctx h) { routes_.post(p, std::move(h)); }
	void put(const char* p, http_handler_ctx h) { routes_.put(p, std::move(h)); }
	void del(const char* p, http_handler_ctx h) { routes_.del(p, std::move(h)); }
	void patch(const char* p, http_handler_ctx h) { routes_.patch(p, std::move(h)); }
	void any(const char* p, http_handler_ctx h) { routes_.any(p, std::move(h)); }

	//监听
	bool listen_on(uint16_t port, int backlog = -1)
	{
		loop_.set_idle_timeout(opt_.idle_timeout_ms);
		loop_.set_recv_deadline(opt_.request_deadline_ms);
		loop_.set_max_conns(opt_.max_conns);
		const int bl = (backlog > 0) ? backlog : opt_.backlog;
		if (!loop_.listen_on(port, bl))
		{
			last_err_ = loop_.last_err();
			return false;
		}
		port_ = loop_.listen_port();
		return true;
	}

	uint16_t port()const { return port_; }
	bool listening()const { return loop_.listening(); }

	//run_once适合自己控制
	void run_once(int timeout_ms = 200) { loop_.run_once(timeout_ms); }
	void run(int timeout_ms = 1000) { loop_.run(timeout_ms); }
	void stop() { loop_.stop(); }

	event_loop& loop() { return loop_; }
	bool open_wakeup() { return loop_.open_wakeup(); }
	bool post_task(std::function<void()> fn)
	{
		if (!loop_.wakeup_open() && !loop_.open_wakeup()) { return false; }
		return loop_.post(std::move(fn));
	}

	//观测接口
	size_t conn_count()const { return loop_.conn_count(); }
	uint64_t req_total()const { return req_total_; }
	uint64_t req_bad()const { return req_bad_; }
	uint64_t resp_2xx() const { return resp_2xx_; }
	uint64_t resp_3xx() const { return resp_3xx_; }
	uint64_t resp_4xx() const { return resp_4xx_; }
	uint64_t resp_5xx() const { return resp_5xx_; }
	uint64_t idle_kicked()const { return loop_.idle_kicked(); }
	uint64_t slow_kicked()const { return loop_.slow_kicked(); }
	uint64_t conn_rejected()const { return loop_.conn_rejected(); }
	size_t recv_tracked()const { return loop_.recv_tracked(); }

	std::string stats_text()const
	{
		std::string out;
		out += "conns=" + std::to_string(conn_count());
		out += "req=" + std::to_string(req_total());
		out += "bad=" + std::to_string(req_bad());
		out += "2xx=" + std::to_string(resp_2xx());
		out += "3xx=" + std::to_string(resp_3xx());
		out += "4xx=" + std::to_string(resp_4xx());
		out += "5xx=" + std::to_string(resp_5xx());
		return out;
	}
private:
	struct conn_state
	{
		http_parser parser;//这条连接专属的 HTTP 解析器实例
		std::string peer;//连接对端地址
		size_t served = 0;//这个连接服务了几条请求

		bool suspended = false;//这条连接上有个请求挂起了（响应还没发），后面的先别解析
		bool keep_alive = true;//挂起那个请求的 keep-alive，回程时要照原样用
		bool head = false;//挂起那个请求是不是 HEAD（回程时只发头）
	};

	struct sink_impl : public response_sink
	{
		http_server* self = nullptr;
		bool reply(uint64_t conn_id, const http_response& r) override
		{
			return self->async_reply(conn_id, r);
		}
		bool shutdown(uint64_t conn_id) override
		{
			return self->async_shutdown(conn_id);
		}
	};

	void wire()
	{
		sink_.self = this;
		//新连接
		loop_.on_open([this](connection& c) {on_open(c); });
		//传数据
		loop_.on_message([this](connection& c, const char* d, size_t n) {on_message(c, d, n); });
		//对方关闭
		loop_.on_eof([this](connection& c) {on_eof(c); });
		//连接关闭
		loop_.on_close([this](connection& c) {on_close(c); });
	}

	void on_open(connection& c)
	{
		conn_state& st = conns_[&c];//c是connection对象，&c是该对象的地址，对应unoreder_map的connection*，映射对应的状态
		st.parser = http_parser(opt_.max_body);//给连接新解释器
		st.peer = c.peer();//取对端地址
		loop_.note_recv(&c, false);//新连接：还没开始收请求
	}
	void on_eof(connection& c) { (void)c; }
	void on_close(connection& c) { conns_.erase(&c); }

	void on_message(connection& c, const char* d, size_t n)
	{
		conn_state& st = conns_[&c];

		if (st.suspended) { return; }

		st.parser.feed(d, n);

		c.consume(n);

		pump(c, st);

		sync_recv_window(c, st);
	}

	// 能解析出几条就派发几条（流水线）
	void pump(connection& c, conn_state& st)
	{
		for (size_t guard = 0;; guard++)
		{
			//取数据太多次了
			if (guard >= opt_.max_pipeline_per_round)
			{
				req_bad_++;
				send_error(c, 400, "一轮里取的请求太多（可能是流水线过深，也可能是解析器没推进游标）", false);
				return;
			}

			http_request req;
			const http_parse_status s = st.parser.next(req);//把parser里面的缓冲到req

			if (s == http_parse_status::need_more) { return; }

			if (s != http_parse_status::ok)
			{
				req_bad_++;
				send_error(c, status_of(s), error_hint(s), false);	// 出错一律关连接，不给走私留缝
				return;
			}
			//成功
			req_total_++;
			st.served++;
			//计算keep_alive
			const bool keep_alive = req.keep_alive && (opt_.max_requests_per_conn == 0 || st.served < opt_.max_requests_per_conn);

			handle(c, st, req, keep_alive);

			if (st.suspended) { return; }

			if (c.dead() || c.closing()) { return; }
			if (!keep_alive) { return; }
		}
	}

	void handle(connection& c, conn_state& st, const http_request& req, bool keep_alive)
	{
		st.keep_alive = keep_alive;
		st.head = req.method_is("Head");

		routes_.begin_request(c.id(), &sink_, st.peer);

		http_response resp;
		fill_common_headers(resp);
		if (st.head) { resp.header_only = true; }

		const route_result rr = routes_.dispatch(req, resp);

		if (resp.deferred)
		{
			st.suspended = true;
			return;
		}

		if (opt_.log_requests)
		{
			std::printf("[http] #%llu %s %s -> %d  body=%zu  peer=%s\n",
				static_cast<unsigned long long>(c.id()),
				req.method.str().c_str(), req.target.str().c_str(),
				resp.status, resp.body.size(), st.peer.c_str());
			std::fflush(stdout);//把缓冲区的数据立刻洗出去
		}
		(void)rr;

		count_status(resp.status);
		send_response(c, keep_alive, resp);
	}

	bool async_reply(uint64_t conn_id, const http_response& r)
	{
		//用id找连接
		connection* c = loop_.by_id(conn_id);
		if (c == nullptr) { return false; }

		const auto it = conns_.find(c);
		if (it == conns_.end()) { return false; }
		conn_state& st = it->second;

		http_response out = r;//拷一份
		fill_common_headers(out);
		if (st.head) { out.header_only = true; }

		const bool ka = st.keep_alive;
		st.suspended = false;

		count_status(out.status);
		send_response(*c, ka, out);

		//挂起期间对方可能又发了请求
		resume(*c, st);
		return true;
	}

	bool async_shutdown(uint64_t conn_id)
	{
		connection* c = loop_.by_id(conn_id);
		if (c == nullptr) { return false; }
		c->close();
		return true;
	}

	void resume(connection& c, conn_state& st)
	{
		if (c.dead() || c.closing()) { return; }

		const size_t n = c.size();
		if (n != 0)
		{
			st.parser.feed(c.data(), n);
			c.consume(n);
		}
		pump(c, st);
		sync_recv_window(c, st);
	}

	void sync_recv_window(connection& c, conn_state& st)
	{
		loop_.note_recv(&c, st.parser.buffered() > 0);
	}

	void send_response(connection& c, bool keep_alive, http_response& resp)
	{
		if (!keep_alive) { resp.set_header("Connection", "close"); }
		const std::string bytes = resp.serialize(keep_alive);
		c.send(bytes.data(), bytes.size());
		if (!keep_alive) { c.close(); }
	}

	void send_error(connection& c, int code, const char* hint, bool keep_alive)
	{
		http_response resp;

		fill_common_headers(resp);

		resp.set_status(code);

		std::string b = "<h1>" + std::to_string(code) + " " + http_response::status_text(code) + "</h1>";
		if (hint != nullptr) { b += "<p>" + html_escape(hint) + "</p>"; }//辅助
		resp.set_html(b);

		count_status(code);
		send_response(c, keep_alive, resp);
	}

	void fill_common_headers(http_response& resp)const
	{
		resp.set_header("Server", opt_.server_name);
		if (opt_.send_data) { resp.set_header("Date", http_date_now()); }
	}

	void count_status(int code)
	{
		if (code >= 500) { resp_5xx_++; }
		else if (code >= 400) { resp_4xx_++; }
		else if (code >= 300) { resp_3xx_++; }
		else if (code >= 200) { resp_2xx_++; }
	}

	static int status_of(http_parse_status s)
	{
		switch (s)
		{
		case http_parse_status::bad_request:return 400;
		case http_parse_status::unsupported:return 501;
		case http_parse_status::too_large:return 431;//头区正文分别是431 413 后面解决
		default:return 400;
		}
	}

	static const char* error_hint(http_parse_status s)
	{
		switch (s)
		{
		case http_parse_status::bad_request:return"请求格式不合法（请求行/头字段写法有问题，或者是重复且不一致的 Content-Length）。";
		case http_parse_status::too_large:return"请求头太大（上限 8KB）或正文超限。";
		case http_parse_status::unsupported:return"服务器不支持这个特性（比如 Transfer-Encoding: chunked）。";
		default:return nullptr;
		}
	}

	//private成员里面要conns_在loop_前 析构逆序
	//保证connection活的比loop更久 保证loop_析构调用的函数有用
	options opt_;//服务器所有可调参数
	router routes_;//路由表 把方法路径映射到函数
	sink_impl sink_;//异步响应的出口（挂起的处理函数靠它把响应迟到地发出去）
	std::unordered_map<connection*, conn_state>conns_;//核心状态表
	event_loop loop_;//事件循环 I/O关键

	uint16_t port_ = 0;//端口号
	int last_err_ = 0;//错误码

	//统计计数器
	uint64_t req_total_ = 0;//收到的总请求数
	uint64_t req_bad_ = 0;//解析失败/格式错误的请求数
	uint64_t resp_2xx_ = 0;//成功响应类
	uint64_t resp_3xx_ = 0;//重定向类
	uint64_t resp_4xx_ = 0;//客服端错误
	uint64_t resp_5xx_ = 0;//服务端错误
};