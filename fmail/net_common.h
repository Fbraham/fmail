#pragma once
#include"win_header.h"
#include<cstdint>
#include<cstdio>
#include<string>
#include<mutex>

//只干三件事 
inline std::string utf16_to_utf8(const wchar_t* w, int wlen)
{
	std::string out;
	if (w == nullptr || wlen <= 0) { return out; }
	const int need = ::WideCharToMultiByte(CP_UTF8, 0, w, wlen, nullptr, 0, nullptr, nullptr);
	if (need <= 0) { return out; }
	out.resize(static_cast<size_t>(need));
	::WideCharToMultiByte(CP_UTF8, 0, w, wlen, out.data(), need, nullptr, nullptr);
	return out;
}

inline void ensure_wsa()
{
	static std::once_flag once;//确保只执行一次 避免重复初始化
	std::call_once(once, []()
		{
			WSADATA d{};
			const int rc = ::WSAStartup(MAKEWORD(2, 2), &d);
			if (rc != 0)
			{
				std::fprintf(stderr, "[net] WSAStartup failed , rc=%d\n", rc);
			}
		}
	);
}

inline int net_last_error()
{
	return ::WSAGetLastError();
}

inline bool is_would_block(int e)
{
	return e == WSAEWOULDBLOCK;
}

inline std::string error_text(int code)
{
	std::string out;
	LPWSTR wbuf = nullptr;
	const DWORD n = ::FormatMessageW(
		FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
		nullptr, static_cast<DWORD>(code), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
		reinterpret_cast<LPWSTR>(&wbuf), 0, nullptr);
	if (n != 0 && wbuf != nullptr)
	{
		int len = static_cast<int>(n);
		while (len > 0)
		{
			const wchar_t c = wbuf[len - 1];
			if (c != L'\n' && c != L'\r' && c != L' ' && c != L'\t')//c是wchar_t型
			{
				break;
			}
			--len;
		}
		out = utf16_to_utf8(wbuf, len);
		::LocalFree(wbuf);
	}
	if (out.empty())
	{
		out = "unknown net error " + std::to_string(code);
	}
	return out;
}

inline std::string error_text_now()
{
	return error_text(net_last_error());
}