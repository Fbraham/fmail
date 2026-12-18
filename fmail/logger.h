#pragma once
//基于原子操作 而不是较慢的加锁 更不是开销更大的queue
//异步处理
#ifdef _WIN32
#  include <io.h>
#  include <stdio.h>
#else
#  include <unistd.h>
#  include <stdio.h>
#endif

static inline int log_commit(FILE* fp) {
#ifdef _WIN32
	return _commit(_fileno(fp));
#else
	return fsync(fileno(fp));
#endif
}
#include<cstdint>
#include<cstddef>
#include<atomic>
#include<cstring>
#include<cstdarg>
#include<cstdio>
#include<ctime>
#include<chrono>
#include<thread>
#include"win_header.h"//把污染确定在一个头文件
#include<string>
#include<memory>
#include<mutex>
#include<vector>
#include<condition_variable>
#include<climits>

//先确定类型
enum class log_level :uint32_t
{
	trace = 0, debug, info, warn, error, fatal, off
};
inline const char* log_level_tag(log_level lv)
{
	switch (lv)
	{
	case log_level::trace:return"TRACE";
	case log_level::debug:return"DEBUG";
	case log_level::info:return"INFO ";
	case log_level::warn:return"WARN ";
	case log_level::error:return"ERROR";
	case log_level::fatal:return"FATAL";
	default:return"OFF  ";
	}
}

//全是内部，自己用的 用namespace
namespace log_detail
{
	//常数
	constexpr size_t k_slot_count = 1024;//2的幂
	constexpr size_t k_slot_mask = k_slot_count - 1;//%1024等价&1023 但后者速度快
	constexpr size_t k_max_msg = 512;
	constexpr size_t k_line_cap = 1024;//一行的上限

	//slot的状态
	enum slot_state :uint32_t
	{
		k_slot_free = 0,
		k_slot_writing = 1,
		k_slot_ready = 2
	};
	//slot本体
	struct log_slot
	{
		std::atomic<uint32_t>state{ k_slot_free };//确保原子操作
		uint64_t ts_ms = 0;//时间戳
		uint64_t tid = 0;//线程标识
		const char* file = "";
		const char* func = "";
		uint32_t line = 0;//行
		uint32_t level = 0;//对应上面的log_level
		uint32_t len = 0;
		char msg[k_max_msg];
	};
	//因为按字节段读取 避免同一字节段不同变量多次读取开销大 可以选择填充
	//因此需要填充工具
	struct line_buf
	{
		char* p;
		size_t cap;
		size_t n = 0;

		void put(const char* s, size_t len)
		{
			if (n >= cap || len == 0) { return; }
			const size_t tem = cap - n;
			const size_t res = len < tem ? len : tem;
			std::memcpy(p + n, s, res);
			n += res;
		}
		void putc(char let)
		{
			if (n < cap) { p[n++] = let; }
		}
		void puts(const char* str)
		{
			put(str, std::strlen(str));
		}
		void putf(const char* f, ...)
		{
			if (n >= cap) { return; }
			size_t tem = cap - n;
			va_list ap;
			va_start(ap, f);
			const int res_num = std::vsnprintf(p + n, tem, f, ap);
			va_end(ap);
			if (res_num <= 0) { return; }
			n += static_cast<size_t>(res_num) < tem ? static_cast<size_t>(res_num) : tem - 1;
		}
		//时间戳转为标准时间
		void put_time(uint64_t ms)
		{
			const time_t secs = static_cast<time_t>(ms / 1000);
			const unsigned msec = static_cast<unsigned>(ms % 1000);
			std::tm tmv{};

			//判断平台
#if defined(_MSC_VER)
			if (localtime_s(&tmv, &secs) != 0) { return; }
#else
			if (localtime_r(&secs, &tmv) == nullptr) { return; }
#endif
			char ts[32];
			const size_t k = std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
			put(ts, k);
			putf(".%03u", msec);

		}
	};
	inline uint64_t now_ms()
	{
		using namespace std::chrono;
		return static_cast<uint64_t>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());//count将duration转为整数
	}
	inline uint64_t current_thread_id()
	{
		//为了获得直接的线程id 引入windows.h 但是为了避免头文件污染 额外创建一个
		return static_cast<uint64_t>(GetCurrentThreadId());
	}
	inline const char* base_name(const char* path)//找到对应的文件名
	{
		const char* b = path;
		for (const char* i = path; *i != '\0'; i++)
		{
			if (*i == '/' || *i == '\\')
			{
				b = i + 1;
			}
		}
		return b;
	}
#if defined(_WIN32)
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
#endif
}
//sink
class log_sink//抽象基类
{
public:
	virtual ~log_sink() {}
	virtual void write(const char* data, size_t len) = 0;//纯虚函数
	virtual void flush() {}
};
class log_console_sink :public log_sink
{
public:
	explicit log_console_sink(std::FILE* out = stdout) { out_ = out; }
	void write(const char* data, size_t len) override
	{
		if (out_ == nullptr) { return; }
		std::fwrite(data, 1, len, out_);
	}
	void flush()override
	{
		if (out_ != nullptr) { std::fflush(out_); }
	}
private:
	std::FILE* out_;
};
class log_file_sink :public log_sink
{
private:
	FILE* fp = nullptr;
	bool sync_ = false;
public:
	void close()
	{
		if (fp != nullptr)
		{
			std::fflush(fp);
			std::fclose(fp);
			fp = nullptr;
		}
	}
	bool open(const std::string& utf8_path, bool sync_each_batch = false)//sync决定是否把一批数据刷入底层（也就是外部的fflush）
	{
		close();
		sync_ = sync_each_batch;//false决定依赖缓冲区 提高了性能 可能丢失日志
		const std::wstring wide = log_detail::utf8_to_utf16(utf8_path);
		if (wide.empty()) { return false; }
		FILE* f = nullptr;
		if (_wfopen_s(&f, wide.c_str(), L"ab") != 0) { return false; }//_wfopen_s支持更多 ab模式 a追加 b二进制
		fp = f;
		return fp != nullptr;
	}
	void write(const char* data, size_t len)override
	{
		if (fp != nullptr)
		{
			std::fwrite(data, 1, len, fp);
		}
	}
	void flush()override
	{
		if (fp == nullptr) { return; }
		std::fflush(fp);
		if (sync_)//比fflush管的更宽，决定了是否由缓存到磁盘
		{
			log_commit(fp);
			//_commit(_fileno(fp));//内核到磁盘
			//commit提交到磁盘 （int）_fileno()返回int 文件描述符
		}
	}
	~log_file_sink()override
	{
		close();
	}
	bool ok()const
	{
		return fp != nullptr;
	}
	void set_sync(bool on)
	{
		sync_ = on;
	}
};

//logger本体
class logger//生产者消费者
{
private:
	std::unique_ptr<log_detail::log_slot[]>slots_;//槽数 unique_ptr保证唯一
	size_t read_pos_ = 0;//消费者读到哪里

	std::atomic<uint64_t> claimed_{ 0 };//取号器
	std::atomic<uint32_t>level_{ static_cast<uint32_t>(log_level::info) };//级别
	std::atomic<bool>running{ false };//是否在跑
	std::atomic<bool>flush_now_{ false };//请求刷一次
	std::atomic<uint64_t>flush_done_{ 0 };//刷了几次
	std::atomic<uint64_t>submitted_{ 0 };//提交了几次
	std::atomic<uint64_t>written_{ 0 };//写出次数
	std::atomic<uint64_t>dropped_{ 0 };//丢弃次数
	std::atomic<uint64_t> last_drop_report = 0;//上次报告的丢弃数

	std::thread  worker_;//后台进程
	std::mutex ctcl_mtx_;//保护stop start
	mutable std::mutex cfg_mtx_;//保护 pattern_ sinks_ owned_   在常函数里面也能修改值
	std::mutex wait_mtx_;//配合wait_cv_
	std::condition_variable wait_cv_;//唤醒后台进程
	std::string pattern_;//格式串
	std::vector<log_sink*> sinks_;//借用的出口
	std::vector<std::unique_ptr<log_sink>> owned_;//拥有的出口

public:
	static constexpr size_t k_queue_size = log_detail::k_slot_count;
	logger()
	{
		slots_.reset(new log_detail::log_slot[k_queue_size]);
		//slots_ = new log_detail::log_slot[k_queue_size];
		pattern_ = "[{time}] [{level}] T{tid} {file}:{line} {func}() - {msg}";
		add_console(stdout);
	}
	~logger()
	{
		stop();
	}
	//同理 禁止拷贝构造 赋值
	logger(const logger&) = delete;
	logger& operator=(const logger&) = delete;

	//---------------------------生命周期-----------------------------------------------------------
	bool start()
	{
		std::lock_guard<std::mutex>lk(ctcl_mtx_);
		if (running.load(std::memory_order_acquire)) { return true; }//确保读取顺序
		running.store(true, std::memory_order_release);//幂等性
		worker_ = std::thread([this] {worker_loop(); });
		return true;
	}
	void stop()
	{
		{
			std::lock_guard<std::mutex>lk(ctcl_mtx_);
			if (!worker_.joinable()) { return; }
			running.store(false, std::memory_order_release);//确保读取顺序
			wait_cv_.notify_all();//唤醒所有线程
			worker_.join();//所有线程完成后才完成函数
		}

	}
	bool flush(uint32_t timeout_ms = 2000)
	{
		//先判断worker是否活着
		bool alive = false;
		{
			std::lock_guard<std::mutex>lk(ctcl_mtx_);
			alive = worker_.joinable();
		}
		if (!alive)
		{
			flush_sinks();
			return true;
		}
		//等账平
		const uint64_t want_msg_ = submitted_.load(std::memory_order_acquire);
		const auto deadline = std::chrono::steady_clock::now() + static_cast<std::chrono::milliseconds>(timeout_ms);
		flush_now_.store(true, std::memory_order_release);
		wait_cv_.notify_all();
		while (written_.load(std::memory_order_acquire) + dropped_.load(std::memory_order_acquire) < want_msg_)//等到状态一致
		{
			if (std::chrono::steady_clock::now() > deadline) { return false; }
			std::this_thread::yield();
		}

		const uint64_t want = flush_done_.load(std::memory_order_acquire) + 1;
		for (;;)
		{
			flush_now_.store(true, std::memory_order_release);
			wait_cv_.notify_all();
			if (flush_done_.load(std::memory_order_acquire) >= want) { break; }
			if (std::chrono::steady_clock::now() > deadline) { return false; }
			std::this_thread::yield();
		}
		return true;
	}

	//-----------------------------配置---------------------------------------
	void set_level(log_level lv)
	{
		level_.store(static_cast<uint32_t>(lv), std::memory_order_relaxed);
	}
	log_level level()
	{
		return static_cast<log_level>(level_.load(std::memory_order_relaxed));
	}
	bool enable(log_level lv)
	{
		//只有level等级大于设定的才会有资格准备打印
		return (static_cast<uint32_t>(lv) >= level_.load(std::memory_order_relaxed));
	}
	void set_format(const std::string& pat)
	{
		std::lock_guard<std::mutex>lk(cfg_mtx_);
		pattern_ = pat;
	}
	std::string format()const
	{
		std::lock_guard<std::mutex>lk(cfg_mtx_);
		return pattern_;
	}

	//------------------输出------------------------------------------------------------------------
	log_sink* add_console(std::FILE* out = stdout)
	{
		std::unique_ptr<log_sink>s(new log_console_sink(out));
		log_sink* raw = s.get();
		add_owned(std::move(s));
		return raw;
	}
	log_sink* add_file(const std::string& utf8_path, bool sync_each_batch = false)
	{
		std::unique_ptr<log_file_sink>s(new log_file_sink());
		if (!s->open(utf8_path, sync_each_batch)) { return nullptr; }
		log_sink* raw = s.get();//父子类
		add_owned(std::move(s));
		return raw;
	}
	void add_sink(log_sink* s)
	{
		if (s == nullptr) { return; }
		std::lock_guard<std::mutex>lk(cfg_mtx_);
		sinks_.push_back(s);
	}
	//---------------------打日志入口--------------
	void submit(log_level lv, const char* file, int line, const char* func, const char* fmt, ...)//提供第二个更加方便的接口
	{
		va_list ap;
		va_start(ap, fmt);
		submit_v(lv, file, line, func, fmt, ap);
		va_end(ap);
	}
	void submit_v(log_level lv, const char* file, int line, const char* func, const char* fmt, va_list ap)
	{
		//fmt不能为空
		if (!enable(lv)) { return; }
		if (fmt == nullptr) { fmt = "(null fmt)"; }
		ensure_start();

		submitted_.fetch_add(1, std::memory_order_relaxed);//开始算进入了系统
		//取号
		//应该先抢到位置再取号 避免号丢失
		log_detail::log_slot* sp = nullptr;//s不能直接定义为nullptr
		for (int spin = 0; spin < static_cast<int>(log_detail::k_slot_count); spin++)
		{
			uint64_t pos = claimed_.load(std::memory_order_relaxed);
			log_detail::log_slot& t = slots_[pos & log_detail::k_slot_mask];
			uint32_t expect = log_detail::k_slot_free;
			if (t.state.compare_exchange_strong(expect, log_detail::k_slot_writing, std::memory_order_acq_rel, std::memory_order_relaxed))//free->writing->ready->free
			{
				//确定了位置
				//现在才取号
				//CAS保证不回退
				const uint64_t want = pos + 1;
				claimed_.compare_exchange_strong(pos, want, std::memory_order_release, std::memory_order_relaxed);
				//claimed_.store(pos + 1, std::memory_order_release);
				sp = &t;
				break;
			}
			if (expect == log_detail::k_slot_ready) { break; }
			std::this_thread::yield();//如果都在抢 让一让

		}
		if (sp == nullptr)
		{
			dropped_.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		log_detail::log_slot& s = *sp;
		//写入
		s.ts_ms = log_detail::now_ms();
		s.tid = log_detail::current_thread_id();
		s.file = (file != nullptr) ? file : "";
		s.func = (func != nullptr) ? func : "";
		s.line = (line > 0) ? static_cast<uint32_t>(line) : 0u;
		s.level = static_cast<uint32_t>(lv);

		const int k = std::vsnprintf(s.msg, log_detail::k_max_msg, fmt, ap);
		size_t len = (k > 0) ? static_cast<size_t>(k) : 0u;
		if (len >= log_detail::k_max_msg)
		{
			len = log_detail::k_max_msg - 1;
		}
		s.len = static_cast<uint32_t>(len);

		if (lv >= log_level::fatal)
		{
			flush_now_.store(true, std::memory_order_relaxed);//尽快刷盘
		}
		s.state.store(log_detail::k_slot_ready, std::memory_order_release);
		wait_cv_.notify_one();
	}

	//--------------------统计量-------------------
	uint64_t submitted()const
	{
		return submitted_.load(std::memory_order_relaxed);
	}
	uint64_t written()const
	{
		return written_.load(std::memory_order_relaxed);
	}
	uint64_t dropped()const
	{
		return dropped_.load(std::memory_order_relaxed);
	}
	uint64_t pending()const//提交了但是没有写出去的
	{
		return (submitted() > written() + dropped()) ? (submitted() - written() - dropped()) : 0;
	}
	void reset_stats()//统计归零
	{
		submitted_.store(0, std::memory_order_relaxed);
		written_.store(0, std::memory_order_relaxed);
		dropped_.store(0, std::memory_order_relaxed);
		//last_drop_report = 0;
		last_drop_report.store(0, std::memory_order_relaxed);
	}
private:
	void ensure_start()
	{
		if (running.load(std::memory_order_acquire)) { return; }
		start();
	}
	void add_owned(std::unique_ptr<log_sink>s)
	{
		std::lock_guard<std::mutex>lk(cfg_mtx_);
		sinks_.push_back(s.get());
		owned_.push_back(std::move(s));
	}
	//--------------------------------------后台进程-----------------------
	void worker_loop()
	{
		for (;;)
		{
			size_t n = drain_batch();
			if (n == 0)
			{
				if (!running.load(std::memory_order_acquire))
				{
					break;
				}
				std::unique_lock<std::mutex>lk(wait_mtx_);
				wait_cv_.wait_for(lk, std::chrono::milliseconds(1));
			}
		}
		flush_sinks();
	}
	size_t drain_batch()
	{
		std::string pat;
		{
			std::lock_guard<std::mutex>lk(cfg_mtx_);
			pat = pattern_;
		}
		size_t n = 0;
		char line[log_detail::k_line_cap];
		for (; n < k_queue_size; n++)
		{
			log_detail::log_slot& s = slots_[read_pos_ & log_detail::k_slot_mask];
			if (s.state.load(std::memory_order_acquire) != log_detail::k_slot_ready)
			{
				break;
			}
			//写出去
			const size_t len = format_line(pat, s, line, sizeof(line));
			write_all(line, len);
			//归还
			s.state.store(log_detail::k_slot_free, std::memory_order_release);
			read_pos_++;
			written_.fetch_add(1, std::memory_order_relaxed);
		}
		if (n > 0)
		{
			flush_sinks();
			report_drops();
		}
		if (flush_now_.exchange(false, std::memory_order_acq_rel))//原子的读改写
		{
			flush_sinks();
			flush_done_.fetch_add(1, std::memory_order_release);
		}
		return n;
	}
	static size_t format_line(const std::string& pat, const log_detail::log_slot& s, char* out, size_t cap)
	{
		log_detail::line_buf w{ out,cap };
		size_t i = 0;
		while (i < pat.size())
		{
			//找到{再找到}是重点
			if (pat[i] != '{')
			{
				w.putc(pat[i]);
				i++;
				continue;
			}
			const size_t j = pat.find('}', i + 1);
			if (j == std::string::npos)
			{
				w.put(pat.c_str() + i, pat.size() - i);
				break;
			}
			const std::string tok = pat.substr(i + 1, j - i - 1);
			if (tok == "time") { w.put_time(s.ts_ms); }
			else if (tok == "level") { w.put(log_level_tag(static_cast<log_level>(s.level)), 5); }
			else if (tok == "tid") { w.putf("%6llu", static_cast<unsigned long long>(s.tid)); }
			else if (tok == "file") { w.puts(log_detail::base_name(s.file)); }
			else if (tok == "func") { w.puts(s.func); }
			else if (tok == "line") { w.putf("%u", s.line); }
			else if (tok == "msg") { w.put(s.msg, s.len); }
			else { w.put(tok.c_str(), tok.size()); }
			i = j + 1;//直接跳过
		}
		//w.putc('\n');
		if (w.n < cap) { out[w.n++] = '\n'; }
		else if (cap > 0) { out[cap - 1] = '\n'; }
		return w.n;
	}
	void write_all(const char* data, size_t len)
	{
		std::lock_guard<std::mutex>lk(cfg_mtx_);
		for (log_sink* s : sinks_) { s->write(data, len); }//从sinks_取出来赋值
	}
	void flush_sinks()
	{
		std::lock_guard<std::mutex>lk(cfg_mtx_);
		for (log_sink* s : sinks_) { s->flush(); }
	}
	void report_drops()
	{
		const uint64_t d = dropped_.load(std::memory_order_relaxed);
		const uint64_t last = last_drop_report.load(std::memory_order_relaxed);
		if (d == last_drop_report) { return; }

		const uint64_t inc = d > last ? d - last : d;
		last_drop_report.store(d, std::memory_order_relaxed);

		char buf[128];
		const int k = std::snprintf(buf, sizeof(buf), "[logger] dropped %llu entries (total %llu)\n",
			static_cast<unsigned long long>(inc), static_cast<unsigned long long>(d));
		if (k > 0) { write_all(buf, static_cast<size_t>(k)); }
	}
};
//--------------------全局入口--------------
inline logger& log_instance()
{
	static logger inst;//only one
	return inst;
}
#define FM_LOG(level,...)\
  do\
  {\
	  if (::log_instance().enable(level))\
	  {\
		  ::log_instance().submit((level), __FILE__, __LINE__, __func__, __VA_ARGS__); \
	  }\
  } while (0)
#define FM_LOG_TRACE(...) FM_LOG(::log_level::trace,__VA_ARGS__)
#define FM_LOG_DEBUG(...) FM_LOG(::log_level::debug,__VA_ARGS__)
#define FM_LOG_INFO(...) FM_LOG(::log_level::info,__VA_ARGS__)
#define FM_LOG_WARN(...) FM_LOG(::log_level::warn,__VA_ARGS__)
#define FM_LOG_ERROR(...) FM_LOG(::log_level::error,__VA_ARGS__)
#define FM_LOG_FATAL(...) FM_LOG(::log_level::fatal,__VA_ARGS__)