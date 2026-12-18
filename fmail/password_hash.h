#pragma once
#include"win_header.h"

#include<cstddef>
#include<cstdint>
#include<string>
#include<vector>

class password_hash
{
public:
	static constexpr uint32_t k_iterations = 210000;//重复21W次 避免暴力算出来
	static constexpr size_t k_salt_len = 16;//随机盐长度
	static constexpr size_t k_hash_len = 32;//最后派生出来的哈希长度
	static constexpr const char* k_alg = "pbkdf2";//算法名
	static constexpr const char* k_digest = "sha256";//底层算法

	static bool derive(const std::string& pwd, const uint8_t* salt, size_t salt_len, uint8_t* out, size_t out_len, uint32_t iters = k_iterations)
	{
		if (salt == nullptr || out == nullptr || salt_len == 0 || out_len == 0 || iters == 0) { return false; }

		//声明算法提供者句柄
		BCRYPT_ALG_HANDLE h = nullptr;
		//BCRYPT_SUCCESS宏 判断状态是否成功
		//BCryptOpenAlgorithmProvider 打开加密算法提供者
		//BCRYPT_SHA256_ALGORITHM算法
		//BCRYPT_ALG_HANDLE_HMAC_FLAG 标志 使用HMAC
		if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(&h, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG))) { return false; }

		//const_cast 去const
		//PUCHAR等价于unsigned char*

		const NTSTATUS st = ::BCryptDeriveKeyPBKDF2(
			h,
			reinterpret_cast<PUCHAR>(const_cast<char*>(pwd.data())),
			static_cast<ULONG>(pwd.size()),
			const_cast<PUCHAR>(salt),
			static_cast<ULONG>(salt_len),
			static_cast<ULONGLONG>(iters),
			out,
			static_cast<ULONG>(out_len),
			0
		);
		//关闭加密算法提供者
		::BCryptCloseAlgorithmProvider(h, 0);
		return BCRYPT_SUCCESS(st);
	}
	static bool derive(const std::string& pwd, const std::vector<uint8_t>& salt, uint8_t* out, size_t out_len, uint32_t iters = k_iterations)
	{
		return derive(pwd, salt.data(), salt.size(), out, out_len, iters);
	}

	static bool random_salt(uint8_t* out, size_t len)
	{
		if (out == nullptr || len == 0) { return false; }
		//BCRYPT_USE_SYSTEM_PREFERRED_RNG对应标志位dwFlags
		return BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, out, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
	}
	static bool random_salt(std::vector<uint8_t>& out, size_t len)
	{
		out.assign(len, 0);
		return random_salt(out.data(), out.size());
	}

	//比较a b长度len的是否一致
	static bool equal_ct(const uint8_t* a, const uint8_t* b, size_t len)
	{
		if (a == nullptr || b == nullptr) { return false; }

		uint8_t diff = 0;
		//等时比较
		for (size_t i = 0; i < len; i++) { diff |= static_cast<uint8_t>(a[i] ^ b[i]); }
		return diff == 0;
	}

	//二进制字节组转为Base64
	//3B对应3*8b=24b 分为4*6 每组6个 转为10进制查表
	static std::string base64_encode(const uint8_t* p, size_t n)
	{
		if (p == nullptr || n == 0) { return std::string(); }
		static const char* k_tab = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		std::string s;

		s.reserve(4 * ((n + 2) / 3));//向上取整
		for (size_t i = 0; i < n; i += 3)
		{
			const size_t left = n - i;
			//对于16进制而言 满16进一 也就是二进制下的4位 故二进制左移16位 等同于16进制下的4位
			const uint32_t v = (static_cast<uint32_t>(p[i] << 16) |
				((left > 1 ? static_cast<uint32_t>(p[i + 1]) : 0u) << 8) |
				(left > 2 ? static_cast<uint32_t>(p[i + 2]) : 0u)
				);
			s.push_back(k_tab[(v >> 18) & 0x3fu]);
			s.push_back(k_tab[(v >> 12) & 0x3fu]);
			s.push_back(left > 1 ? k_tab[(v >> 6) & 0x3fu] : '=');
			s.push_back(left > 2 ? k_tab[v & 0x3fu] : '=');
		}
		return s;
	}
	static std::string base64_encode(const std::vector<uint8_t>& v) { return base64_encode(v.data(), v.size()); }
	//和上面相反
	static bool base64_decode(const std::string& s, std::vector<uint8_t>& out)
	{
		out.clear();
		if (s.empty() || (s.size() % 4) != 0) { return false; }//4的倍数

		for (size_t i = 0; i < s.size(); i += 4)
		{
			int v[4] = { 0,0,0,0 };
			int pad = 0;
			for (size_t k = 0; k < 4; k++)
			{
				const char c = s[i + static_cast<size_t>(k)];
				if (c == '=')
				{
					pad++;
					continue;
				}
				if (pad > 0) { return false; }//只能出现在最后一组
				v[k] = b64_val(c);
				if (v[k] < 0) { return false; }
			}
			if (pad > 0 && (i + 4) < s.size()) { return false; }
			if (pad > 2) { return false; }

			//和上面相反
			const uint32_t x = (static_cast<uint32_t>(v[0] << 18)) |
				(static_cast<uint32_t>(v[1] << 12)) |
				(static_cast<uint32_t>(v[2] << 6)) |
				(static_cast<uint32_t>(v[3]));
			out.push_back(static_cast<uint8_t>((x >> 16) & 0xffu));
			if (pad < 2) { out.push_back(static_cast<uint8_t>((x >> 8) & 0xffu)); }
			if (pad < 1) { out.push_back(static_cast<uint8_t>(x & 0xffu)); }
		}
		return true;
	}

	//组装
	static std::string make_stored_with_salt(const std::string& pwd, const uint8_t* salt, size_t salt_len, uint32_t iters = k_iterations)
	{
		if (salt == nullptr || salt_len == 0 || iters == 0) { return std::string(); }

		uint8_t hash[k_hash_len] = {};
		if (!derive(pwd, salt, salt_len, hash, sizeof(hash), iters)) { return std::string(); }
		return std::string(k_alg) + "$" + k_digest + "$" + std::to_string(iters) + "$"
			+ base64_encode(salt, salt_len) + "$" + base64_encode(hash, sizeof(hash));
	}
	static std::string make_stored(const std::string& pwd, uint32_t iters = k_iterations)
	{
		uint8_t salt[k_salt_len] = {};
		if (!random_salt(salt, sizeof(salt))) { return std::string(); }
		return make_stored_with_salt(pwd, salt, sizeof(salt), iters);
	}

	//检测
	static bool verify(const std::string& pwd, const std::string& stored)
	{
		std::string alg, digest, iters_s, salt_s, hash_s;
		if (!split_stored(stored, alg, digest, iters_s, salt_s, hash_s)) { return false; }
		if (alg != k_alg || digest != k_digest) { return false; }

		const uint64_t it = str_to_u64(iters_s);
		if (it == 0 || it > 0xffffffffull) { return false; }

		std::vector<uint8_t> salt;
		std::vector<uint8_t> want;
		if (!base64_decode(salt_s, salt) || salt.empty()) { return false; }
		if (!base64_decode(hash_s, want) || want.size() != k_hash_len) { return false; }

		uint8_t got[k_hash_len] = {};
		if (!derive(pwd, salt.data(), salt.size(), got, sizeof(got), static_cast<uint32_t>(it)))
		{
			return false;
		}
		return equal_ct(got, want.data(), k_hash_len);
	}

	//小工具
	static bool is_stored(const std::string& stored)
	{
		std::string a, d, i, s, h;
		return split_stored(stored, a, d, i, s, h) && a == k_alg && d == k_digest && str_to_u64(i) > 0;
	}
	static uint32_t stored_iterations(const std::string& stored)
	{
		std::string a, d, i, s, h;
		if (!split_stored(stored, a, d, i, s, h)) { return 0; }
		const uint64_t v = str_to_u64(i);
		return (v > 0xffffffffull) ? 0 : static_cast<uint32_t>(v);
	}
private:
	static int b64_val(char c)
	{
		if (c >= 'A' && c <= 'Z') { return c - 'A'; }
		if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
		if (c >= '0' && c <= '9') { return c - '0' + 52; }
		if (c == '+') { return 62; }
		if (c == '/') { return 63; }
		return -1;
	}

	//字符串转为int
	static uint64_t str_to_u64(const std::string& s)
	{
		if (s.empty()) { return 0; }

		uint64_t v = 0;
		for (size_t i = 0; i < s.size(); i++)
		{
			if (s[i] < '0' || s[i]>'9') { return 0; }
			//防溢出
			if (v > (0xffffffffffffffffull - static_cast<uint64_t>(s[i] - '0')) / 10ull) { return 0; }
			v = v * 10ull + static_cast<uint64_t>(s[i] - '0');
		}
		return v;
	}

	//pbkdf2 $ sha256 $ 迭代数 $ 盐 $ 哈希
	//5段
	static bool split_stored(const std::string& stored, std::string& alg,
		std::string& digest, std::string& iters, std::string& salt_b64, std::string& hash_b64)
	{
		std::string* out[5] = { &alg,&digest,&iters,&salt_b64,&hash_b64 };
		for (size_t k = 0; k < 5; k++) { out[k]->clear(); }

		size_t seq = 0;
		for (size_t k = 0; k < stored.size(); k++)
		{
			if (stored[k] == '$')
			{
				seq++;
				if (seq > 4) { return false; }
				continue;
			}
			out[seq]->push_back(stored[k]);
		}

		if (seq != 4) { return false; }
		for (size_t k = 0; k < 5; k++)
		{
			if (out[k]->empty()) { return false; }
		}
		return true;
	}
};