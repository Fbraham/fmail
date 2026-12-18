#pragma once
#include"timer.h"

#include<cstddef>
#include<cstdint>
#include<mutex>
#include<string>
#include<unordered_map>

//限流器

class rate_limiter
{
public:
	static constexpr size_t k_default_max_keys = 65536;//最多同时跟踪多少个 key

	explicit rate_limiter(size_t max_keys = k_default_max_keys)
		: max_keys_(max_keys == 0 ? 1 : max_keys) {
	}

	bool allow(const std::string& key, size_t limit, uint64_t window_ms, uint64_t now_ms)
	{
		std::lock_guard<std::mutex> lk(mu_);

		if (limit == 0 || window_ms == 0) { rejected_++; return false; }

		auto it = map_.find(key);
		if (it == map_.end())
		{
			//新key
			if (map_.size() >= max_keys_)
			{
				evict_expired_locked(now_ms);
				//清理后还没有空间
				if (map_.size() >= max_keys_)
				{
					overflow_++;
					rejected_++;
					return false;
				}
			}

			//有空间
			bucket b;
			b.start_ms = now_ms;
			b.window_ms = window_ms;
			b.count = 1;
			map_.emplace(key, b);
			allowed_++;
			return true;
		}

		bucket& b = it->second;
		b.window_ms = window_ms;//调用方换了窗口大小，就跟着换

		//窗口过去了
		if (now_ms >= b.start_ms + b.window_ms || now_ms < b.start_ms)
		{
			b.start_ms = now_ms;
			b.count = 1;
			allowed_++;
			return true;
		}

		//还在同一个窗口里
		if (b.count >= limit) { rejected_++; return false; }
		b.count++;
		allowed_++;
		return true;
	}
	//用系统时钟
	bool allow(const std::string& key, size_t limit, uint64_t window_ms)
	{
		return allow(key, limit, window_ms, mono_clock::now_ms());
	}

	//窗口内还能再来几次
	size_t remaining(const std::string& key, size_t limit, uint64_t now_ms) const
	{
		std::lock_guard<std::mutex> lk(mu_);

		auto it = map_.find(key);
		if (it == map_.end()) { return limit; }

		const bucket& b = it->second;
		if (now_ms >= b.start_ms + b.window_ms || now_ms < b.start_ms) { return limit; }
		return (b.count >= limit) ? 0 : (limit - b.count);
	}
	size_t remaining(const std::string& key, size_t limit) const
	{
		return remaining(key, limit, mono_clock::now_ms());
	}

	//还要多久窗口才重开
	uint64_t retry_after_ms(const std::string& key, uint64_t now_ms) const
	{
		std::lock_guard<std::mutex> lk(mu_);

		auto it = map_.find(key);
		if (it == map_.end()) { return 0; }

		const bucket& b = it->second;
		if (now_ms >= b.start_ms + b.window_ms || now_ms < b.start_ms) { return 0; }
		return b.start_ms + b.window_ms - now_ms;
	}
	uint64_t retry_after_ms(const std::string& key) const
	{
		return retry_after_ms(key, mono_clock::now_ms());
	}

	//把某个key的计数抹掉
	bool reset(const std::string& key)
	{
		std::lock_guard<std::mutex> lk(mu_);
		return map_.erase(key) > 0;
	}

	void clear()
	{
		std::lock_guard<std::mutex> lk(mu_);
		map_.clear();
	}

	size_t size() const
	{
		std::lock_guard<std::mutex> lk(mu_);
		return map_.size();
	}
	size_t max_keys() const { return max_keys_; }

	//真正清掉的个数
	size_t gc(uint64_t now_ms)
	{
		std::lock_guard<std::mutex> lk(mu_);
		return evict_expired_locked(now_ms);
	}
	size_t gc() { return gc(mono_clock::now_ms()); }

	uint64_t allowed() const { std::lock_guard<std::mutex> lk(mu_); return allowed_; }
	uint64_t rejected() const { std::lock_guard<std::mutex> lk(mu_); return rejected_; }
	uint64_t overflow() const { std::lock_guard<std::mutex> lk(mu_); return overflow_; }

	std::string stats_text() const
	{
		std::lock_guard<std::mutex> lk(mu_);
		return "keys=" + std::to_string(map_.size())
			+ "/" + std::to_string(max_keys_)
			+ " allowed=" + std::to_string(allowed_)
			+ " rejected=" + std::to_string(rejected_)
			+ " overflow=" + std::to_string(overflow_);
	}

private:
	//key的计数桶
	struct bucket
	{
		uint64_t start_ms = 0;//本窗口开始时间
		uint64_t window_ms = 0;//窗口长度
		size_t count = 0;//本窗口已经放行了几次
	};

	//清过期桶
	size_t evict_expired_locked(uint64_t now_ms)
	{
		size_t n = 0;
		for (auto it = map_.begin(); it != map_.end(); )
		{
			const bucket& b = it->second;
			if (now_ms >= b.start_ms + b.window_ms || now_ms < b.start_ms)
			{
				it = map_.erase(it);
				n++;
			}
			else { ++it; }
		}
		return n;
	}

	mutable std::mutex mu_;

	std::unordered_map<std::string, bucket> map_;//key->bucket 核心表

	size_t max_keys_;//最多跟踪数量
	//统计
	uint64_t allowed_ = 0;
	uint64_t rejected_ = 0;
	uint64_t overflow_ = 0;
};
