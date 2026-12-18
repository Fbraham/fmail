#pragma once
#include"btree.h"
#include"buffer_pool.h"
#include"file_io.h"
#include"page.h"
#include"transaction.h"
#include"wal.h"

#include<cstddef>
#include<cstdint>
#include<string>
#include<vector>
#include<memory>
#include<mutex>
#include<utility>

class database
{
public:
	//放在堆上
	using pool_t = buffer_pool<16384>;
	using tx_t = transaction<pool_t>;
	using tree_t = btree<tx_t>;

	using row = std::pair<std::string, std::string>;

	struct batch_result
	{
		size_t inserted = 0;//插入次数
		size_t duplicates = 0;//因为键已经存在而被跳过的次数
		size_t batches = 0;//提交了几次事务
	};

	static constexpr size_t k_default_chunk = 100;
	static constexpr size_t k_max_chunk = 500;

	static constexpr size_t k_default_auto_checkpoint = 64u * 1024u * 1024u;

	database() = default;
	~database() { close(); }
	database(const database&) = delete;
	database& operator=(const database&) = delete;

	//开关
	bool open(const std::string& data_path, const std::string& wal_path, bool fresh)
	{
		std::lock_guard<std::mutex>lk(mu_);
		return open_locked(data_path, wal_path, fresh);
	}
	bool open(const std::string& data_path, const std::string& wal_path)
	{
		std::lock_guard<std::mutex>lk(mu_);
		return open_locked(data_path, wal_path, !file_exists(data_path.c_str()));
	}

	bool close()
	{
		std::lock_guard<std::mutex>lk(mu_);
		return close_locked();
	}

	bool is_open()const
	{
		std::lock_guard<std::mutex>lk(mu_);
		return tree_ != nullptr;
	}

	bool put(slice key, slice val)
	{
		if (key.getlen() == 0)
		{
			err_ = "put 键空";
			return false;
		}
		std::lock_guard<std::mutex>lk(mu_);
		if (tree_ == nullptr)
		{
			err_ = "put 数据库未打开";
			return false;
		}
		if (!tx_->begin())
		{
			err_ = "put" + tx_->last_err();
			return false;
		}

		if (!tree_->insert(key, val))
		{
			tx_->abort();
			err_ = "put 插入失败";
			return false;
		}
		if (!tx_->commit())
		{
			err_ = "put" + tx_->last_err();
			return false;
		}
		maybe_checkpoint_locked();
		return true;
	}
	bool put(const std::string& k, const std::string& v) { return put(sl_(k), sl_(v)); }

	bool upsert(slice key, slice val)
	{
		if (key.getlen() == 0)
		{
			err_ = "upsert 键空";
			return false;
		}
		std::lock_guard<std::mutex>lk(mu_);
		if (tree_ == nullptr)
		{
			err_ = "upsert 数据库未打开";
			return false;
		}
		if (!tx_->begin())
		{
			err_ = "upsert" + tx_->last_err();
			return false;
		}
		if (tree_->contains(key) && !tree_->erase(key))
		{
			tx_->abort();
			err_ = "upsert 删除失败";
			return false;
		}

		if (!tree_->insert(key, val))
		{
			tx_->abort();
			err_ = "upsert 写新值失败";
			return false;
		}
		if (!tx_->commit())
		{
			err_ = "upsert" + tx_->last_err();
			return false;
		}
		maybe_checkpoint_locked();
		return true;
	}
	bool upsert(const std::string& k, const std::string& v) { return upsert(sl_(k), sl_(v)); }

	bool del(slice key)
	{
		std::lock_guard<std::mutex>lk(mu_);
		if (tree_ == nullptr)
		{
			err_ = "del 数据库未打开";
			return false;
		}
		if (!tx_->begin())
		{
			err_ = "del" + tx_->last_err();
			return false;
		}

		if (!tree_->erase(key))
		{
			tx_->abort();
			err_ = "del 键不存在";
			return false;
		}
		if (!tx_->commit())
		{
			err_ = "del" + tx_->last_err();
			return false;
		}
		maybe_checkpoint_locked();
		return true;
	}
	bool del(const std::string& k) { return del(sl_(k)); }

	bool get(slice key, std::string& out)const
	{
		std::lock_guard<std::mutex> lk(mu_);
		out.clear();
		if (tree_ == nullptr) { return false; }
		return tree_->find(key, out);
	}
	bool get(const std::string& k, std::string& out)const { return get(sl_(k), out); }

	bool exist(slice key)const
	{
		std::lock_guard<std::mutex> lk(mu_);
		if (tree_ == nullptr) { return false; }
		return tree_->contains(key);
	}
	bool exist(const std::string& k)const { return exist(sl_(k)); }

	//批量写入 写入且为chunk 一个chunk一个事务 减少刷盘 提高速度

	bool put_many(const std::vector<row>& rows, size_t chunk = k_default_chunk, batch_result* out = nullptr)
	{
		batch_result r;
		if (chunk == 0) { chunk = k_default_chunk; }
		if (chunk > k_max_chunk) { chunk = k_max_chunk; }

		std::lock_guard<std::mutex>lk(mu_);
		if (tree_ == nullptr)
		{
			err_ = "put_many 数据库无法打开";
			if (out) { *out = r; }
			return false;
		}
		for (size_t i = 0; i < rows.size(); )
		{
			size_t end = i + chunk;
			if (end > rows.size()) { end = rows.size(); }
			const size_t lim = safe_chunk_for(rows, i, end - i);
			if (lim < end - i) { end = i + lim; }

			if (!tx_->begin())
			{
				err_ = "put_many " + tx_->last_err();
				if (out) { *out = r; }
				return false;
			}

			for (size_t j = i; j < end; j++)
			{
				const std::string& k = rows[j].first;
				if (!tree_->insert(sl_(k), sl_(rows[j].second)))//插入失败
				{
					//如果已经存在
					if (tree_->contains(sl_(k)))
					{
						r.duplicates++;
						continue;
					}
					//真失败
					tx_->abort();
					err_ = "put_many 插入失败";
					if (!tx_->last_err().empty()) { err_ += "：" + tx_->last_err(); }
					if (out) { *out = r; }
					return false;
				}
				r.inserted++;
			}
			if (!tx_->commit())
			{
				err_ = "put_many " + tx_->last_err();
				if (out) { *out = r; }
				return false;
			}
			r.batches++;
			i = end;
		}
		maybe_checkpoint_locked();
		if (out) { *out = r; }
		return true;
	}

	template<class Fn>
	bool scan(slice begin_key, slice end_key, Fn fn)
	{
		std::lock_guard<std::mutex>lk(mu_);
		if (tree_ == nullptr) { return false; }
		return tree_->scan(begin_key, end_key, fn);
	}
	template<class Fn>
	bool scan_all(Fn fn)
	{
		std::lock_guard<std::mutex>lk(mu_);
		if (tree_ == nullptr) { return false; }
		return tree_->scan_all(fn);
	}

	bool checkpoint()
	{
		std::lock_guard<std::mutex>lk(mu_);
		if (tree_ == nullptr)
		{
			err_ = "checkpoint 数据库未打开";
			return false;
		}
		if (!tx_->checkpoint())
		{
			err_ = "checkpoint" + tx_->last_err();
			return false;
		}
		return true;
	}

	bool flush()
	{
		std::lock_guard<std::mutex>lk(mu_);
		if (tree_ == nullptr) { return false; }
		return tree_->flush();
	}

	bool sync()
	{
		std::lock_guard<std::mutex>lk(mu_);
		if (pool_ == nullptr) { return false; }
		return pool_->sync();
	}

	//小工具
	uint64_t size()const
	{
		std::lock_guard<std::mutex>lk(mu_);
		return (tree_ == nullptr) ? 0ull : tree_->size();
	}
	uint32_t height()const
	{
		std::lock_guard<std::mutex>lk(mu_);
		return (tree_ == nullptr) ? 0u : tree_->height();
	}
	bool empty()const { return size() == 0ull; }
	const std::string& data_path()const { return data_path_; }
	const std::string& wal_path()const { return wal_path_; }
	bool is_fresh()const { return fresh_; }
	const transaction_recover_result& recover_result()const { return rr_; }
	tx_t::stats txn_stat()const
	{
		std::lock_guard<std::mutex>lk(mu_);
		return (tx_ == nullptr) ? tx_t::stats{} : tx_->stat();
	}
	// 清事务统计（基准/标定用：只想看"这一段"的 max_pages，不想掺进前面的）
	void reset_txn_stat()
	{
		std::lock_guard<std::mutex>lk(mu_);
		if (tx_ != nullptr) { tx_->reset_stat(); }
	}
	pool_t::stats pool_stat()const
	{
		std::lock_guard<std::mutex>lk(mu_);
		return (pool_ == nullptr) ? pool_t::stats{} : pool_->stat();
	}

	void set_auto_checkpoint(size_t bytes)
	{
		std::lock_guard<std::mutex>lk(mu_);
		auto_checkpoint_bytes_ = bytes;
	}
	size_t auto_checkpoint()const
	{
		std::lock_guard<std::mutex>lk(mu_);
		return auto_checkpoint_bytes_;
	}
	uint64_t auto_checkpoint_count()const
	{
		std::lock_guard<std::mutex>lk(mu_);
		return auto_checkpoints_;
	}
	const std::string& last_err()const
	{
		std::lock_guard<std::mutex>lk(mu_);
		return err_;
	}
private:
	static slice sl_(const std::string& s) { return slice(s.data(), s.size()); }

	static size_t safe_chunk_for(const std::vector<row>& rows, size_t from, size_t want)
	{
		if (want == 0) { return 0; }

		// 影子表只用 3/4，剩下 1/4 留给 unpin 的空档和 B+ 树的额外分裂
		// （k_txn_max_pages > 0 在 transaction.h 里有 static_assert，这里不会算出 0）
		const size_t budget = k_txn_max_pages - k_txn_max_pages / 4;

		// 采样最多 64 条算平均字节：便宜，而且对"一批里大小混着"也够准
		const size_t probe = (want < 64) ? want : 64;
		size_t bytes = 0;
		size_t n = 0;
		for (size_t i = 0; i < probe; i++)
		{
			const size_t j = from + i;
			if (j >= rows.size()) { break; }
			bytes += rows[j].first.size() + rows[j].second.size();
			n++;
		}
		if (n == 0) { return want; }

		const double avg = static_cast<double>(bytes) / static_cast<double>(n);
		// 每条大概占几页：0.14 是固定开销（B+ 树节点拷贝/分裂），
		// 再按"记录字节 / 半页"折算 —— 半页是因为叶子节点平均只填一半
		const double per = 0.14 + (avg + 16.0) / (static_cast<double>(k_page_size) / 2.0);

		if (static_cast<double>(want) * per <= static_cast<double>(budget)) { return want; }

		size_t lim = static_cast<size_t>(static_cast<double>(budget) / per);
		if (lim < 1) { lim = 1; }
		return lim;
	}

	void maybe_checkpoint_locked()
	{
		if (auto_checkpoint_bytes_ == 0 || tree_ == nullptr) { return; }
		if (w_.header().write_off < auto_checkpoint_bytes_) { return; }
		if (tx_->checkpoint()) { auto_checkpoints_++; }
	}

	//和析构不完全不一样 要先满足依赖项 文件 池 日志 事务 树
	bool open_locked(const std::string& data_path, const std::string& wal_path, bool fresh)
	{
		//避免重复
		close_locked();
		err_.clear();
		rr_ = transaction_recover_result{};
		auto_checkpoints_ = 0;

		//检测路径
		if (data_path.empty() || wal_path.empty())
		{
			err_ = "open 路径为空";
			return false;
		}
		if (!fresh && !file_exists(wal_path.c_str()))//如果库不是新建的 日志文件一定存在
		{
			err_ = "open 日志文件缺失:" + wal_path;
			return false;
		}

		//更新数据
		data_path_ = data_path;
		wal_path_ = wal_path;
		fresh_ = fresh;

		//按照顺序
		//数据文件
		if (!df_.open(data_path, fresh ? file_mode::create_always : file_mode::read_write))
		{
			err_ = "open 数据文件打开失败：" + data_path;
			df_.close();
			return false;
		}
		//缓冲池
		pool_.reset(new pool_t(df_));
		//WAL
		if (!(fresh ? w_.create(wal_path) : w_.open(wal_path)))
		{
			err_ = "open 日志文件打开失败: " + wal_path;
			close_locked();
			return false;
		}
		//事务
		tx_.reset(new tx_t(w_, *pool_));
		//树
		tree_.reset(new tree_t(*tx_));

		//新建库
		if (fresh)
		{
			if (!tree_->create())
			{
				err_ = "open 建库失败";
				close_locked();
				return false;
			}
			return true;
		}
		//旧库
		//恢复
		if (!transaction_recover(w_, *pool_, &rr_))
		{
			err_ = "open 崩溃恢复失败";
			close_locked();
			return false;
		}
		if (!tree_->open())
		{
			err_ = "open 目录页非法";
			close_locked();
			return false;
		}
		return true;
	}

	//析构顺序
	//树 事务 池 日志 文件
	bool close_locked()
	{
		if (tx_ != nullptr && w_.valid())//事务和日志都支持
		{
			//关闭时，不应该有活跃的事务
			//如果有 abort回滚
			//再检查检查点
			if (tx_->active()) { tx_->abort(); }
			tx_->checkpoint();
		}
		tree_.reset();
		tx_.reset();
		pool_.reset();
		w_.close();
		df_.close();
		return true;
	}

	mutable std::mutex mu_;//全局锁

	file df_;//数据文件
	std::unique_ptr<pool_t>pool_;//缓冲池
	wal w_;//WAL
	std::unique_ptr<tx_t>tx_;//事务管理器
	std::unique_ptr<tree_t>tree_;//树

	std::string data_path_;//数据文件路径
	std::string wal_path_;//WAL文件日志
	bool fresh_ = false;//标记当前数据库是新建的还是打开的
	transaction_recover_result rr_{};//事务恢复结果
	std::string err_{};//错误

	size_t auto_checkpoint_bytes_ = k_default_auto_checkpoint;//自动检查点阈值（0=关）
	uint64_t auto_checkpoints_ = 0;//累计自动检查点次数
};