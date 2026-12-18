#pragma once
#include<cstddef>
#include<cstdint>
#include<cstring>
#include<string>
#include<vector>
struct http_str
{
	//指针加长度的只读视图 不用string 开销较大
	const char* p = nullptr;
	size_t n = 0;

	http_str() = default;
	http_str(const char* d, size_t len) :p(d), n(len) {}

	size_t size()const { return n; }
	bool empty()const { return n == 0; }
	char at(size_t i)const { return p[i]; }

	std::string str()const { return std::string(p == nullptr ? "" : p, n); }

	bool iequals(const char* s, size_t m)const//以下都是忽略大小的判等
	{
		if (s == nullptr) { return n == 0; }
		if (n != m) { return false; }

		for (size_t i = 0; i < n; i++)
		{
			if (lower(static_cast<unsigned char>(p[i])) != lower(static_cast<unsigned char>(s[i])))
			{
				return false;
			}
		}
		return true;
	}
	bool iequals(const char* s)const
	{
		if (s == nullptr) { return n == 0; }
		size_t m = 0;
		while (s[m] != '\0') { m++; }
		return iequals(s, m);
	}
	bool iequals(http_str& o) { return iequals(o.p, o.n); }

	//判断是否以s作为前缀
	bool starts_with(const char* s)const
	{
		if (s == nullptr) { return false; }
		size_t m = 0;
		while (s[m] != '\0') { m++; }
		if (m == 0) { return true; }
		if (n < m || p == nullptr) { return false; }
		return memcmp(p, s, m) == 0;//比较p,s前m个
	}

	static int lower(int c) { return (c >= 'A' && c <= 'Z' ? (c + 32) : c); }
};
struct http_header
{
	http_str name;//原样
	http_str value;//去空白
};

enum class http_parse_status
{
	ok = 0,//完整
	need_more,//数据不够，继续feed
	//不正常
	bad_request,//语法错 400
	too_large,//头太长 431/413
	unsupported//认得出不支持 501
};

struct http_request
{
	http_str method;//GET POST
	http_str target;//原样
	http_str path;//target第一个？之前的
	http_str query;//？之后的 不含？
	//HTTP版本
	int major = 1;
	int minor = 1;

	std::vector<http_header>headers;
	http_str body;

	size_t matched = 0;

	bool keep_alive = true;

	bool has_body()const { return body.n > 0; }
	bool method_is(const char* m)const { return method.iequals(m); }

	const http_str* find(const char* name)const//根据头找value
	{
		for (size_t i = 0; i < headers.size(); i++)
		{
			if (headers[i].name.iequals(name)) { return &headers[i].value; }
		}
		return nullptr;
	}
	bool has(const char* name)const { return find(name) != nullptr; }

	std::string get(const char* name)const
	{
		const http_str* v = find(name);
		return v == nullptr ? std::string() : v->str();
	}

	std::string version_text()const
	{
		return "HTTP/" + std::to_string(major) + '.' + std::to_string(minor);
	}

	void clear()
	{
		method = http_str();
		target = http_str();
		path = http_str();
		query = http_str();
		major = 1;
		minor = 1;

		headers.clear();
		body = http_str();

		matched = 0;
		keep_alive = true;
	}
};

class http_parser
{
public:
	static constexpr size_t k_max_head_bytes = 8192;//所有一起不能超过8K
	static constexpr size_t k_max_header = 100;//最多100条
	static constexpr size_t k_default_max_body = 8u * 1024u * 1024u;//正文上限
	static constexpr size_t k_compact_min = 64u * 1024u;//feed这么多才值得搬内存

	explicit http_parser(size_t max_body = k_default_max_body) :max_body_(max_body == 0 ? 1 : max_body) {}

	void reset()
	{
		buf_.clear();
		off_ = 0;
		scan_ = 0;
		line_start_ = 0;
		body_start_ = 0;
		body_need_ = 0;

		state_ = ps::req_line;

		m_ = pos();
		tgt_ = pos();
		path_ = pos();
		qry_ = pos();
		hdr_.clear();
		vmajor_ = 1;
		vminor_ = 1;
		keep_alive_ = true;

		broken_ = false;
		err_ = http_parse_status::ok;
	}

	size_t max_body()const { return max_body_; }
	bool broken()const { return broken_; }
	http_parse_status error()const { return err_; }
	size_t buffered()const { return buf_.size() - off_; }//处理了多少

	void feed(const char* d, size_t n)
	{
		if (broken_ || d == nullptr || n == 0) { return; }
		compaction();
		buf_.append(d, n);
	}
	void feed(std::string& s) { feed(s.data(), s.size()); }

	http_parse_status next(http_request& out)
	{
		if (broken_) { return err_; }

		if (state_ == ps::body) { return try_body(out); }

		const size_t n = buf_.size();
		size_t i = scan_;

		while (i < n)
		{
			//header过大
			if (i - off_ >= k_max_head_bytes) { return fail(http_parse_status::too_large); }

			const unsigned char u = static_cast<unsigned char>(buf_[i]);
			//第一种可能
			if (u != '\n')//还在行中
			{
				if ((u < 0x20 && u != '\r' && u != '\t') || u == 0x7f)//0x7f拒绝 <0x20避免三个特殊符号
				{
					return fail(http_parse_status::bad_request);
				}
				i++;
				continue;
			}

			size_t end = i;
			if (end > line_start_ && buf_[i - 1] == '\r') { end--; }//同时支持LF CRLF

			//第二种第三种可能
			if (state_ == ps::req_line)
			{
				if (end == line_start_)
				{
					line_start_ = i + 1;
					i++;
					continue;
				}
				const http_parse_status st = request_line(line_start_, end);
				if (st != http_parse_status::ok) { return fail(st); }
				state_ = ps::header;
			}
			else//header
			{
				if (end == line_start_)
				{
					const http_parse_status st = start_body(i + 1);
					if (st != http_parse_status::ok) { return fail(st); }
					state_ = ps::body;
					return try_body(out);
				}
				const http_parse_status st = header_line(line_start_, end);
				if (st != http_parse_status::ok) { return fail(st); }
			}
			line_start_ = i + 1;
			i++;
		}
		scan_ = i;//对于\n的情况不单独写，而是直接跳过
		return http_parse_status::need_more;
	}
private:
	enum class ps { req_line, header, body };//请求 头 正文

	struct pos
	{
		size_t b = 0;
		size_t e = 0;
		size_t len()const { return e - b; }
		bool empty()const { return b == e; }
	};

	struct raw_hdr
	{
		pos name;
		pos value;
	};

	http_str view(const pos& r)const { return http_str(buf_.data() + r.b, r.len()); }
	pos make_pos(size_t b, size_t e)const
	{
		pos r;
		r.b = b;
		r.e = e;
		return r;
	}

	http_parse_status fail(http_parse_status st)
	{
		broken_ = true;
		err_ = st;
		return st;
	}

	static bool is_token_char(unsigned char c)
	{
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
		{
			return true;
		}
		switch (c)
		{
		case '!': case '#': case '$': case '%': case '&': case '\'':case '*': case '+':
		case '-': case '.': case '^': case '_':case '`': case '|': case '~':
			return true;
		default:return false;
		}
	}
	static bool is_digit(char c) { return c >= '0' && c <= '9'; }

	//攒够了最小值才进行
	void compaction()
	{
		if (off_ == 0) { return; }

		if (state_ != ps::req_line) { return; }

		if (off_ < k_compact_min || off_ * 2 < buf_.size()) { return; }

		buf_.erase(0, off_);
		scan_ -= off_;
		line_start_ -= off_;
		body_start_ -= off_;
		off_ = 0;
	}

	//请求行 METHOD SP TARGET SP HTTP/x.y
	http_parse_status request_line(size_t b, size_t e)
	{
		//用空格区别
		size_t s1 = b;
		while (s1 < e && buf_[s1] != ' ') { s1++; }
		if (s1 == b || s1 >= e) { return http_parse_status::bad_request; }
		size_t s2 = s1 + 1;
		while (s2 < e && buf_[s2] != ' ') { s2++; }
		if (s2 == s1 + 1 || s2 >= e) { return http_parse_status::bad_request; }

		size_t s3 = s2 + 1;
		while (s3 < e && buf_[s3] != ' ') { s3++; }
		if (s3 != e) { return http_parse_status::bad_request; }

		for (size_t i = b; i < s1; i++)
		{
			if (!is_token_char(static_cast<unsigned char>(buf_[i])))
			{
				return http_parse_status::bad_request;
			}
		}

		//报错方法 目标
		m_ = make_pos(b, s1);
		tgt_ = make_pos(s1 + 1, s2);

		//版本
		const pos ver = make_pos(s2 + 1, e);
		if (ver.len() != 8 || buf_[ver.b + 0] != 'H' || buf_[ver.b + 1] != 'T'
			|| buf_[ver.b + 2] != 'T' || buf_[ver.b + 3] != 'P' || buf_[ver.b + 4] != '/')
		{
			return http_parse_status::bad_request;
		}
		if (!is_digit(buf_[ver.b + 5]) || buf_[ver.b + 6] != '.' || !is_digit(buf_[ver.b + 7]))
		{
			return http_parse_status::bad_request;
		}
		vmajor_ = buf_[ver.b + 5] - '0';
		vminor_ = buf_[ver.b + 7] - '0';
		if (vmajor_ != 1) { return http_parse_status::bad_request; }//only for 1.x

		//拆解目标
		size_t q = tgt_.b;
		while (q < tgt_.e && buf_[q] != '?') { q++; }
		if (q < tgt_.e)
		{
			path_ = make_pos(tgt_.b, q);
			qry_ = make_pos(q + 1, tgt_.e);
		}
		else
		{
			path_ = tgt_;
			qry_ = make_pos(tgt_.e, tgt_.e);
		}
		return http_parse_status::ok;
	}

	//头字段 NAME ":" OWS VALUE OWS
	http_parse_status header_line(size_t b, size_t e)
	{
		//对于续行拒绝
		if (buf_[b] == ' ' || buf_[b] == '\t') { return http_parse_status::bad_request; }

		size_t c = b;
		while (c < e && buf_[c] != ':') { c++; }
		if (c == b || c >= e) { return http_parse_status::bad_request; }
		if (buf_[c - 1] == ' ' || buf_[c - 1] == '\t') { return http_parse_status::bad_request; }//不允许：前面出现空格或续行

		for (size_t i = b; i < c; i++)
		{
			if (!is_token_char(static_cast<unsigned char>(buf_[i])))
			{
				return http_parse_status::bad_request;
			}
		}

		//去数值前面的空白
		size_t v0 = c + 1;
		while (v0 < e && (buf_[v0] == ' ' || buf_[v0] == '\t')) { v0++; }
		//去数值后的空白
		size_t v1 = e;
		while (v1 > v0 && (buf_[v1 - 1] == ' ' || buf_[v1 - 1] == '\t')) { v1--; }

		if (hdr_.size() >= k_max_header) { return http_parse_status::too_large; }

		raw_hdr h;
		h.name = make_pos(b, c);
		h.value = make_pos(v0, v1);
		hdr_.push_back(h);
		return http_parse_status::ok;
	}

	//正文
	http_parse_status start_body(size_t body_at)
	{
		body_start_ = body_at;
		body_need_ = 0;

		if (vminor_ >= 1)
		{
			bool has_host = false;
			for (size_t i = 0; i < hdr_.size(); i++)
			{
				if (view(hdr_[i].name).iequals("Host")) { has_host = true; break; }
			}
			if (!has_host) { return http_parse_status::bad_request; }
		}

		//can't support chunked
		for (size_t i = 0; i < hdr_.size(); i++)
		{
			if (view(hdr_[i].name).iequals("Transfer-Encoding") && view(hdr_[i].value).n > 0)
			{
				return http_parse_status::unsupported;
			}
		}

		size_t cl = 0;
		const http_parse_status st = content_length(cl);
		if (st != http_parse_status::ok) { return st; }
		if (cl > max_body_) { return http_parse_status::too_large; }
		body_need_ = cl;

		//留着复用或关闭
		bool ka = (vminor_ >= 1);//1长链接 0短链接
		for (size_t i = 0; i < hdr_.size(); i++)
		{
			if (!view(hdr_[i].name).iequals("Connection")) { continue; }
			const http_str v = view(hdr_[i].value);
			if (v.iequals("close")) { ka = false; }
			else if (v.iequals("keep-alive")) { ka = true; }
		}
		keep_alive_ = ka;
		return http_parse_status::ok;
	}

	http_parse_status content_length(size_t& out_cl)
	{
		//记录最终结果 0也算正确值 故需要seen
		bool seen = false;
		size_t val = 0;

		for (size_t i = 0; i < hdr_.size(); i++)
		{
			if (!view(hdr_[i].name).iequals("Content-Length")) { continue; }

			size_t cur = 0;//暂时
			const http_parse_status st = dec_uint(view(hdr_[i].value), cur);
			if (st != http_parse_status::ok) { return st; }

			if (seen && val != cur) { return http_parse_status::bad_request; }

			seen = true;
			val = cur;
		}
		out_cl = seen ? val : 0;
		return http_parse_status::ok;
	}

	http_parse_status dec_uint(const http_str& s, size_t& out_v)
	{
		if (s.n == 0) { return http_parse_status::bad_request; }

		size_t v = 0;
		for (size_t i = 0; i < s.n; i++)
		{
			const unsigned char c = static_cast<unsigned char>(s.p[i]);

			if (c < '0' || c > '9') { return http_parse_status::bad_request; }

			const size_t d = static_cast<size_t>(c - '0');
			if (v > (SIZE_MAX - d) / 10) { return http_parse_status::too_large; }
			v = v * 10 + d;
		}
		out_v = v;
		return http_parse_status::ok;
	}

	http_parse_status try_body(http_request& out)
	{
		const size_t n = buf_.size();
		if (n - body_start_ < body_need_)
		{
			scan_ = n;
			return http_parse_status::need_more;
		}
		return finsh(body_start_ + body_need_, out);
	}

	http_parse_status finsh(size_t end, http_request& out)//第一次写out
	{
		out.clear();
		out.method = view(m_);
		out.target = view(tgt_);
		out.path = view(path_);
		out.query = view(qry_);
		out.major = vmajor_;
		out.minor = vminor_;

		out.body = http_str(buf_.data() + body_start_, body_need_);
		out.matched = end - off_;
		out.keep_alive = keep_alive_;

		out.headers.clear();
		out.headers.reserve(hdr_.size());
		for (size_t i = 0; i < hdr_.size(); i++)
		{
			http_header h;
			h.name = view(hdr_[i].name);
			h.value = view(hdr_[i].value);
			out.headers.push_back(h);
		}

		off_ = end;
		scan_ = end;
		line_start_ = end;
		body_start_ = end;
		body_need_ = end;
		state_ = ps::req_line;
		hdr_.clear();

		m_ = pos();
		tgt_ = pos();
		path_ = pos();
		qry_ = pos();

		return http_parse_status::ok;
	}

	std::string buf_;//从网络搬进来的
	size_t off_ = 0;//本次请求起点
	size_t scan_ = 0;//扫描地点
	size_t line_start_ = 0;//本行开始
	size_t body_start_ = 0;//正文开始地方
	size_t body_need_ = 0;//还需要多少
	size_t max_body_ = k_default_max_body;

	ps state_ = ps::req_line;//确定状态

	//半成品 等到next传回ok在写出
	pos m_;//方法
	pos tgt_;//目标
	pos path_;//路径
	pos qry_;//位置信息
	std::vector<raw_hdr>hdr_;//原始头部
	int vmajor_ = 1;
	int vminor_ = 1;
	bool keep_alive_ = true;

	bool broken_ = false;//是否出错
	http_parse_status err_ = http_parse_status::ok;//错误类型
};