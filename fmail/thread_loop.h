#pragma once
/*start() 一次雇好 N 个工人线程
submit() 把任务扔进队列；工人们自己抢着从队列里拿活干
stop() 让工人们把手上的活干完（或立刻丢队列）后退出。*/
#include<atomic>
#include<chrono>
#include<cstddef>
#include<deque>
#include<functional>
#include<mutex>
#include<string>
#include<thread>
#include<utility>
#include<vector>
#include<condition_variable>

class thread_pool
{
public:
	using task_fn = std::function<void()>;//捕获的和任务全程
	static constexpr size_t k_default_max_queue = 65536;

	explicit thread_pool(size_t workers = 0, size_t max_queue = k_default_max_queue)
		:worker_want_(workers == 0 ? auto_workers() : workers),
		max_queue_(max_queue == 0 ? 1 : max_queue) {
	}
	~thread_pool() { stop(); }

	thread_pool(const thread_pool&) = default;
	thread_pool& operator=(const thread_pool&) = default;


	static size_t auto_workers()
	{
		const unsigned hw = std::thread::hardware_concurrency();
		if (hw <= 1) { return 1; }//留一个系统
		return static_cast<size_t>(hw)-1;
	}//默认开多少线程

	bool start()
	{
		{
			std::lock_guard<std::mutex>lk(mtx_);
			if (started_) { return true; }
			quit_ = false;
			started_ = true;
		}

		std::vector<std::thread>tmp;
		tmp.reserve(worker_want_);
		try
		{
			for (size_t i = 0; i < worker_want_; i++)
			{
				tmp.emplace_back([this] {worker_loop(); });//直接构造 避免移动开销
			}
		}
		catch (...)
		{
			{
				std::lock_guard<std::mutex>lk(mtx_);
				quit_ = true;
				started_ = false;
			}

			cv_.notify_all();

			for (size_t i = 0; i < tmp.size(); i++)
			{
				if (tmp[i].joinable()) { tmp[i].join(); }
			}
			return false;
		}

		std::lock_guard<std::mutex>lk(mtx_);
		worker_ = std::move(tmp);
		return true;
	}

	void stop(bool drain = true)//true任务结束线程退（析构用） false不管待办 结束直接退（快速退出用）
	{
		//避免多个多个线程抢
		{
			std::lock_guard<std::mutex>lk(mtx_);
			if (!started_) { return; }
			if (stopping_.exchange(true, std::memory_order_acq_rel)) { return; }
		}

		{
			std::lock_guard<std::mutex>lk(mtx_);
			//第二种模式
			if (!drain) { q_.clear(); }
			quit_ = true;
		}
		cv_.notify_all();

		for (size_t i = 0; i < worker_.size(); i++)
		{
			if (worker_[i].joinable()) { worker_[i].join(); }
		}

		std::lock_guard<std::mutex>lk(mtx_);
		worker_.clear();
		started_ = false;
		stopping_.store(false, std::memory_order_release);
	}

	bool started()const
	{
		std::lock_guard<std::mutex>lk(mtx_);
		return started_;
	}

	bool submit(task_fn f)
	{
		if (!f) { return false; }

		std::lock_guard<std::mutex>lk(mtx_);
		if (!started_ || quit_)
		{
			rejected_++;
			return false;
		}
		if (q_.size() >= max_queue_)
		{
			rejected_++;
			return false;
		}

		q_.push_back(f);
		cv_.notify_one();
		return true;
	}
	bool wait_idle(uint32_t timeout_ms = 0)
	{
		std::unique_lock<std::mutex>lk(mtx_);
		if (idle_locked()) { return true; }

		if (timeout_ms == 0)
		{
			idle_cv_.wait(lk, [this] {return idle_locked(); });
			return true;
		}
		return idle_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), [this] {return idle_locked(); });
	}

	size_t worker_count()const
	{
		std::lock_guard<std::mutex>lk(mtx_);
		return started_ ? worker_.size() : 0;
	}
	size_t worker_want()const { return worker_want_; }
	size_t queue_capacity()const { return max_queue_; }
	size_t pending()const
	{
		std::lock_guard<std::mutex>lk(mtx_);
		return q_.size();
	}
	size_t busy()const
	{
		std::lock_guard<std::mutex>lk(mtx_);
		return busy_;
	}
	uint64_t done()const
	{
		std::lock_guard<std::mutex>lk(mtx_);
		return done_;
	}
	uint64_t failed()const
	{
		std::lock_guard<std::mutex>lk(mtx_);
		return failed_;
	}
	uint64_t rejected()const
	{
		std::lock_guard<std::mutex>lk(mtx_);
		return rejected_;
	}
	std::string stats_text()const
	{
		std::lock_guard<std::mutex>lk(mtx_);
		std::string s = "workers=" + std::to_string(started_ ? worker_.size() : 0)
			+ " cap=" + std::to_string(max_queue_)
			+ " pending" + std::to_string(q_.size())
			+ " busy=" + std::to_string(busy_)
			+ " done=" + std::to_string(done_)
			+ " failed=" + std::to_string(failed_)
			+ " rejected=" + std::to_string(rejected_);
		return s;
	}
private:
	//调用前必须加锁
	bool idle_locked()const { return q_.empty() && busy_ == 0; }

	void worker_loop()
	{
		for (;;)
		{
			task_fn job;
			{
				std::unique_lock<std::mutex>lk(mtx_);
				cv_.wait(lk, [this] {return quit_ || !q_.empty(); });//要么有活干 要么离开
				if (q_.empty()) { break; }
				job = std::move(q_.front());//待办不为0 有活干
				q_.pop_front();
				busy_++;
			}

			bool threw = false;
			try
			{
				job();
			}
			catch (...)
			{
				threw = true;
			}

			{
				std::lock_guard<std::mutex>lk(mtx_);
				busy_--;
				done_++;
				if (threw == true) { failed_++; }
				if (idle_locked()) { idle_cv_.notify_all(); }
			}
		}
	}

	mutable std::mutex mtx_;//保护下面非原子性成员
	std::condition_variable cv_;//有活
	std::condition_variable idle_cv_;//无货

	std::vector<std::thread> worker_;//执行者
	std::deque<task_fn>q_;//待办事项

	size_t worker_want_ = 1;
	size_t max_queue_ = k_default_max_queue;
	size_t busy_ = 0;
	uint64_t done_ = 0;
	uint64_t failed_ = 0;
	uint64_t rejected_ = 0;

	bool started_ = false;
	bool quit_ = false;//stop后
	std::atomic<bool>stopping_{ false };//检查有无进程在stop的join段
};