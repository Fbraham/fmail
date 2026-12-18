#pragma once
#include"win_header.h"
#include"timer.h"

#include<cstddef>
#include<cstdint>
#include<mutex>
#include<string>
#include<unordered_map>

//登录成功后发一个随机 sid（写进 cookie）之后每个请求带着它来认人

class session
{
public:
	static constexpr uint64_t k_default_ttl_ms = 7ull * 24 * 60 * 60 * 1000;//7 天不动就过期
	static constexpr size_t k_sid_bytes = 32;//随机字节数（= 64 个十六进制字符）
	static constexpr size_t k_default_max_sessions = 65536;//同时在线的会话上限，防表无限涨

	//一条会话记录
	struct record
	{
		std::string sid;//session id
		std::string user;//用户名（登录时验过的那个）
		std::string fingerprint;//口令哈希串：改密码后就对不上 ⇒ 老会话自动失效
		uint64_t created_ms = 0;
		uint64_t seen_ms = 0;//最近一次活跃时间
		uint64_t expires_ms = 0;//到这个时间点就作废
	};

	explicit session(size_t max_sessions = k_default_max_sessions)
		: max_sessions_(max_sessions == 0 ? 1 : max_sessions) {
	}

	//建会话
	std::string create(const std::string& user, const std::string& fingerprint, uint64_t ttl_ms, uint64_t now_ms)
	{
		if (ttl_ms == 0) { ttl_ms = k_default_ttl_ms; }//使用默认

		if (user.empty())
		{
			std::lock_guard<std::mutex> lk(mu_);
			rejected_++;
			return std::string();
		}

		std::string sid;
		if (!make_sid(sid))
		{
			std::lock_guard<std::mutex> lk(mu_);
			rejected_++;
			return std::string();
		}

		std::lock_guard<std::mutex> lk(mu_);

		//表满：先清过期的；还满就拒（宁可挡住，也不让表无限涨）
		if (map_.size() >= max_sessions_)
		{
			evict_expired_locked(now_ms);
			if (map_.size() >= max_sessions_)
			{
				overflow_++;
				rejected_++;
				return std::string();
			}
		}

		record r;
		r.sid = sid;
		r.user = user;
		r.fingerprint = fingerprint;
		r.created_ms = now_ms;
		r.seen_ms = now_ms;
		r.expires_ms = now_ms + ttl_ms;

		if (!map_.emplace(sid, r).second)
		{
			rejected_++;//64 个十六进制还撞车，基本不可能，但撞了就拒
			return std::string();
		}
		created_++;
		return sid;
	}
	std::string create(const std::string& user, const std::string& fingerprint, uint64_t ttl_ms = k_default_ttl_ms)
	{
		return create(user, fingerprint, ttl_ms, mono_clock::now_ms());
	}

	//获取记录
	bool get(const std::string& sid, record& out, uint64_t now_ms)
	{
		std::lock_guard<std::mutex> lk(mu_);

		auto it = map_.find(sid);
		if (it == map_.end()) { miss_++; return false; }

		if (is_expired(it->second, now_ms)) { map_.erase(it); miss_++; return false; }
		out = it->second;
		hit_++;
		return true;
	}
	bool get(const std::string& sid, record& out)
	{
		return get(sid, out, mono_clock::now_ms());
	}

	//续期
	bool touch(const std::string& sid, const std::string& fingerprint, uint64_t ttl_ms, uint64_t now_ms)
	{
		if (ttl_ms == 0) { ttl_ms = k_default_ttl_ms; }//使用默认

		std::lock_guard<std::mutex> lk(mu_);

		auto it = map_.find(sid);
		if (it == map_.end()) { miss_++; return false; }
		if (is_expired(it->second, now_ms)) { map_.erase(it); miss_++; return false; }

		if (!fingerprint.empty() && it->second.fingerprint != fingerprint)
		{
			map_.erase(it);
			revoked_++;
			return false;
		}
		it->second.seen_ms = now_ms;
		it->second.expires_ms = now_ms + ttl_ms;
		hit_++;
		return true;
	}
	bool touch(const std::string& sid, const std::string& fingerprint, uint64_t ttl_ms = k_default_ttl_ms)
	{
		return touch(sid, fingerprint, ttl_ms, mono_clock::now_ms());
	}

	//注销这一条
	bool destroy(const std::string& sid)
	{
		std::lock_guard<std::mutex> lk(mu_);
		return map_.erase(sid) > 0;
	}

	//把某个用户的所有会话全踢掉 返回踢了几条。
	size_t destroy_user(const std::string& user)
	{
		std::lock_guard<std::mutex> lk(mu_);
		size_t n = 0;
		for (auto it = map_.begin(); it != map_.end(); )
		{
			if (it->second.user == user) { it = map_.erase(it); n++; }
			else { ++it; }
		}
		return n;
	}

	//返回清掉的条数
	size_t gc(uint64_t now_ms)
	{
		std::lock_guard<std::mutex> lk(mu_);
		return evict_expired_locked(now_ms);
	}
	size_t gc() { return gc(mono_clock::now_ms()); }

	size_t size() const { std::lock_guard<std::mutex> lk(mu_); return map_.size(); }
	void clear() { std::lock_guard<std::mutex> lk(mu_); map_.clear(); }
	size_t max_sessions() const { return max_sessions_; }

	uint64_t created() const { std::lock_guard<std::mutex> lk(mu_); return created_; }
	uint64_t hit() const { std::lock_guard<std::mutex> lk(mu_); return hit_; }
	uint64_t miss() const { std::lock_guard<std::mutex> lk(mu_); return miss_; }
	uint64_t revoked() const { std::lock_guard<std::mutex> lk(mu_); return revoked_; }
	uint64_t rejected() const { std::lock_guard<std::mutex> lk(mu_); return rejected_; }
	uint64_t overflow() const { std::lock_guard<std::mutex> lk(mu_); return overflow_; }

	std::string stats_text() const
	{
		std::lock_guard<std::mutex> lk(mu_);
		return "sessions=" + std::to_string(map_.size())
			+ "/" + std::to_string(max_sessions_)
			+ " created=" + std::to_string(created_)
			+ " hit=" + std::to_string(hit_)
			+ " miss=" + std::to_string(miss_)
			+ " revoked=" + std::to_string(revoked_)
			+ " rejected=" + std::to_string(rejected_)
			+ " overflow=" + std::to_string(overflow_);
	}

private:
	//到期
	static bool is_expired(const record& r, uint64_t now_ms) { return now_ms >= r.expires_ms; }

	//清过期 调用前必须已经持锁
	size_t evict_expired_locked(uint64_t now_ms)
	{
		size_t n = 0;
		for (auto it = map_.begin(); it != map_.end(); )
		{
			if (is_expired(it->second, now_ms)) { it = map_.erase(it); n++; }
			else { ++it; }
		}
		return n;
	}

	//生成随机sid  32 字节随机 -> 64 个十六进制字符
	static bool make_sid(std::string& out)
	{
		uint8_t buf[k_sid_bytes] = {};
		if (!BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, buf, static_cast<ULONG>(sizeof(buf)), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
		{
			return false;
		}

		static const char* k_hex = "0123456789abcdef";

		out.clear();
		out.reserve(k_sid_bytes * 2);

		for (size_t i = 0; i < k_sid_bytes; i++)
		{
			out.push_back(k_hex[(buf[i] >> 4) & 0x0fu]);
			out.push_back(k_hex[buf[i] & 0x0fu]);
		}
		return true;
	}

	mutable std::mutex mu_;

	std::unordered_map<std::string, record> map_;//核心会话表

	size_t max_sessions_;//表上限
	//统计
	uint64_t created_ = 0;
	uint64_t hit_ = 0;
	uint64_t miss_ = 0;
	uint64_t revoked_ = 0;
	uint64_t rejected_ = 0;
	uint64_t overflow_ = 0;
};
