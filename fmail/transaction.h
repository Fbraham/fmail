#pragma once
#include"wal.h"
#include"page.h"
#include"buffer_pool.h"

#include<cstddef>
#include<cstdint>
#include<cstring>
#include<string>
#include<memory>
#include<vector>
#include<unordered_map>
#include<unordered_set>

//延迟更新

inline constexpr size_t k_txn_max_pages = 256;//事务影子表的上限

template<class Pool>
class transaction
{
public:
	static_assert(k_txn_max_pages > 0, "影子表必须大于0");

	struct stats
	{
		uint64_t begins = 0;//开始次数
		uint64_t commits = 0;//提交次数
		uint64_t aborts = 0;//回滚次数
		uint64_t checkpoints = 0;//检查点次数
		uint64_t shadow_loads = 0;//从硬盘拷入影子表次数
		uint64_t shadow_news = 0;//影子表新建次数
		uint64_t shadow_hits = 0;//同一页在同一事务被提取次数
		uint64_t shadow_evict = 0;//影子表满后，丢弃没修改过的表次数
		uint64_t logged_pages = 0;//写入wal的page_update次数
		uint64_t clean_pages = 0;//写入后没有修改的页面
		uint64_t auto_dirty = 0;//修改后调用方没有mark_dirty但被内容对比发现的页
		uint64_t max_pages = 0;//单事务影子表的最高值
		uint64_t flush_fail = 0;//提交但文件没刷完
	};

	explicit transaction(wal& w, Pool& pool) :w_(&w), pool_(&pool) {}
	~transaction()
	{
		if (active_) { abort(); }
	}
	transaction(const transaction&) = delete;
	transaction& operator= (const transaction&) = delete;

	bool begin()
	{
		if (active_)
		{
			err_ = "begin 上一个事务未结束";
			return false;
		}
		if (!w_->valid())
		{
			err_ = "begin 日志未打开";
			return false;
		}
		if (!pages_.empty()) { clear_shadow(); }

		txn_id_ = w_->next_lsn();
		if (txn_id_ == k_txn_none)
		{
			err_ = "begin 事务号非法";
			return false;
		}

		const lsn_t l = w_->append_begin(txn_id_);
		if (l == k_lsn_none)
		{
			err_ = "begin 写日志失败" + w_->last_err();
			return false;
		}

		active_ = true;
		commit_lsn_ = k_lsn_none;
		st_.begins++;
		return true;
	}

	//重点
	//日志 commit sync;数据文件 
	bool commit()
	{
		if (!active_)
		{
			err_ = "commit 暂无活动任务";
			return false;
		}
		if (!w_->valid())
		{
			err_ = "commit 未打开日志";
			return false;
		}

		//update
		const size_t n = pages_.size();
		for (size_t i = 0; i < n; i++)
		{
			page* sp = pages_[i].get();
			sp->stamp_checksum();

			if (!slot_changed(*sp, meta_[i]))
			{
				st_.clean_pages++;
				continue;
			}
			//如果修改过 dirty应该是true
			if (!meta_[i].dirty) { st_.auto_dirty++; }

			if (w_->append_page_update(txn_id_, *sp) == k_lsn_none)
			{
				err_ = "commit 记录日志失败" + w_->last_err();
				clear_shadow();
				active_ = false;
				txn_id_ = k_txn_none;
				return false;
			}
			st_.logged_pages++;
			meta_[i].changed = true;
		}
		//commit
		const lsn_t cl = w_->append_commit(txn_id_);
		if (cl == k_lsn_none)
		{
			err_ = "commit 写日志失败" + w_->last_err();
			clear_shadow();
			active_ = false;
			txn_id_ = k_txn_none;
			return false;
		}
		//sync
		if (!w_->sync())
		{
			err_ = "commit 落盘日志失败" + w_->last_err();
			clear_shadow();
			active_ = false;
			txn_id_ = k_txn_none;
			return false;
		}
		commit_lsn_ = cl;
		//数据文件
		bool pool_ok = true;
		for (size_t i = 0; i < n; i++)
		{
			if (!meta_[i].changed) { continue; }
			page* sp = pages_[i].get();
			page* dp = pool_->fetch_or_create(meta_[i].id, sp->type());
			if (dp == nullptr)
			{
				pool_ok = false;
				continue;
			}
			std::memcpy(dp->raw(), sp->raw(), k_page_size);
			pool_->mark_dirty(meta_[i].id);
			pool_->unpin(meta_[i].id);
		}
		if (!pool_->flush_all()) { pool_ok = false; }
		if (!pool_ok)
		{
			err_ = "commit 已提交 文件未刷完";
			st_.flush_fail++;
		}
		clear_shadow();
		active_ = false;
		txn_id_ = k_txn_none;
		st_.commits++;
		return true;
	}

	bool abort()
	{
		if (!active_)
		{
			err_ = "abort 没有活动事务";
			return false;
		}

		if (w_->valid() && w_->append_abort(txn_id_) == k_lsn_none)
		{
			err_ = "abort 写日志失败" + w_->last_err();
			return false;
		}

		clear_shadow();
		active_ = false;
		txn_id_ = k_txn_none;
		st_.aborts++;
		return true;
	}

	bool checkpoint()
	{
		if (active_)
		{
			err_ = "checkpoint 还有事务运行";
			return false;
		}
		if (!w_->valid())
		{
			err_ = "checkpoint 未打开日志";
			return false;
		}
		if (!pool_->sync())
		{
			err_ = "checkpoint 日志落盘失败";
			return false;
		}

		if (!w_->reset())
		{
			err_ = "checkpoint 回收日志失败" + w_->last_err();
			return false;
		}

		if (w_->append_checkpoint() == k_lsn_none)
		{
			err_ = "checkpoint 写日志失败" + w_->last_err();
			return false;
		}
		if (!w_->sync())
		{
			err_ = "checkpoint 日志落盘失败" + w_->last_err();
			return false;
		}

		st_.checkpoints++;
		return true;
	}

	//小工具
	bool active()const { return active_; }
	txn_id_t id()const { return txn_id_; }
	size_t pages()const { return pages_.size(); }
	lsn_t commit_lsn()const { return commit_lsn_; }
	const std::string& last_err()const { return err_; }
	const stats& stat()const { return st_; }
	void reset_stat() { st_ = stats{}; }

	bool verify_invariants()const
	{
		//事务号和活动标志应该是同步的
		if (active_ != (txn_id_ != k_txn_none)) { return false; }
		if (!active_ && !pages_.empty()) { return false; }
		if (pages_.size() != meta_.size()) { return false; }
		if (index_.size() != pages_.size()) { return false; }
		if (pages_.size() > k_txn_max_pages) { return false; }
		for (size_t i = 0; i < pages_.size(); i++)
		{
			if (pages_[i] == nullptr) { return false; }
			if (!pages_[i]->id_is(meta_[i].id)) { return false; }
			auto it = index_.find(meta_[i].id);
			if (it == index_.end() || it->second != i) { return false; }
		}
		return true;
	}

	//兼容
	page* fetch(page_id id)
	{
		//事务没开始
		if (!active_) { return pool_->fetch(id); }
		return shadow_get(id, page_type::data);
	}
	page* fetch_new(page_id id, page_type t)
	{
		//事务没开始
		if (!active_) { return pool_->fetch_new(id, t); }
		return shadow_new(id, t);
	}
	page* fetch_or_create(page_id id, page_type t)
	{
		//事务没开始
		if (!active_) { return pool_->fetch_or_create(id, t); }
		return shadow_get(id, t);
	}

	bool unpin(page_id id)
	{
		if (!active_) { return pool_->unpin(id); }
		const size_t k = find_slot(id);
		if (k == k_none) { return false; }
		if (meta_[k].pins == 0) { return false; }
		meta_[k].pins--;
		return true;
	}
	bool mark_dirty(page_id id)
	{
		if (!active_) { return pool_->mark_dirty(id); }
		const size_t k = find_slot(id);
		if (k == k_none) { return false; }
		meta_[k].dirty = true;
		return true;

	}
	uint32_t pin_count(page_id id)const
	{
		if (!active_) { return pool_->pin_count(id); }
		const size_t k = find_slot(id);
		return (k == k_none) ? 0 : meta_[k].pins;

	}
	bool contains(page_id id)const
	{
		if (!active_) { return pool_->contains(id); }
		return index_.find(id) != index_.end();
	}
	page* peek(page_id id)
	{
		if (!active_) { return pool_->peek(id); }
		const size_t k = find_slot(id);
		return(k == k_none) ? nullptr : pages_[k].get();
	}
	bool flush(page_id id) { return pool_->flush(id); }
	bool flush_all() { return pool_->flush_all(); }
	bool sync() { return pool_->sync(); }
	size_t capacity()const { return pool_->capacity(); }
	size_t resident()const { return active_ ? pages_.size() : pool_->resident(); }
	size_t pinned()const
	{
		if (!active_) { return pool_->pinned(); }
		size_t res = 0;
		for (const slot_meta& m : meta_)
		{
			if (m.pins > 0) { res++; }
		}
		return res;
	}
	size_t dirty_count()const
	{
		if (!active_) { return pool_->dirty_count(); }
		size_t res = 0;
		for (size_t i = 0; i < pages_.size(); i++)
		{
			if (slot_changed(*pages_[i], meta_[i])) { res++; }
		}
		return res;
	}
	bool is_dirty(page_id id)const
	{
		if (!active_) { return pool_->is_dirty(id); }
		const size_t k = find_slot(id);
		return (k == k_none) ? false : slot_changed(*pages_[k], meta_[k]);
	}
	Pool& pool() { return *pool_; }
	const Pool& pool()const { return *pool_; }
private:
	static constexpr size_t k_none = static_cast<size_t>(-1);

	//影子表里面的slot
	struct slot_meta
	{
		page_id id = k_invalid_page;//slot在那一页
		uint32_t pins = 0;//引用次数
		uint32_t orig_sum = 0;//最初的页体校验和
		page_header orig_hdr{};//页头 可以来检测是否被修改
		bool dirty = false;//标记调用发是否显示调用标记脏页
		bool changed = false;//是否发生改变
	};

	static bool slot_changed(const page& p, const slot_meta& m)
	{
		if (m.dirty) { return true; }
		const page_header& h = *p.header();
		if (h.checksum != m.orig_sum) { return true; }
		const page_header& o = m.orig_hdr;
		if (h.magic != o.magic || h.id != o.id || h.type != o.type) { return true; }
		if (h.slot_count != o.slot_count) { return true; }
		if (h.free_start != o.free_start || h.free_end != o.free_end) { return true; }
		if (h.next != o.next || h.prev != o.prev) { return true; }
		return false;
	}

	size_t find_slot(page_id id)const
	{
		auto it = index_.find(id);
		return (it == index_.end()) ? k_none : it->second;
	}

	//把页挂入影子表 且pin=1
	void push_slot(page_id id, std::unique_ptr<page>pg)
	{
		slot_meta m;
		m.id = id;
		m.dirty = false;
		m.orig_hdr = *pg->header();
		m.orig_sum = pg->header()->checksum;
		m.pins = 1;
		m.changed = false;

		meta_.push_back(m);
		pages_.push_back(std::move(pg));
		index_[id] = pages_.size() - 1;
		if (pages_.size() > st_.max_pages) { st_.max_pages = pages_.size(); }
	}

	//影子表满后 找到一个没有被pin 也没有被修改的页
	bool make_room()
	{
		for (size_t i = 0; i < pages_.size(); i++)
		{
			if (meta_[i].pins > 0) { continue; }
			if (slot_changed(*pages_[i], meta_[i])) { continue; }
			swap_remove_slot(i);
			st_.shadow_evict++;
			return true;
		}
		return false;
	}

	//删除
	void swap_remove_slot(size_t i)
	{
		const size_t last = pages_.size() - 1;
		const page_id gone = meta_[i].id;
		if (i != last)
		{
			pages_[i] = std::move(pages_[last]);
			meta_[i] = meta_[last];
			index_[meta_[i].id] = i;
		}
		pages_.pop_back();
		meta_.pop_back();
		index_.erase(gone);
	}

	//取一页进影子表 先看影子表 再看硬盘 最后新建 
	page* shadow_get(page_id id, page_type t)
	{
		if (id == k_invalid_page) { return nullptr; }

		const size_t hit = find_slot(id);
		if (hit != k_none)
		{
			meta_[hit].pins++;
			st_.shadow_hits++;
			return pages_[hit].get();
		}

		if (pages_.size() >= k_txn_max_pages && !make_room())
		{
			err_ = "shadow_get 影子表已满，且无法腾出空间";
			return nullptr;
		}

		std::unique_ptr<page>pg(new page());
		const uint64_t ff0 = pool_->stat().full_fail;//避免是没有空闲空间 先取出作为副本
		page* src = pool_->fetch(id);
		if (src == nullptr && pool_->stat().full_fail != ff0)
		{
			err_ = "shadow_get 缓冲池没有空闲帧";
			return nullptr;
		}
		if (src != nullptr)
		{
			std::memcpy(pg->raw(), src->raw(), k_page_size);
			pool_->unpin(id);
			st_.shadow_loads++;
		}
		else
		{
			//文件里面也没有
			pg->init(id, t);
			st_.shadow_news++;
		}
		push_slot(id, std::move(pg));
		return pages_.back().get();
	}

	//影子表新建
	page* shadow_new(page_id id, page_type t)
	{
		if (id == k_invalid_page) { return nullptr; }
		if (find_slot(id) != k_none)
		{
			err_ = "shadow_new 影子表里已经有这页了";
			return nullptr;
		}
		if (pool_->contains(id))
		{
			err_ = "shadow_new 影子表里已经有这页了";
			return nullptr;
		}
		if (pages_.size() >= k_txn_max_pages && !make_room())
		{
			err_ = "shadow_new 影子表已满，且无法腾出空间";
			return nullptr;
		}

		std::unique_ptr<page>pg(new page());
		pg->init(id, t);
		st_.shadow_news++;
		push_slot(id, std::move(pg));
		return pages_.back().get();
	}

	//影子表归零
	void clear_shadow()
	{
		pages_.clear();
		meta_.clear();
		index_.clear();
	}

	wal* w_ = nullptr;//指向WAL
	Pool* pool_ = nullptr;//指向buffer_pool

	std::vector<std::unique_ptr<page>>pages_;//影子表
	std::vector<slot_meta>meta_;//影子表数据
	std::unordered_map<page_id, size_t>index_;//页号->下标

	txn_id_t txn_id_ = k_txn_none;//事务号
	lsn_t commit_lsn_ = k_lsn_none;//WAL号
	bool active_ = false;//标记活跃状态

	std::string err_;
	stats st_{};//当前事务的统计信息
};

struct transaction_recover_result
{
	uint64_t committed_txns = 0;//已经提交的txn数量
	uint64_t redone_pages = 0;//重做页数
	uint64_t skipped_pages = 0;//跳过页数
};

//崩溃恢复
//扫两边WAL
//找出提交事务 按照LSN重做这些事务页的更新 没提交跳过 落盘随便截断
template<class Pool>
bool transaction_recover(wal& w, Pool& pool, transaction_recover_result* out = nullptr)
{
	transaction_recover_result res;

	std::unordered_set<txn_id_t>committed;
	//第一遍扫描
	if (!w.replay([&](const wal::record& r)->bool
		{
			if (r.type == wal_type::commit) { committed.insert(r.txn_id); }
			return true;
		}))
	{
		return false;
	}
	res.committed_txns = committed.size();

	//第二遍扫描
	bool ok = true;
	if (!w.replay([&](const wal::record& r)->bool
		{
			//只看update
			if (r.type != wal_type::page_update) { return true; }

			//特殊情况当场提交
			if (r.txn_id != k_txn_none && committed.find(r.txn_id) == committed.end())
			{
				res.skipped_pages++;
				return true;
			}
			//取页
			page* p = pool.fetch_or_create(r.pid, page_type::data);
			if (p == nullptr)
			{
				ok = false;
				return false;
			}
			//重做
			if (!wal_redo_page(*p, r))
			{
				pool.unpin(r.pid);
				ok = false;
				return false;
			}

			pool.mark_dirty(r.pid);
			pool.unpin(r.pid);
			res.redone_pages++;
			return true;
		}))
	{
		return false;
	}
	if (!ok) { return false; }

	if (!pool.sync()) { return false; }

	if (out != nullptr) { *out = res; }
	return w.truncate_tail();
}