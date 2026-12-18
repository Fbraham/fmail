#pragma once
#include<cstddef>
#include<string>
#include<vector>

//把输入的字符串变为能安全放入页面或响应头的字符串

class sanitizer
{
public:
	static constexpr size_t k_max_input = 1u << 20;//正文上限
	static constexpr size_t k_max_tag_name = 32;//标签名上限
	static constexpr size_t k_max_tag_sacn = 1024;//一个标签名的扫描上限
	static constexpr size_t k_max_attrs = 32;//标签属性上限
	static constexpr size_t k_max_url = 2048;//url限制
	static constexpr size_t k_max_header_value = 4096;//单个响应头值上限

	//HTML文本转义 5个特殊字符
	static std::string escape(const std::string& in)
	{
		std::string out;
		out.reserve(in.size() + in.size() / 4 + 8);//避免浪费也要多一些内存才能放下
		for (size_t i = 0; i < in.size(); i++)
		{
			switch (in[i])
			{
			case '&':out += "&amp;"; break;
			case '<':out += "&lt;"; break;
			case'>':out += "&gt;"; break;
			case'"':out += "&quot;"; break;
			case '\'':out += "&#39;"; break;
			default:out.push_back(in[i]); break;
			}
		}
		return out;
	}

	//属性值专用转义
	static std::string escape_attr(const std::string& in)
	{
		std::string out;
		out.reserve(in.size() + in.size() / 4 + 8);//避免浪费也要多一些内存才能放下
		for (size_t i = 0; i < in.size(); i++)
		{
			const unsigned char c = static_cast<unsigned char>(in[i]);
			switch (c)
			{
			case '&':out += "&amp;"; break;
			case '<':out += "&lt;"; break;
			case'>':out += "&gt;"; break;
			case'"':out += "&quot;"; break;
			case '\'':out += "&#39;"; break;
			case '\n':out += "&#10;"; break;
			case '\r':out += "&#13;"; break;
			case '\t':out += "&#9;"; break;
			case 0:out += "&#0;"; break;
			default:out.push_back(static_cast<char>(c)); break;
			}
		}
		return out;
	}

	//HTML 实体还原
	static std::string unescape_once(const std::string& in)
	{
		std::string out;
		out.reserve(in.size());

		size_t i = 0;
		while (i < in.size())
		{
			if (in[i] != '&') { out.push_back(in[i]); i++; continue; }

			//in[i]==&
			size_t p = i + 1;
			if (p < in.size() && in[p] == '#')//&后面一定接#
			{
				p++;
				bool hex = false;//判断十六进制实体
				if (p < in.size() && (in[p] == 'x' || in[p] == 'X')) { hex = true; p++; }

				const size_t ds = p;//标记数字位
				uint32_t cp = 0;
				bool overflow = false;
				while (p < in.size())
				{
					const char c = in[p];
					int v = -1;
					if (hex) { v = hex_val(c); }
					else if (c >= '0' && c <= '9') { v = c - '0'; }
					if (v < 0) { break; }
					if (cp > 0x10FFFF) { overflow = true; }
					cp = cp * (hex ? 16u : 10u) + static_cast<uint32_t>(v);//字符按照十进制或十六进制转换为数字
					p++;
				}
				if (p == ds) { out.push_back('&'); i++; continue; }//没有数字位 不是有效实体
				if (p < in.size() && in[p] == ';') { p++; }

				if (overflow || cp == 0 || cp > 0x10FFFF) { out.push_back('&'); i++; continue; }

				append_utf8(out, cp);
				i = p;
				continue;
			}

			//命名实体
			size_t semi = std::string::npos;
			const size_t stop = (i + 12 < in.size()) ? i + 12 : in.size();//最多12字符

			for (size_t k = i + 1; k < stop; k++)
			{
				if (in[k] == ';') { semi = k; break; }
				if (in[k] == '&' || in[k] == ' ' || in[k] == '<' || in[k] == '=') { break; }
			}
			if (semi == std::string::npos) { out.push_back('&'); i++; continue; }
			//提取& and ;之间的实体
			const std::string body = in.substr(i + 1, semi - i - 1);
			uint32_t cp = 0;
			bool ok = true;
			if (body == "amp") { cp = '&'; }
			else if (body == "lt") { cp = '<'; }
			else if (body == "gt") { cp = '>'; }
			else if (body == "quot") { cp = '"'; }
			else if (body == "apos") { cp = '\''; }
			else if (body == "nbsp") { cp = 0xA0; }
			else { ok = false; }

			if (!ok) { out.push_back('&'); i++; continue; }
			append_utf8(out, cp);
			i = semi + 1;
		}
		return out;
	}

	//控制字符清理
	static std::string strip_control(const std::string& in)
	{
		std::string out;
		out.reserve(in.size());

		for (size_t i = 0; i < in.size(); i++)
		{
			const unsigned char c = static_cast<unsigned char>(in[i]);
			//清理所有C0控制字符和DEL字符
			if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') { continue; }
			if (c == 0x7f) { continue; }
			out.push_back(static_cast<char>(c));
		}
		return out;
	}

	//万能入口
	static std::string text(const std::string& in, size_t max_len = k_max_input)
	{
		const std::string s = (in.size() > max_len) ? in.substr(0, max_len) : in;
		return escape(strip_control(s));
	}

	//富文本白名单净化（邮件正文用）
	static std::string rich(const std::string& in, size_t max_len = k_max_input)
	{
		if (in.size() > max_len) { return escape(strip_control(in.substr(0, max_len))); }

		std::string out;
		out.reserve(in.size() + in.size() / 2 + 16);

		size_t i = 0;
		while (i < in.size())
		{
			//in[i]到<这段escape追加到out
			if (in[i] != '<')
			{
				size_t j = in.find('<', i);
				if (j == std::string::npos) { j = in.size(); }
				out += escape(in.substr(i, j - i));
				i = j;
				continue;
			}
			//in[i]是<
			tag_t t;
			if (!parse_tag(in, i, t) || !is_allowed_tag(t.name))
			{
				out += "&lt;";
				i++;
				continue;
			}
			out.push_back('<');
			if (t.closing) { out.push_back('/'); }
			out += t.name;
			//是否是闭合标签
			if (!t.closing)
			{
				for (size_t k = 0; k < t.attrs.size(); k++)
				{
					const std::string& an = t.attrs[k].first;
					const std::string& av = t.attrs[k].second;
					if (!is_allowed_attr(t.name, an)) { continue; }

					std::string v;
					if (an == "href" || an == "src")
					{
						v = safe_url(av);
						if (v.empty()) { continue; }
					}
					else if (an == "width" || an == "height")
					{
						const std::string n = unescape_once(av);
						if (n.empty() || n.size() > 4 || !is_digits(n)) { continue; }
						v = n;
					}
					else
					{
						v = escape_attr(unescape_once(av));
					}
					out.push_back(' ');
					out += an;
					out += "=\"";
					out += v;
					out.push_back('"');
				}
				if (t.name == "a") { out += " rel=\"noopener noreferrer\""; }
			}

			out += t.self_close ? " />" : ">";
			i = t.next;
		}
		return out;
	}

	//URL 白名单
	static std::string safe_url(const std::string& in)
	{
		if (in.size() > k_max_url * 4) { return std::string(); }
		const std::string raw = unescape_once(in);

		//过滤控制字符和空白
		std::string c;
		c.reserve(raw.size());
		for (size_t i = 0; i < raw.size(); i++)
		{
			const unsigned char ch = static_cast<unsigned char>(raw[i]);
			//同理
			if (ch <= 0x20 || ch == 0x7f) { continue; }
			c.push_back(static_cast<char>(ch));
		}
		if (c.empty() || c.size() > k_max_url) { return std::string(); }

		for (size_t i = 0; i + 2 < c.size(); i++)
		{
			if (c[i] != '&') { continue; }
			//c[i]==&
			size_t j = i + 1;
			if (!is_alpha(c[j])) { continue; }//需要是字母
			while (j < c.size() && is_alnum(c[j])) { j++; }//找实体
			if (j >= c.size() || c[j] != ';') { continue; }//实体后接;
			const std::string name = c.substr(i + 1, j - i - 1);
			if (name != "amp" && name != "lt" && name != "gt" &&
				name != "quot" && name != "apos" && name != "nbsp")
			{
				return std::string();
			}
			i = j;
		}

		//找协议名
		size_t colon = std::string::npos;
		//找到:
		for (size_t i = 0; i < c.size(); i++)
		{
			if (c[i] == ':') { colon = i; break; }
			if (c[i] == '/' || c[i] == '?' || c[i] == '#') { break; }
		}

		if (colon != std::string::npos)
		{
			std::string sch = c.substr(0, colon);
			to_lower_ascii(sch);
			if (sch.empty() || !is_alpha(sch[0])) { return std::string(); }
			for (size_t i = 1; i < sch.size(); i++)
			{
				const char ch = sch[i];
				if (!is_alnum(ch) && ch != '+' && ch != '-' && ch != '.') { return std::string(); }
			}
			if (sch != "http" && sch != "https" && sch != "mailto") { return std::string(); }
		}
		//没找到:
		return escape_attr(c);
	}

	//响应头值
	static bool header_value(const std::string& in, std::string& out)
	{
		out.clear();
		if (in.size() > k_max_header_value) { return false; }

		std::string tmp;
		tmp.reserve(in.size());
		for (size_t i = 0; i < in.size(); i++)
		{
			const unsigned char c = static_cast<unsigned char>(in[i]);
			if (c == '\t') { tmp.push_back(' '); continue; }
			//拒绝C0控制字符 DEL字符
			if (c < 0x20 || c == 0x7f) { return false; }
			tmp.push_back(static_cast<char>(c));
		}
		out.swap(tmp);
		return true;
	}

	//percent解码
	static bool url_decode(const std::string& in, std::string& out, bool plus_as_space = true,
		size_t max_in = 0)
	{
		out.clear();
		const size_t lim = (max_in == 0) ? (k_max_url * 16) : max_in;
		if (in.size() > lim) { return false; }

		out.reserve(in.size());
		for (size_t i = 0; i < in.size(); i++)
		{
			const char c = in[i];
			if (c == '+' && plus_as_space) { out.push_back(' '); continue; }
			if (c != '%') { out.push_back(c); continue; }
			//c==%
			if (i + 2 >= in.size()) { return false; }
			const int h = hex_val(in[i + 1]);
			const int l = hex_val(in[i + 2]);
			if (h < 0 || l < 0) { return false; }
			const unsigned char v = static_cast<unsigned char>((h << 4) | l);
			if (v == 0) { return false; }
			out.push_back(static_cast<char>(v));
			i += 2;
		}
		return true;
	}
private:
	struct tag_t
	{
		bool closing = false;//标记标签是否是闭合标签
		bool self_close = false;//标记标签是否是自闭合标签
		std::string name;//标签名
		std::vector<std::pair<std::string, std::string>>attrs;//属性列表
		size_t next = 0;//标签结束后下一个的位置
	};

	static bool is_alpha(char c)
	{
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
	}
	static bool is_digit(char c) { return c >= '0' && c <= '9'; }
	static bool is_alnum(char c) { return is_alpha(c) || is_digit(c); }
	static bool is_html_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }
	static void to_lower_ascii(std::string& s)
	{
		for (size_t i = 0; i < s.size(); i++)
		{
			if (s[i] >= 'A' && s[i] <= 'Z') { s[i] = static_cast<char>(s[i] + 32); }
		}
	}
	static bool is_digits(const std::string& s)
	{
		for (size_t i = 0; i < s.size(); i++) { if (!is_digit(s[i])) { return false; } }
		return true;
	}
	static int hex_val(char c)
	{
		if (c >= '0' && c <= '9') { return c - '0'; }
		if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
		if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
		return -1;
	}
	//unicode转为utf-8
	static void append_utf8(std::string& out, uint32_t cp)
	{
		if (cp < 0x80)
		{
			out.push_back(static_cast<char>(cp));
			return;
		}
		if (cp < 0x800)
		{
			out.push_back(static_cast<char>(0xC0 | cp >> 6));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
			return;
		}
		if (cp < 0x10000)
		{
			out.push_back(static_cast<char>(0xE0 | cp >> 12));
			out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
			return;
		}
		out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		return;
	}

	static bool is_allowed_tag(const std::string& n)
	{
		static const char* k_ok[] = { "a","b","br","code","em","i","img","li","ol","p","pre","s","span","strong","u","ul" };
		for (size_t i = 0; i < sizeof(k_ok) / sizeof(k_ok[0]); i++)
		{
			if (n == k_ok[i]) { return true; }
		}
		return false;
	}
	static bool is_allowed_attr(const std::string& tag, const std::string& a)
	{
		if (a == "title") { return true; }
		if (tag == "a") { return a == "href"; }
		if (tag == "img")
		{
			return a == "src" || a == "alt" || a == "width" || a == "height";
		}
		return false;
	}

	//严格HTML标签解析器
	static bool parse_tag(const std::string& in, size_t i, tag_t& t)
	{
		t = tag_t();
		size_t p = i + 1;//跳过<
		const size_t limit = ((in.size() - i > k_max_tag_sacn) ? (k_max_tag_sacn + i) : in.size());

		if (p > limit) { return false; }
		if (in[p] == '/')
		{
			t.closing = true;
			p++;
		}
		if (p > limit || !is_alpha(in[p])) { return false; }

		//从p开始读到一个标签 小写存到t.name
		const size_t s = p;
		while (p < limit && is_alnum(in[p])) { p++; }
		if (p - s > k_max_tag_sacn) { return false; }
		t.name.assign(in, s, p - s);
		to_lower_ascii(t.name);

		for (;;)
		{
			//跳过空白
			while (p < limit && is_html_space(in[p])) { p++; }
			if (p >= limit) { return false; }

			//普通结束
			if (in[p] == '>')
			{
				t.self_close = false;
				t.next = p + 1;
				return true;
			}
			//'/'后面只能是>
			if (in[p] == '/')
			{
				if (p + 1 < limit && in[p + 1] == '>')
				{
					t.self_close = true;
					t.next = p + 2;
					return true;
				}
			}
			if (t.closing) { return false; }
			if (t.attrs.size() >= k_max_attrs) { return false; }

			//解析属性名
			const size_t as = p;
			while (p < limit && (is_alnum(in[p]) || in[p] == '-' || in[p] == '_')) { p++; }
			if (p == as) { return false; }
			std::string an(in, as, p - as);
			to_lower_ascii(an);

			//检测有无=
			size_t q = p;
			while (q < limit && is_html_space(in[q])) { q++; }
			std::string av;
			if (q < limit && in[q] == '=')
			{
				q++;
				while (q < limit && is_html_space(in[q])) { q++; }
				if (q >= limit) { return false; }
				if (in[q] == '"' || in[q] == '\'')
				{
					const char quote = in[q];
					q++;
					const size_t vs = q;
					while (q < limit && in[q] != quote) { q++; }
					if (q >= limit) { return false; }
					av.assign(in, vs, q - vs);
					q++;
				}
				else
				{
					const size_t vs = q;
					while (q < limit && !is_html_space(in[q]) && in[q] != '>') { q++; }
					if (q == vs) { return false; }
					av.assign(in, vs, q - vs);
				}
				p = q;
			}
			t.attrs.push_back(std::make_pair(an, av));
		}
	}
};