#pragma once
#include"http_parser.h"

#include<cstddef>
#include<cstdint>
#include<cstring>
#include<functional>
#include<vector>
#include<utility>

struct http_kv
{
	std::string name;
	std::string value;
};

inline size_t http_cstr_len(const char* s)
{
	return (s == nullptr) ? 0 : std::strlen(s);
}

//字符串弱比较
inline bool http_ci_equal(const char* a, size_t an, const char* b, size_t bn)
{
	if (a == nullptr || b == nullptr) { return (an == 0) && (bn == 0); }
	if (an != bn) { return false; }

	for (size_t i = 0; i < an; i++)
	{
		const int x = http_str::lower(static_cast<unsigned char>(a[i]));
		const int y = http_str::lower(static_cast<unsigned char>(b[i]));
		if (x != y) { return false; }
	}
	return true;
}
inline bool http_ci_equal(const std::string& a, const char* b)
{
	return http_ci_equal(a.data(), a.size(), b, http_cstr_len(b));
}

//16进制解码
inline int http_hex_val(char c)//解码用 16进制
{
	if (c >= '0' && c <= '9') { return c - '0'; }
	if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
	if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
	return -1;
}

//url解码
inline std::string url_decode(const char* p, size_t n, bool plus_is_space = true)
{
	std::string out;
	out.reserve(n);

	for (size_t i = 0; i < n; i++)
	{
		const char c = p[i];
		if (p[i] == '%' && i + 2 < n)
		{
			const int t1 = http_hex_val(p[i + 1]);
			const int t2 = http_hex_val(p[i + 2]);
			if (t1 >= 0 && t2 >= 0)
			{
				out.push_back(static_cast<char>(t1 * 16 + t2));
				i += 2;
				continue;
			}
		}
		if (c == '+' && plus_is_space)
		{
			out.push_back(' ');
			continue;
		}
		out.push_back(c);
	}
	return out;
}

//a=1&b=%02转为正常支持的
inline void parse_query(const http_str& raw, std::vector<http_kv>& out)
{
	size_t i = 0;
	while (i < raw.n)
	{
		size_t amp = i;
		while (amp < raw.n && raw.p[amp] != '&') { amp++; }//找到第一个边界

		size_t eq = i;
		while (eq < amp && raw.p[eq] != '=') { eq++; }//第二个边界

		if (amp == i && eq == i)
		{
			i = amp + 1;
			continue;//跳过
		}

		http_kv kv;
		kv.name = url_decode(raw.p + i, eq - i);
		if (eq < amp) { kv.value = url_decode(raw.p + eq + 1, amp - eq - 1); }
		out.push_back(std::move(kv));

		i = amp + 1;
	}
}
inline std::vector<http_kv>parse_query(const http_str& raw)
{
	std::vector<http_kv>v;
	parse_query(raw, v);
	return v;
}

//把 & < > " ' 转成 HTML 实体
inline std::string html_escape(const std::string& in)
{
	std::string out;
	out.reserve(in.size());

	for (size_t i = 0; i < in.size(); i++)
	{
		switch (in[i])
		{
		case '&':  out += "&amp;";  break;
		case '<':  out += "&lt;";   break;
		case '>':  out += "&gt;";   break;
		case '"':  out += "&quot;"; break;
		case '\'': out += "&#39;";  break;
		default:   out.push_back(in[i]); break;
		}
	}
	return out;
}

//攒一条回应
struct http_response
{
	int status = 200;
	std::string reason;
	std::vector<http_kv>headers;
	std::string body;
	bool header_only = false;
	bool deferred = false;

	void reset()
	{
		status = 200;
		reason.clear();
		headers.clear();
		body.clear();
		header_only = false;
		deferred = false;
	}

	static const char* status_text(int code)
	{
		switch (code)
		{
		case 100: return "Continue";
		case 200: return "OK";
		case 201: return "Created";
		case 204: return "No Content";
		case 206: return "Partial Content";
		case 301: return "Moved Permanently";
		case 302: return "Found";
		case 303: return "See Other";
		case 304: return "Not Modified";
		case 307: return "Temporary Redirect";
		case 308: return "Permanent Redirect";
		case 400: return "Bad Request";
		case 401: return "Unauthorized";
		case 403: return "Forbidden";
		case 404: return "Not Found";
		case 405: return "Method Not Allowed";
		case 408: return "Request Timeout";
		case 411: return "Length Required";
		case 413: return "Payload Too Large";
		case 414: return "URI Too Long";
		case 415: return "Unsupported Media Type";
		case 431: return "Request Header Fields Too Large";
		case 500: return "Internal Server Error";
		case 501: return "Not Implemented";
		case 503: return "Service Unavailable";
		case 505: return "HTTP Version Not Supported";
		default:  return "Unknown";
		}
	}
	void set_status(int code, const char* r = nullptr)
	{
		status = code;
		reason = (r == nullptr) ? std::string() : std::string(r);
	}

	//前面的是const
	const http_kv* find_header(const char* name)const
	{
		for (size_t i = 0; i < headers.size(); i++)
		{
			if (http_ci_equal(headers[i].name, name)) { return &headers[i]; }
		}
		return nullptr;
	}
	http_kv* find_header_mut(const char* name)
	{
		for (size_t i = 0; i < headers.size(); i++)
		{
			if (http_ci_equal(headers[i].name, name)) { return &headers[i]; }
		}
		return nullptr;
	}

	bool has_header(const char* name)const { return find_header(name) != nullptr; }

	//返回对于的值
	std::string get_header(const char* name)const
	{
		const http_kv* k = find_header(name);
		return (k == nullptr) ? std::string() : k->value;
	}

	void set_header(const char* name, const std::string& v)
	{
		if (v.find('\r') != std::string::npos || v.find('\n') != std::string::npos)
		{
			return;
		}

		http_kv* k = find_header_mut(name);
		if (k != nullptr) { k->value = v; return; }//有的话修改其值 覆盖
		headers.push_back(http_kv{ std::string(name), v });
	}
	void set_header(const char* name, const char* v) { set_header(name, std::string(v == nullptr ? "" : v)); }

	//直接删除对应的数组
	void remove_header(const char* name)
	{
		for (size_t i = 0; i < headers.size();)
		{
			if (http_ci_equal(headers[i].name, name))
			{
				headers.erase(headers.begin() + static_cast<std::ptrdiff_t>(i));//转为有符号整数
			}
			else
			{
				i++;
			}
		}
	}

	void set_content_type(const char* ct) { set_header("Content-Type", ct); }

	void set_body(std::string b, const char* ct)
	{
		body = std::move(b);
		if (ct != nullptr) { set_content_type(ct); }
	}
	void set_text(const std::string& s) { set_body(s, "text/plain;charset=utf-8"); }
	void set_html(const std::string& s) { set_body(s, "text/html;charset=utf-8"); }
	void set_json(const std::string& s) { set_body(s, "application/json;charset=utf-8"); }

	void set_empty(int code)
	{
		set_status(code);
		body.clear();
		remove_header("Content-Type");
	}

	//重定位
	void redirect(const char* location, int code = 302)
	{
		set_status(code);
		set_header("Location", location);
		body.clear();
	}

	std::string serialize(bool keep_alive)const
	{
		const bool no_body = (status == 204 || status == 304 || (status > 100 && status < 200));

		std::string out;
		out.reserve(body.size() + 256);

		out += "HTTP/1.1 ";
		out += std::to_string(status);
		out += ' ';
		out += reason.empty() ? std::string(status_text(status)) : reason;
		out += "\r\n";

		for (size_t i = 0; i < headers.size(); i++)
		{
			out += headers[i].name;
			out += ":";
			out += headers[i].value;
			out += "\r\n";
		}

		if (!no_body && !has_header("Content-Length"))
		{
			out += "Content-Length: ";
			out += std::to_string(body.size());
			out += "\r\n";
		}

		if (!has_header("Connection"))
		{
			out += keep_alive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
		}

		out += "\r\n";;

		if (!header_only && !no_body) { out += body; }
		return out;
	}
};

struct route_params
{
	std::vector<http_kv>items;

	void clear() { items.clear(); }
	size_t size() const { return items.size(); }
	bool empty()const { return items.empty(); }

	const http_kv* find(const char* name)const
	{
		for (size_t i = 0; i < items.size(); i++)
		{
			if (items[i].name == name) { return &items[i]; }
		}
		return nullptr;
	}

	bool has(const char* name)const { return find(name) != nullptr; }

	std::string get(const char* name, const char* def = "")const
	{
		const http_kv* p = find(name);
		return p == nullptr ? std::string(def) : p->value;
	}
};

struct response_sink
{
	virtual ~response_sink() {}
	// 把响应发给 conn_id 这条连接。返回 false = 连接已经没了（丢掉即可，不是错误）。
	virtual bool reply(uint64_t conn_id, const http_response& r) = 0;
	// 让某条连接立刻关闭
	virtual bool shutdown(uint64_t conn_id) = 0;
};

struct route_ctx
{
	virtual ~route_ctx() {}
	
	virtual const char* ctx_kind() const { return "route_ctx"; }

	uint64_t conn_id = 0;
	response_sink* sink = nullptr;
	std::string peer;
};


using http_handler = std::function<void(const http_request&, const route_params&, http_response&)>;
// 新签名：要拿 store / session / rate_limiter 的用这个
using http_handler_ctx = std::function<void(const http_request&, route_ctx&, const route_params&, http_response&)>;

enum class route_result
{
	handled,//命中路由 直接发送
	not_found,//没有找到 路径不存在
	method_not_allowed,//方法不提供 路径存在
	bad_path//非法路径
};

class router
{
public:
	static constexpr size_t k_max_segments = 32;
	static constexpr const char* k_method_any = "*";//任意 HTTP 方法

	// pattern 支持三种段：
	void add(const char* method, const char* pattern, http_handler h)
	{
		if (!h) { return; }
		add_ctx(method, pattern,
			[fn = std::move(h)](const http_request& q, route_ctx&, const route_params& pr, http_response& rs)
			{
				fn(q, pr, rs);
			});
	}
	// 新签名（四参）：拿得到上下文
	void add_ctx(const char* method, const char* pattern, http_handler_ctx h)
	{
		if (method == nullptr || pattern == nullptr || !h) { return; }

		route r;
		r.method = method;
		for (size_t i = 0; i < r.method.size(); i++)
		{
			r.method[i] = static_cast<char>(http_str::lower(static_cast<unsigned char>(r.method[i])));
		}
		r.pattern = pattern;
		r.valid = split_pattern(pattern, r.segs);
		r.h = std::move(h);
		routes_.push_back(std::move(r));
	}

	void get(const char* p, http_handler h) { add("GET", p, std::move(h)); }
	void get(const char* p, http_handler_ctx h) { add_ctx("GET", p, std::move(h)); }
	void post(const char* p, http_handler h) { add("POST", p, std::move(h)); }
	void post(const char* p, http_handler_ctx h) { add_ctx("POST", p, std::move(h)); }
	void put(const char* p, http_handler h) { add("PUT", p, std::move(h)); }
	void put(const char* p, http_handler_ctx h) { add_ctx("PUT", p, std::move(h)); }
	void del(const char* p, http_handler h) { add("DELETE", p, std::move(h)); }
	void del(const char* p, http_handler_ctx h) { add_ctx("DELETE", p, std::move(h)); }
	void patch(const char* p, http_handler h) { add("PATCH", p, std::move(h)); }
	void patch(const char* p, http_handler_ctx h) { add_ctx("PATCH", p, std::move(h)); }
	void options(const char* p, http_handler h) { add("OPTIONS", p, std::move(h)); }
	void any(const char* p, http_handler h) { add(k_method_any, p, std::move(h)); }
	void any(const char* p, http_handler_ctx h) { add_ctx(k_method_any, p, std::move(h)); }

	void set_context(route_ctx* c) { ctx_ = c; }
	const route_ctx* context_ptr()const { return ctx_; }

	void begin_request(uint64_t conn_id, response_sink* sink, const std::string& peer)
	{
		if (ctx_ == nullptr) { return; }
		ctx_->conn_id = conn_id;
		ctx_->sink = sink;
		ctx_->peer = peer;
	}

	void clear() { routes_.clear(); }
	size_t size() { return routes_.size(); }

	std::string routes_text()const
	{
		std::string s;
		for (size_t i = 0; i < routes_.size(); i++)
		{
			if (i != 0) { s += ','; }
			s += routes_[i].method;
			s += ' ';
			s += routes_[i].pattern;
			if (!routes_[i].valid) { s += "(非法)"; }
		}
		return s;
	}

	//解码 归一化 匹配
	//找到传入out_params 没有就404 405 400
	route_result dispatch(const http_request& req, http_response& resp, route_params* out_params = nullptr)const
	{
		std::string decode;
		const char* pp = req.path.p;
		size_t pn = req.path.n;
		if (need_percent_decode(pp, pn))
		{
			decode = url_decode(pp, pn, false);
			pp = decode.data();
			pn = decode.size();
		}

		std::string norm;
		if (!normalize_path(pp, pn, norm))
		{
			resp.set_status(400);
			resp.set_html("<h1>400 Bad Request</h1><p>路径里不许出现\"..\"。</p>");
			return route_result::bad_path;
		}

		const bool is_head = req.method_is("head");
		std::string method = lower_of(req.method);

		//找路由 没有则路径不存在或方法不对
		//匹配路由
		route_params prm;
		for (size_t i = 0; i < routes_.size(); i++)
		{
			const route& r = routes_[i];
			if (!r.valid) { continue; }
			//三种情况 全部支持 方法相等 head请求可以走GET方法 故也可以
			const bool method_ok = (r.method == k_method_any || r.method == method || (is_head && r.method == "get"));
			if (!method_ok) { continue; }

			prm.clear();
			if (!match_sges(r.segs, norm.data(), norm.size(), prm)) { continue; }

			if (is_head) { resp.header_only = true; }
			r.h(req, ctx_of(), prm, resp);
			if (out_params != nullptr) { *out_params = prm; }
			return route_result::handled;
		}

		//只看路径
		//收集allow 返回405
		std::vector<std::string>allow;
		for (size_t i = 0; i < routes_.size(); i++)
		{
			const route& r = routes_[i];
			if (!r.valid) { continue; }

			prm.clear();
			if (!match_sges(r.segs, norm.data(), norm.size(), prm)) { continue; }

			if (r.method == k_method_any)
			{
				allow.clear();
				allow.push_back("*");
				break;
			}
			append_method(allow, r.method);

			if (r.method == "get") { append_method(allow, "head"); }
		}

		if (!allow.empty())
		{
			const std::string text = join_methods(allow);
			resp.set_status(405);
			resp.set_header("Allow", text);
			resp.set_html("<h1>405 Method Not Allowed</h1><p>这个地址允许的方法：" + html_escape(text) + "</p>");
			return route_result::method_not_allowed;
		}

		//兜底返回404
		resp.set_status(404);
		resp.set_html("<h1>404 Not Found</h1><p>没有这个地址： " + html_escape(norm) + "</p>");
		return route_result::not_found;
	}

	//把请求路径归一化，统一化，拒绝非法路径
	//使用前需要提前解码
	static bool normalize_path(const char* p, size_t n, std::string& out)
	{
		out.clear();
		if (p == nullptr || n == 0) { out = "/"; return true; }

		//非根路径
		const bool rooted = (p[0] == '/');
		if (!rooted)
		{
			out.assign(p, n);
			return true;
		}

		size_t i = 0;
		size_t seg_count = 0;
		while (i < n)
		{
			while (i < n && p[i] == '/') { i++; }
			if (i >= n) { break; }

			size_t e = i;
			while (e < n && p[e] != '/') { e++; }
			const size_t len = e - i;

			//拒绝..
			if (len == 2 && p[i] == '.' && p[i + 1] == '.') { return false; }

			//拒绝\0
			for (size_t k = i; k < e; k++)
			{
				if (p[k] == '\0') { return false; }
			}

			if (++seg_count > k_max_segments) { return false; }

			out.push_back('/');
			out.append(p + i, len);
			i = e;
		}
		if (out.empty()) { out = "/"; }
		return true;
	}
private:
	struct route
	{
		std::string method;//小写
		std::string pattern;//打印
		std::vector<std::string>segs;//切好的端
		http_handler_ctx h;
		bool valid = true;
	};
	//没设上下文时给个空的，处理函数里 static_cast 也不会崩
	route_ctx& ctx_of()const
	{
		static route_ctx null_ctx;
		return (ctx_ != nullptr) ? *ctx_ : null_ctx;
	}
	route_ctx* ctx_ = nullptr;//处理函数的上下文（业务层塞进来的，router 不解释）
	std::vector<route>routes_;

	//如果有% 就做Url翻译 即url_decode
	static bool need_percent_decode(const char* p, size_t n)
	{
		if (p == nullptr) { return false; }
		for (size_t i = 0; i < n; i++)
		{
			if (p[i] == '%') { return true; }
		}
		return false;
	}

	//转换小写
	static std::string lower_of(const http_str& s)
	{
		std::string out;
		out.resize(s.size());
		for (size_t i = 0; i < s.size(); i++)
		{
			out[i] = static_cast<char>(http_str::lower(static_cast<unsigned char>(s.p[i])));
		}
		return out;
	}

	//去重加入
	//找到方法返回 找不到加入
	static void append_method(std::vector<std::string>& allow, const std::string& m)
	{
		for (size_t i = 0; i < allow.size(); i++)
		{
			if (allow[i] == m) { return; }
		}
		allow.push_back(m);
	}

	//打印所有方法
	static std::string join_methods(std::vector<std::string>& allow)
	{
		std::string out;
		for (size_t i = 0; i < allow.size(); i++)
		{
			if (i != 0) { out += ','; }
			out += allow[i];
		}
		return out;
	}

	//把pattern切断
	static bool split_pattern(const char* pat, std::vector<std::string>& out)
	{
		out.clear();
		size_t n = std::strlen(pat);
		size_t i = 0;
		while (i < n)
		{
			while (i < n && pat[i] == '/') { i++; }
			if (i >= n) { break; }

			size_t e = i;
			while (e < n && pat[e] != '/') { e++; }
			out.push_back(std::string(pat + i, e - i));
			i = e;
		}

		for (size_t k = 0; k < out.size(); k++)
		{
			const std::string& s = out[k];
			if (s.empty()) { return false; }
			if (s[0] == '*') { return k + 1 == out.size(); }
			if (s.size() == 1 && s[0] == ':') { return false; }
		}
		return true;
	}

	//切好的模式segs和path n对比 成功的拷贝到route_params& prm参数(http_kv的动态数组)
	static bool match_sges(const std::vector<std::string>& segs, const char* path, size_t n, route_params& prm)
	{
		//segs和path n的完全对比
		if (path == nullptr || n == 0) { return false; }

		size_t i = 0;
		size_t p = (n > 0 && path[0] == '/') ? 1 : 0;

		while (i < segs.size())
		{
			const std::string& s = segs[i];

			if (s[0] == '*')
			{
				prm.items.push_back(http_kv{ s.size() > 1 ? s.substr(1) : std::string("rest"), std::string(path + p, n - p) });
				return true;
			}

			if (p >= n) { return false; }

			size_t e = p;
			while (e < n && path[e] != '/') { e++; }
			const size_t len = e - p;

			if (s[0] == ':')
			{
				if (len == 0) { return false; }
				prm.items.push_back(http_kv{ s.substr(1),std::string(path + p,len) });
			}
			else if ((s.size() != len) || std::memcmp(s.data(), path + p, len) != 0)
			{
				return false;
			}

			p = e < n ? e + 1 : e;
			i++;
		}
		return p >= n;
	}
};