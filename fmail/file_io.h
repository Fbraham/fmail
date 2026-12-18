#pragma once
#include"win_header.h"
#include"net_common.h"
#include"page.h"

#include<cstdint>
#include<cstddef>
#include<cstring>

inline std::wstring utf8_to_utf16(const std::string& s)
{
	//采用宽对象
	std::wstring w;
	if (s.empty()) { return w; }//nullptr
	//防御措施
	if (s.size() > static_cast<size_t>(INT_MAX)) { return w; }
	const int cb = static_cast<int>(s.size());
	//先确认需要转换多少个wchar_t
	const int need = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), cb, nullptr, 0);
	if (need <= 0) { return w; }
	w.resize(static_cast<size_t>(need));
	if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), cb, &w[0], need) != need)
	{
		w.clear();
	}
	return w;
}

inline void split_offset(uint64_t off, uint32_t& lo, uint32_t& hi)
{
	//64B拆为两个32B
	lo = static_cast<uint32_t>(off & 0xFFFFFFFFull);//保留低位
	hi = static_cast<uint32_t>(off >> 32);//逻辑右移高位
}

inline int file_last_error() { return static_cast<int>(::GetLastError()); }

enum class file_mode
{
	read_only,//只读
	read_write,//读写
	create_always,//不存在就建立 存在清空
	open_or_create,//不存在就建立 存在打开
};

class file
{
public:
	static constexpr HANDLE k_invalid = INVALID_HANDLE_VALUE;

	file() = default;
	~file() { close(); }
	file(const file&) = delete;
	file& operator=(const file&) = delete;
	file(file&& o)noexcept :h_(o.h_), last_err_(o.last_err_) { o.h_ = k_invalid; }
	file& operator=(file&& o)noexcept
	{
		if (this != &o)
		{
			close();
			h_ = o.h_;
			last_err_ = o.last_err_;
			o.h_ = k_invalid;
		}
		return *this;
	}

	bool valid()const { return h_ != k_invalid; }
	HANDLE native()const { return h_; }
	int last_err()const { return last_err_; }
	std::string last_err_text()const { return error_text(last_err_); }

	HANDLE release()
	{
		HANDLE h = h_;
		h_ = k_invalid;
		return h;
	}

	void close()
	{
		if (h_ != k_invalid)
		{
			::CloseHandle(h_);
			h_ = k_invalid;
		}
	}

	//打开
	bool open(const char* path, file_mode mode = file_mode::read_write)
	{
		return open(std::string(path != nullptr ? path : ""), mode);
	}
	bool open(const std::string& path, file_mode mode = file_mode::read_write)
	{
		//先清空上一轮状态
		close();
		last_err_ = 0;

		if (path.empty())
		{
			last_err_ = ERROR_INVALID_NAME;
			return false;
		}

		const std::wstring w = utf8_to_utf16(path);
		if (w.empty())
		{
			last_err_ = ERROR_NO_UNICODE_TRANSLATION;
			return false;
		}

		DWORD acess = 0;//访问权限
		DWORD creation = 0;//创建方式
		switch (mode)
		{
		case file_mode::read_only:acess = GENERIC_READ; creation = OPEN_EXISTING; break;
		case file_mode::read_write:acess = GENERIC_READ | GENERIC_WRITE; creation = OPEN_EXISTING; break;
		case file_mode::create_always:acess = GENERIC_READ | GENERIC_WRITE; creation = CREATE_ALWAYS; break;
		case file_mode::open_or_create:acess = GENERIC_READ | GENERIC_WRITE; creation = OPEN_ALWAYS; break;
		}

		const HANDLE h = ::CreateFileW(w.c_str(), acess, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, creation, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h == INVALID_HANDLE_VALUE)
		{
			last_err_ = file_last_error();
			return false;
		}

		h_ = h;
		return true;
	}

	uint64_t size()const
	{
		if (h_ == k_invalid) { return 0; }
		LARGE_INTEGER li{};//GetFileSizeEx输出的格式large integer
		if (!::GetFileSizeEx(h_, &li)) { return 0; }
		return static_cast<uint64_t>(li.QuadPart);
	}
	size_t page_count()const
	{
		//不足一页也要算作一页
		return static_cast<size_t>((size() + k_page_size - 1) / k_page_size);//(n+k-1)/n向上取整
	}
	bool set_size(uint64_t n)
	{
		if (h_ == k_invalid)
		{
			last_err_ = ERROR_INVALID_HANDLE;
			return false;
		}

		LARGE_INTEGER li{};
		li.QuadPart = static_cast<LONGLONG>(n);//n作为要移动的距离 写入li里面

		if (!::SetFilePointerEx(h_, li, nullptr, FILE_BEGIN))//FILE_BEGIN起点
		{
			last_err_ = file_last_error();
			return false;
		}
		if (!::SetEndOfFile(h_))//物理结束位置设置为当前文件指针的位置
		{
			last_err_ = file_last_error();
			return false;
		}
		return true;
	}
	bool reset_pages(size_t n) { return set_size(static_cast<uint64_t>(n) * k_page_size); }
	bool sync()
	{
		if (h_ == k_invalid)
		{
			last_err_ = ERROR_INVALID_HANDLE;
			return false;
		}
		if (!::FlushFileBuffers(h_))
		{
			last_err_ = file_last_error();
			return false;
		}
		return true;
	}

	//OVERLAPPED传入偏移 不依赖文件指针
	//偏移处off读len个字节到缓冲区buf,实际多少got返回
	bool read_at(uint64_t off, void* buf, size_t len, size_t* got = nullptr)
	{
		if (got != nullptr) { *got = 0; }//如果有残留清零
		//有效性检查
		if (h_ == k_invalid)
		{
			last_err_ = ERROR_INVALID_HANDLE;
			return false;
		}
		if (len == 0) { return true; }

		OVERLAPPED ov{};
		uint32_t lo = 0;
		uint32_t hi = 0;
		split_offset(off, lo, hi);
		ov.Offset = lo;
		ov.OffsetHigh = hi;

		const DWORD want = (len > static_cast<size_t>(0xFFFFFFFFull)) ? 0xFFFFFFFFull : static_cast<DWORD>(len);
		//超出的还要再次调用read_at 实际上有read_exact控制
		DWORD n = 0;

		if (!::ReadFile(h_, buf, want, &n, &ov))
		{
			//失败 立即调用错误
			const DWORD e = static_cast<DWORD>(::GetLastError());
			if (e == ERROR_HANDLE_EOF)//对于OVERLAPPED 读的位置一旦大于文件末尾 返回false和ERROR_HANDLE_EOF
			{
				if (got != nullptr) { *got = 0; }
				return true;
			}
			last_err_ = static_cast<int>(e);
			return false;
		}
		if (got != nullptr) { *got = n; }
		return true;
	}

	//write要往buf里面读数据 而read是写数据进去便利读
	bool write_at(uint64_t off, const void* buf, size_t len, size_t* put = nullptr)
	{
		if (put != nullptr) { *put = 0; }//如果有残留清零
		//有效性检查
		if (h_ == k_invalid)
		{
			last_err_ = ERROR_INVALID_HANDLE;
			return false;
		}
		if (len == 0) { return true; }

		OVERLAPPED ov{};
		uint32_t lo = 0;
		uint32_t hi = 0;
		split_offset(off, lo, hi);
		ov.Offset = lo;
		ov.OffsetHigh = hi;

		const DWORD want = (len > static_cast<size_t>(0xFFFFFFFFull)) ? 0xFFFFFFFFull : static_cast<DWORD>(len);
		//和read_at同理
		DWORD n = 0;

		if (!::WriteFile(h_, buf, want, &n, &ov))
		{
			last_err_ = file_last_error();
			return false;
		}

		if (put != nullptr) { *put = n; }
		return true;
	}

	bool read_exact(uint64_t off, void* buf, size_t len, size_t* got = nullptr)
	{
		size_t total = 0;
		unsigned char* p = static_cast<unsigned char*>(buf);

		while (total < len)
		{
			size_t n = 0;
			if (!read_at(off + total, p + total, len - total, &n))
			{
				if (got != nullptr) { *got = total; }
				return false;
			}
			if (n == 0) { break; }
			total += n;
		}
		if (got != nullptr) { *got = total; }
		return total == len;
	}

	bool write_all(uint64_t off, const void* buf, size_t len, size_t* put = nullptr)
	{
		size_t total = 0;
		const unsigned char* p = static_cast<const unsigned char*>(buf);

		while (total < len)
		{
			size_t n = 0;
			if (!write_at(off + total, p + total, len - total, &n))
			{
				if (put != nullptr) { *put = total; }
				return false;
			}
			if (n == 0)
			{
				last_err_ = ERROR_WRITE_FAULT;
				if (put != nullptr) { *put = total; }
				return false;
			}
			total += n;
		}
		if (put != nullptr) { *put = total; }
		return total == len;
	}

	bool append_all(const void* buf, size_t len, size_t* put = nullptr)
	{
		return write_all(size(), buf, len, put);
	}

	bool read_page(page_id id, page& p)
	{
		return read_exact(page_offset(id), p.raw(), k_page_size);
	}

	bool write_page(const page& p)
	{
		return write_all(page_offset(p.id()), p.raw(), k_page_size);
	}
private:
	HANDLE h_ = k_invalid;
	int last_err_ = 0;
};

//给定utf-8路径下是否存在文件
inline bool file_exists(const char* path_utf8)
{
	if (path_utf8 == nullptr) { return false; }
	const std::wstring w = utf8_to_utf16(path_utf8);
	if (w.empty()) { return false; }
	const DWORD a = ::GetFileAttributesW(w.c_str());
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;//前者确保返回值正确，后者确保是文件而不是目录
}

inline bool remove_file(const char* path_utf8)
{
	if (path_utf8 == nullptr) { return false; }
	const std::wstring w = utf8_to_utf16(path_utf8);
	if (w.empty()) { return false; }
	return DeleteFileW(w.c_str()) != 0;
}