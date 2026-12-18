#pragma once
#include"Object_pool.h"
#include"page.h"
#include"file_io.h"

#include<cstddef>
#include<cstdint>
#include<unordered_map>

//淘汰使用CLOCK算法 避免LRU频繁的对位置变动
//frame是buffer_pool的基本单位 page是file下一级

//帧的管理信息
struct frame_meta
{
	page_id id = k_invalid_page;//帧在那一页
	uint32_t pin_count = 0;//几人使用
	bool dirty = false;//修改过 还没写入磁盘
	bool ref = false;//CLOCK算法的标识位
};

template<size_t N>
class buffer_pool
{
public:
	static_assert(N > 0, "至少有一帧");
	static constexpr size_t k_none = static_cast<size_t>(-1);//这个取不到

	struct stats
	{
		uint64_t hits = 0;//页在内存里
		uint64_t misses = 0;//页在磁盘里
		uint64_t reads = 0;//读盘次数
		uint64_t writes = 0;//写盘次数 flush+淘汰写回
		uint64_t evictions = 0;//淘汰的帧数
		uint64_t full_fail = 0;//无空间次数
		uint64_t write_fail = 0;//写回失败次数
		uint64_t bad_pages = 0;//读页出问题的次数（读失败 / 页号不符 / 整页自检不过，都算）
	};

	explicit buffer_pool(file& f) :file_(&f)
	{
		for (size_t i = 0; i < N; i++)
		{
			fps_[i] = frames_.acquire();
		}
	}
	~buffer_pool()
	{
		flush_all();
		for (size_t i = 0; i < N; i++)
		{
			frames_.release(fps_[i]);
		}
	}
	buffer_pool(const buffer_pool&) = delete;
	buffer_pool& operator=(const buffer_pool&) = delete;

	//拿页
	//在磁盘取一页 dirty为false
	page* fetch(page_id id)
	{
		if (id == k_invalid_page) { return nullptr; }
		page* hit = lookup(id);
		if (hit != nullptr) { return hit; }

		const size_t f = acquire_frame();
		if (f == k_none) { return nullptr; }

		//读失败
		if (!file_->read_page(id, *fps_[f]))
		{
			st_.bad_pages++;
			return nullptr;
		}
		//要的id和取的id不一致
		if (!fps_[f]->id_is(id))
		{
			st_.bad_pages++;
			return nullptr;
		}
		if (!fps_[f]->verify())
		{
			st_.bad_pages++;
			return nullptr;
		}

		st_.reads++;
		return install(f, id, false);

	}
	//新建一页 dirty为true
	page* fetch_new(page_id id, page_type t)
	{
		if (id == k_invalid_page) { return nullptr; }

		if (map_.find(id) != map_.end()) { return nullptr; }//有就不动

		const size_t f = acquire_frame();
		if (f == k_none) { return nullptr; }

		fps_[f]->init(id, t);
		return install(f, id, true);
	}
	//有就用 没有就建
	page* fetch_or_create(page_id id, page_type t)
	{
		if (id == k_invalid_page) { return nullptr; }
		page* hit = lookup(id);
		if (hit != nullptr) { return hit; }

		const size_t f = acquire_frame();
		if (f == k_none) { return nullptr; }

		if (file_->read_page(id, *fps_[f]) && fps_[f]->id_is(id) && fps_[f]->verify())
		{
			st_.reads++;
			return install(f, id, false);
		}

		fps_[f]->init(id, t);
		return install(f, id, true);
	}

	bool unpin(page_id id)
	{
		const size_t f = frame_of(id);
		if (f == k_none) { return false; }
		if (meta_[f].pin_count == 0) { return false; }
		meta_[f].pin_count--;
		return true;
	}

	uint32_t pin_count(page_id id)const
	{
		const size_t f = frame_of(id);
		return (f == k_none) ? 0u : meta_[f].pin_count;
	}

	bool mark_dirty(page_id id)
	{
		const size_t f = frame_of(id);
		if (f == k_none) { return false; }
		meta_[f].dirty = true;
		return true;
	}

	//写回磁盘
	bool flush(page_id id)
	{
		const size_t f = frame_of(id);
		if (f == k_none) { return false; }
		if (!meta_[f].dirty) { return false; }
		fps_[f]->stamp_checksum();
		if (!file_->write_page(*fps_[f]))
		{
			st_.write_fail++;
			return false;
		}
		meta_[f].dirty = false;
		st_.writes++;
		return true;
	}
	bool flush_all()
	{
		bool ok = true;
		for (size_t i = 0; i < N; i++)
		{
			if (meta_[i].id == k_invalid_page || !meta_[i].dirty) { continue; }
			fps_[i]->stamp_checksum();
			if (!file_->write_page(*fps_[i]))
			{
				st_.write_fail++;
				ok = false;
				continue;
			}
			meta_[i].dirty = false;
			st_.writes++;
		}
		return ok;
	}

	bool sync() { return flush_all() && file_->sync(); }

	bool contains(page_id id)const { return map_.find(id) != map_.end(); }
	page* peek(page_id id)
	{
		const size_t f = frame_of(id);
		return (f == k_none) ? nullptr : fps_[f];
	}
	const page* peek(page_id id)const
	{
		const size_t f = frame_of(id);
		return (f == k_none) ? nullptr : fps_[f];
	}
	bool is_dirty(page_id id)const
	{
		const size_t f = frame_of(id);
		return (f == k_none) ? false : meta_[f].dirty;
	}

	//统计
	size_t capacity()const { return N; }
	size_t resident()const { return map_.size(); }
	bool empty()const { return map_.empty(); }
	size_t pinned()const
	{
		size_t res = 0;
		for (size_t i = 0; i < N; i++)
		{
			if (meta_[i].pin_count > 0) { res++; }
		}
		return res;
	}
	size_t dirty_count()const
	{
		size_t res = 0;
		for (size_t i = 0; i < N; i++)
		{
			if (meta_[i].id != k_invalid_page && meta_[i].dirty) { res++; }
		}
		return res;
	}
	const stats& stat()const { return st_; }
	void reset_stats() { st_ = stats{}; }

	//自检
	//检测map meta fps里面的数据是否一致
	bool verify_invariants()const
	{
		if (clock_hand_ >= N) { return false; }
		for (size_t i = 0; i < N; i++)
		{
			if (fps_[i] == nullptr) { return false; }//构造时使得每一个fps_都有一个frame
		}

		size_t live = 0;
		for (size_t i = 0; i < N; i++)
		{
			const frame_meta& m = meta_[i];
			if (m.id == k_invalid_page)//空白页
			{
				if (m.pin_count != 0 || m.dirty) { return false; }//空白页一切都应该默认
				continue;
			}
			live++;
			//缓存表里面有
			auto it = map_.find(m.id);
			if (it == map_.end() || it->second != i) { return false; }
			//同理内存表也应该
			if (!fps_[i]->id_is(m.id)) { return false; }
		}
		if (map_.size() != live) { return false; }
		for (const auto& kv : map_)
		{
			if (kv.second >= N) { return false; }
			if (meta_[kv.second].id != kv.first) { return false; }
		}
		return true;
	}

private:
	//命中一次 clock的ref变为true hits++
	page* lookup(page_id id)
	{
		auto it = map_.find(id);
		if (it == map_.end())
		{
			st_.misses++;
			return nullptr;
		}
		const size_t f = it->second;
		meta_[f].pin_count++;
		meta_[f].ref = true;
		st_.hits++;
		return fps_[f];
	}

	//填好的frame放入缓存表 pin住
	page* install(size_t f, page_id id, bool dirty)
	{
		meta_[f].id = id;
		meta_[f].pin_count = 1;
		meta_[f].dirty = dirty;
		meta_[f].ref = true;
		map_[id] = f;
		return fps_[f];
	}

	//找到的清零 下标交给上层处理
	//找到能用的frame 都满淘汰 
	//返回k_none代表全部被pin住了 或写回失败
	size_t acquire_frame()
	{
		//先找没用过的
		for (size_t i = 0; i < N; i++)
		{
			if (meta_[i].id == k_invalid_page) { return i; }
		}

		//剩下都是用过的 在其中找可以用的
		const size_t v = find_victim();
		if (v == k_none)//没有可以用的
		{
			st_.full_fail++;
			return  k_none;
		}

		//如果是脏页 先写回磁盘 避免丢失
		if (meta_[v].dirty)
		{
			fps_[v]->stamp_checksum();
			if (!file_->write_page(*fps_[v]))
			{
				st_.write_fail++;
				return k_none;
			}
			st_.writes++;
		}

		map_.erase(meta_[v].id);
		meta_[v] = frame_meta{};
		st_.evictions++;
		return v;
	}

	//只找用过的中可以使用的
	size_t find_victim()
	{
		for (size_t scanned = 0; scanned < N * 2; scanned++)
		{
			const size_t i = clock_hand_;
			clock_hand_ = (clock_hand_ + 1) % N;

			if (meta_[i].id == k_invalid_page) { continue; }
			if (meta_[i].pin_count > 0) { continue; }
			if (meta_[i].ref)
			{
				meta_[i].ref = false;
				continue;
			}
			return i;
		}
		return k_none;
	}

	size_t frame_of(page_id id)const
	{
		auto it = map_.find(id);
		return (it == map_.end()) ? k_none : it->second;
	}

	file* file_ = nullptr;//实际IO
	Objectpool <page, N>frames_;//管理N个page对象
	page* fps_[N] = {};//便于管理帧 指向帧的页面数据
	frame_meta meta_[N] = {};//帧状态
	std::unordered_map<page_id, size_t>map_;//快速判断页面是否在缓冲池
	size_t clock_hand_ = 0;//clock算法的指针
	stats st_ = {};//全局监控
};