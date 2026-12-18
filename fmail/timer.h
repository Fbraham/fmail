#pragma once
#include<limits>
#include<cstdint>
#include<unordered_map>
#include<vector>
#include<chrono>

//确保时钟准确
class mono_clock
{
public:
	static uint64_t now_ms()
	{
		return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>
			(std::chrono::steady_clock::now().time_since_epoch()).count());
	}
};

//小顶堆
//修改到期时间时 push新的 更新版本号 根据版本号来确定 对于废数据 偶尔清理一次就可以
class timer
{
public:
	static constexpr uint64_t k_never = (std::numeric_limits<uint64_t>::max)();

	uint64_t push(uint64_t id, uint64_t deadline_ms)
	{
		const uint64_t s = ++seq_;

		slot& sl = index_[id];
		sl.deadline = deadline_ms;
		sl.seq = s;

		entry e;
		e.deadline = deadline_ms;
		e.id = id;
		e.seq = s;
		heap_.push_back(e);
		sift_up(heap_.size() - 1);

		maybe_compact();
		return s;
	}

	bool cancel(uint64_t id)
	{
		const auto it = index_.find(id);
		if (it == index_.end()) { return false; }
		index_.erase(id);
		return true;
	}

	bool has(uint64_t id)const { return index_.find(id) != index_.end(); }

	uint64_t next_deadline()
	{
		//先清理垃圾
		drop_dead_head();
		return heap_.empty() ? k_never : heap_.front().deadline;
	}

	void pop_expired(uint64_t now, std::vector<uint64_t>& out)
	{
		for (;;)
		{
			drop_dead_head();
			if (heap_.empty() || heap_.front().deadline > now) { break; }

			const entry e = heap_.front();
			pop_head();

			out.push_back(e.id);//记录id

			const auto it = index_.find(e.id);
			if (it != index_.end() && it->second.seq == e.seq) { index_.erase(it); }
		}
	}

	void clear()
	{
		heap_.clear();
		index_.clear();
		seq_ = 0;
	}

	size_t tracked()const { return index_.size(); }
	size_t heap_size()const { return heap_.size(); }
	bool empty()const { return index_.empty(); }

	//处理版本号过低的垃圾
	size_t compact()
	{
		if (heap_.size() < index_.size() * 2 + 8) { return heap_.size(); }

		//重新建堆
		heap_.clear();
		heap_.reserve(index_.size());
		for (auto it = index_.begin(); it != index_.end(); it++)
		{
			entry e;
			e.deadline = it->second.deadline;
			e.seq = it->second.seq;
			e.id = it->first;
			heap_.push_back(e);
		}
		for (size_t i = heap_.size() / 2; i > 0; i--) { sift_down(i - 1); }

		return heap_.size();
	}
private:
	//堆元素
	struct entry
	{
		uint64_t deadline = 0;
		uint64_t id = 0;
		uint64_t seq = 0;
	};
	//索引表元素
	struct slot
	{
		uint64_t deadline = 0;
		uint64_t seq = 0;
	};

	//a b比较
	static bool less(const entry& a, const entry& b)
	{
		if (a.deadline != b.deadline) { return a.deadline < b.deadline; }//先比达到时间
		return a.seq < b.seq;//时间相同比版本号
	}
	//交换顺序
	void swap_at(size_t i, size_t j)
	{
		const entry t = heap_[i];
		heap_[i] = heap_[j];
		heap_[j] = t;
	}
	//子节点上浮
	void sift_up(size_t i)
	{
		while (i > 0)
		{
			const size_t p = (i - 1) / 2;
			if (!less(heap_[i], heap_[p])) { break; }//子节点大于父节点
			swap_at(i, p);
			i = p;
		}
	}
	//下潜
	void sift_down(size_t i)
	{
		const size_t n = heap_.size();
		for (;;)
		{
			const size_t l = i * 2 + 1;//左子
			const size_t r = l + 1;//右子
			size_t m = i;//暂时指针
			if (l < n && less(heap_[l], heap_[m])) { m = l; }
			if (r < n && less(heap_[r], heap_[m])) { m = r; }
			if (m == i) { break; }//比无可比
			swap_at(i, m);
			i = m;
		}
	}
	//弹出头元素
	void pop_head()
	{
		const size_t n = heap_.size();
		if (n == 0) { return; }//空堆
		heap_[0] = heap_[n - 1];//头顶元素在堆尾丢弃
		heap_.pop_back();
		if (!heap_.empty()) { sift_down(0); }//重排
	}
	//对应特殊删除删除的处理
	void drop_dead_head()
	{
		while (!heap_.empty())
		{
			const entry& e = heap_[0];
			const auto it = index_.find(e.id);
			if (it != index_.end() && it->second.seq == e.seq) { break; }//如果版本号确实一样就没问题
			pop_head();
		}
	}
	//定时清理
	void maybe_compact()
	{
		if (heap_.size() > index_.size() * 4 + 64) { compact(); }
	}

	std::vector<entry>heap_;//堆
	std::unordered_map<uint64_t, slot>index_;//索引表
	//id->slot
	uint64_t seq_ = 0;//全局版本号
};