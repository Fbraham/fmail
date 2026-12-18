#pragma once
#include"Slice.h"
#include"page.h"
#include"buffer_pool.h"

#include<cstddef>
#include<cstdint>
#include<cstring>
#include<string>
#include<vector>

//B+树
//和record类似 4096
//   节点头  槽*N            空闲区           记录数据
//0         16     free_start         free_end           4064

inline constexpr uint32_t k_btree_magic = 0x42545245u;//BTRE

//节点头 16B
struct btree_node_header
{
	uint8_t is_leaf;//0存目录 1存数据
	uint8_t reserved;//补齐用
	uint16_t count;//key的条数
	uint16_t free_start;//空闲区起点
	uint16_t free_end;//数据开头
	uint32_t next;//is_leaf==1:下一页的页号 is_leaf==0:k_invalid_page
	uint32_t first_child;//is_leaf==0:第0个孩子 is_leaf==1:k_invalid_page
};
static_assert(sizeof(btree_node_header) == 16, "头节点的大小必须是16B");

struct btree_slot
{
	uint16_t key_off;//key起点
	uint16_t key_len;//key长度
	uint16_t pay_off;//携带数据起点
	uint16_t pay_len;//携带数据长度
};
static_assert(sizeof(btree_slot) == 8, "槽的大小必须是8B");

inline std::string bt_copy(slice s)
{
	return s.getlen() == 0 ? std::string() : std::string(s.getdate(), s.getlen());
}

inline constexpr size_t k_btree_header_size = sizeof(btree_node_header);
inline constexpr size_t k_btree_slot_size = sizeof(btree_slot);
inline constexpr size_t k_btree_free_capacity = page::body_size() - k_btree_header_size;

//确认一个比较好的位置 避免内存溢出
inline bool bt_choose_split(const std::vector<size_t>& sizes, bool move_up, size_t& m)
{
	const size_t k = sizes.size();
	if (k < 2) { return false; }
	std::vector<size_t>pre(k + 1, 0);
	for (size_t i = 0; i < k; i++)
	{
		pre[i + 1] = pre[i] + sizes[i];
	}

	bool has = false;
	size_t best = 0;
	size_t best_gap = 0;
	const size_t lo = move_up ? 0 : 1;
	const size_t hi = move_up ? k - 2 : k - 1;
	for (size_t i = lo; i <= hi; i++)
	{
		const size_t left = pre[i];
		const size_t right = pre[k] - pre[move_up ? i + 1 : i];
		if (left > k_btree_free_capacity || right > k_btree_free_capacity) { continue; }
		const size_t gap = (left > right) ? left - right : right - left;
		if (!has || gap < best_gap) { has = true; best_gap = gap; best = i; }
	}
	if (!has) { return false; }
	m = best;
	return true;
}

//树里面的一个节点
//btree_node是btree的基本单位 其中的btree_slot作为真实索引 指向实际的record的里面的slot 
class btree_node
{
public:
	explicit btree_node(page& p) :p_(&p) {}

	page& raw_page() { return *p_; }
	const page& raw_page() const { return *p_; }

	//前者初始化叶子节点 后者是非叶节点
	static void format_leaf(page& p, page_id id)
	{
		p.init(id, page_type::index);
		btree_node_header* h = hdr(p);
		h->is_leaf = 1;
		h->free_start = static_cast<uint16_t>(k_btree_header_size);
		h->free_end = static_cast<uint16_t>(page::body_size());
		h->next = k_invalid_page;
		h->first_child = k_invalid_page;
		p.stamp_checksum();
	}
	static void format_internal(page& p, page_id id)
	{
		p.init(id, page_type::index);
		btree_node_header* h = hdr(p);
		h->is_leaf = 0;
		h->free_start = static_cast<uint16_t>(k_btree_header_size);
		h->free_end = static_cast<uint16_t>(page::body_size());
		h->next = k_invalid_page;
		h->first_child = k_invalid_page;
		p.stamp_checksum();
	}

	//小工具
	bool is_leaf()const { return hdr(*p_)->is_leaf != 0; }
	uint16_t count()const { return hdr(*p_)->count; }
	uint16_t low_water()const { return hdr(*p_)->free_start; }
	uint16_t high_water()const { return hdr(*p_)->free_end; }
	size_t free_bytes()const { return hdr(*p_)->free_end > hdr(*p_)->free_start ? hdr(*p_)->free_end - hdr(*p_)->free_start : 0; }
	static size_t max_entry_bytes() { return page::body_size() - k_btree_header_size - k_btree_slot_size; }
	static size_t max_key_bytes() { return max_entry_bytes() - sizeof(page_id); }
	page_id next_leaf()const { return hdr(*p_)->next; }
	void set_next_leaf(page_id id) { hdr(*p_)->next = id; }
	page_id first_child()const { return hdr(*p_)->first_child; }
	void set_first_child(page_id id) { hdr(*p_)->first_child = id; }
	//i对应的key
	slice key_at(uint16_t i)const
	{
		const btree_slot* s = &slots(*p_)[i];
		return slice(reinterpret_cast<const char*>(p_->body()) + s->key_off, s->key_len);
	}
	//只有叶子节点可以调用
	slice leaf_value_at(uint16_t i)const
	{
		const btree_slot* s = &slots(*p_)[i];
		return slice(reinterpret_cast<const char*>(p_->body()) + s->pay_off, s->pay_len);
	}
	//孩子i的页号
	page_id child_at(uint16_t i)const
	{
		if (i == 0) { return hdr(*p_)->first_child; }
		const btree_slot* s = &slots(*p_)[i - 1];
		page_id v = 0;
		std::memcpy(&v, p_->body() + s->pay_off, sizeof(page_id));
		return v;
	}
	bool can_fit(size_t key_len, size_t pay_len) { return free_bytes() >= k_btree_slot_size + key_len + pay_len; }

	//查 叶子节点内进行的查
	//对于叶子节点
	bool leaf_lower_bound(slice key, uint16_t& idx)const
	{
		uint16_t l = 0;
		uint16_t r = count();
		while (l < r)
		{
			const uint16_t m = l + (r - l) / 2;//避免溢出
			if (key_at(m).compare(key) < 0) { l = m + 1; }
			else { r = m; }
		}
		idx = l;
		return (l < count() && key_at(l).compare(key) == 0);
	}
	//对于非叶节点
	uint16_t child_index(slice key)const
	{
		uint16_t l = 0;
		uint16_t r = count();
		while (l < r)
		{
			const uint16_t m = l + (r - l) / 2;//避免溢出
			if (key_at(m).compare(key) <= 0) { l = m + 1; }
			else { r = m; }
		}
		return l;
	}

	//增加 (key,pay)增加到id的位置
	bool insert_raw(uint16_t idx, slice key, const void* pay, size_t pay_len)
	{
		if (key.getlen() > 0 && key.getdate() == nullptr) { return false; }
		if (pay_len > 0 && pay == nullptr) { return false; }
		if (!can_fit(key.getlen(), pay_len)) { return false; }

		btree_node_header* h = hdr(*p_);
		btree_slot* s = slots(*p_);

		if (idx > h->count) { return false; }

		const uint16_t data_off = static_cast<uint16_t>(h->free_end - key.getlen() - pay_len);
		if (key.getlen() > 0) { std::memcpy(p_->body() + data_off, key.getdate(), key.getlen()); }
		if (pay_len > 0) { std::memcpy(p_->body() + data_off + key.getlen(), pay, pay_len); }

		//腾空间 s+idx移到下一个位置 后面也全部都要移
		std::memmove(s + idx + 1, s + idx, static_cast<size_t>((count() - idx) * k_btree_slot_size));
		s[idx].key_off = data_off;
		s[idx].key_len = static_cast<uint16_t>(key.getlen());
		s[idx].pay_off = static_cast<uint16_t>(data_off + key.getlen());
		s[idx].pay_len = static_cast<uint16_t>(pay_len);

		h->free_start += k_btree_slot_size;
		h->free_end = data_off;
		h->count++;
		p_->stamp_checksum();
		return true;
	}

	//删除 slot可以直接删除 但是数据等下次重建的时候回收
	bool erase(uint16_t idx)
	{
		btree_node_header* h = hdr(*p_);
		const uint16_t n = h->count;
		if (idx >= n) { return false; }
		btree_slot* s = slots(*p_);
		std::memmove(s + idx, s + idx + 1, static_cast<size_t>((count() - idx - 1) * k_btree_slot_size));
		h->count--;
		h->free_start -= k_btree_slot_size;
		p_->stamp_checksum();
		return true;
	}

	//重建
	//读取所有数据
	//读叶
	void collect_leaf(std::vector<std::string>& keys, std::vector<std::string>& vals)const
	{
		keys.clear();
		vals.clear();

		for (uint16_t i = 0; i < count(); i++)
		{
			const slice k = key_at(i);
			const slice v = leaf_value_at(i);
			keys.emplace_back(bt_copy(k));//bt_copy返回了一个string 直接用
			vals.emplace_back(bt_copy(v));
		}
	}
	//读非叶
	void collect_internal(std::vector<std::string>& keys, std::vector<page_id>& children)const
	{
		keys.clear();
		children.clear();

		children.push_back(first_child());
		for (uint16_t i = 0; i < count(); i++)
		{
			const slice k = key_at(i);
			keys.emplace_back(bt_copy(k));//bt_copy返回了一个string 直接用
			children.push_back(child_at(i + 1));
		}
	}
	//重建
	//建索引 即非页
	bool rebuild_leaf(page_id id, std::vector<std::string>& keys, std::vector<std::string>& vals, size_t form, size_t to, page_id next)
	{
		format_leaf(*p_, id);
		for (size_t i = form; i < to; i++)
		{
			if (!insert_raw(static_cast<uint16_t>(i - form), slice(keys[i].data(), keys[i].size()), vals[i].data(), vals[i].size()))
			{
				p_->stamp_checksum();
				return false;
			}
		}
		set_next_leaf(next);
		p_->stamp_checksum();
		return true;
	}
	bool rebuild_internal(page_id id, std::vector<std::string>& keys, std::vector<page_id>& children, size_t form, size_t to)
	{
		format_internal(*p_, id);
		set_first_child(children[form]);
		for (size_t i = form; i < to; i++)
		{
			page_id c = children[i + 1];
			if (!insert_raw(static_cast<uint16_t>(i - form), slice(keys[i].data(), keys[i].size()), &c, sizeof(page_id)))
			{
				p_->stamp_checksum();
				return false;
			}
		}
		p_->stamp_checksum();
		return true;
	}

	bool verify_layout()const
	{
		const page& p = *p_;

		if (p.header()->magic != k_page_magic) { return false; }
		if (!p.checksum_ok()) { return false; }
		if (p.type() != page_type::index) { return false; }

		const btree_node_header* h = hdr(p);
		const uint16_t n = h->count;
		if (h->is_leaf > 1) { return false; }
		if (h->free_start > h->free_end) { return false; }
		if (h->free_end < k_btree_header_size) { return false; }
		if (h->free_start != static_cast<uint16_t>(k_btree_header_size + k_btree_slot_size * n)) { return false; }
		if (h->free_end > page::body_size()) { return false; }
		if (!h->is_leaf && n > 0 && h->first_child == k_invalid_page) { return false; }

		const btree_slot* s = slots(p);
		for (uint16_t i = 0; i < n; i++)
		{
			if (!page::in_body(s[i].key_off, s[i].key_len)) { return false; }
			if (!page::in_body(s[i].pay_off, s[i].pay_len)) { return false; }
			if (s[i].pay_off < h->free_end) { return false; }
			if (s[i].key_off < h->free_end) { return false; }
			//key需要不断增加的
			if (i > 0 && key_at(i - 1).compare(key_at(i)) >= 0) { return false; }
		}
		return true;
	}
private:
	static btree_node_header* hdr(page& p) { return reinterpret_cast<btree_node_header*>(p.body()); }
	static const btree_node_header* hdr(const page& p) { return reinterpret_cast<const btree_node_header*>(p.body()); }

	static btree_slot* slots(page& p) { return reinterpret_cast<btree_slot*>(p.body() + k_btree_header_size); }
	static const btree_slot* slots(const page& p) { return reinterpret_cast<const btree_slot*>(p.body() + k_btree_header_size); }

	page* p_;
};

//目录页 放在0页
struct btree_meta
{
	uint32_t magic;//必须是BTRE
	uint32_t version;//格式版本号
	uint32_t root;//根节点页号
	uint32_t height;//几层
	uint64_t key_count;//多少key
	uint32_t next_paged;//下一个新页
	uint32_t reserved;//保留 以后能用
};
static_assert(sizeof(btree_meta) == 32, "目录大小必须为32B");

//树本身不拿页 通过buffer_pool来实际读写
//对一部分进行取舍
//删页不回收 避免反复开销
//一个节点最少只是一个entry 
template<class Pool>
class btree
{
public:
	explicit btree(Pool& pool) :pool_(&pool) {}

	//打开一个存在的树
	bool open()
	{
		page* p = pool_->fetch(0);
		if (p == nullptr) { return false; }
		btree_meta m{};
		std::memcpy(&m, p->body(), sizeof(m));
		pool_->unpin(0);
		if (m.magic != k_btree_magic) { return false; }
		if (m.root == k_invalid_page || m.height == 0) { return false; }
		meta_ = m;
		return true;
	}

	bool create()
	{
		btree_meta m{};
		m.magic = k_btree_magic;
		m.version = 1;
		m.root = 1;
		m.height = 1;
		m.key_count = 0;
		m.next_paged = 2;

		//根节点
		{
			page* rp = pool_->fetch_or_create(1, page_type::index);
			if (rp == nullptr) { return false; }
			btree_node::format_leaf(*rp, 1);
			pool_->mark_dirty(1);
			pool_->unpin(1);
		}
		meta_ = m;
		return flush();
	}

	bool flush() { return save_meta() && pool_->flush_all(); }

	uint64_t size()const { return meta_.key_count; }
	uint32_t height()const { return meta_.height; }
	page_id root()const { return meta_.root; }
	bool empty()const { return meta_.key_count == 0; }

	//插入 key存在false 太大false
	bool insert(slice key, slice val)
	{
		if (key.getlen() > 0 && key.getdate() == nullptr) { return false; }
		if (val.getlen() > 0 && val.getdate() == nullptr) { return false; }
		if (key.getlen() + val.getlen() > btree_node::max_entry_bytes()) { return false; }
		if (key.getlen() > btree_node::max_key_bytes()) { return false; }

		const std::string k = bt_copy(key);
		bool split = false;
		std::string up_key;
		page_id up_right = k_invalid_page;
		if (!insert_into(meta_.root, k, val, split, up_key, up_right)) { return false; }

		if (split)//分裂了
		{
			//先分配页号
			const page_id nr = alloc_page();
			page* p = pool_->fetch_new(nr, page_type::index);
			if (p == nullptr) { return false; }

			//临时容器
			std::vector<std::string>keys;
			std::vector<page_id>children;
			keys.push_back(up_key);
			children.push_back(meta_.root);//现在的左孩子
			children.push_back(up_right);//右孩子
			if (!btree_node(*p).rebuild_internal(nr, keys, children, 0, 1)) { pool_->unpin(nr); return false; }
			pool_->mark_dirty(nr);
			pool_->unpin(nr);
			meta_.root = nr;
			meta_.height++;
		}
		meta_.key_count++;
		return save_meta();//持久化
	}

	//out返回val
	bool find(slice key, std::string& out)const
	{
		const page_id pid = find_leaf(meta_.root, key);
		if (pid == k_invalid_page) { return false; }
		page* p = pool_->fetch(pid);
		if (p == nullptr) { return false; }
		btree_node n(*p);
		uint16_t idx = 0;
		const bool found = n.leaf_lower_bound(key, idx);
		if (found)
		{
			const slice v = n.leaf_value_at(idx);
			if (v.getlen() == 0) { out.clear(); }
			else { out = bt_copy(v); }
		}
		pool_->unpin(pid);
		return found;
	}
	//只确定有没有
	bool contains(slice key)const
	{
		const page_id pid = find_leaf(meta_.root, key);
		if (pid == k_invalid_page) { return false; }
		page* p = pool_->fetch(pid);
		if (p == nullptr) { return false; }
		btree_node n(*p);
		uint16_t idx = 0;
		const bool found = n.leaf_lower_bound(key, idx);
		pool_->unpin(pid);
		return found;
	}

	//范围扫描
	template<class Fn>
	bool scan(slice begin_key, slice end_key, Fn fn)
	{
		page_id pid = find_leaf(meta_.root, begin_key);
		while (pid != k_invalid_page)
		{
			//一页一页扫
			page* p = pool_->fetch(pid);
			if (p == nullptr) { return false; }
			btree_node n(*p);
			const page_id next = n.next_leaf();
			bool stop = false;
			for (uint16_t i = 0; i < n.count(); i++)
			{
				const slice v = n.key_at(i);
				if (v.compare(begin_key) < 0) { continue; }
				if (v.compare(end_key) >= 0)
				{
					stop = true;
					break;
				}
				if (!fn(v, n.leaf_value_at(i)))
				{
					stop = true;
					break;
				}
			}
			pool_->unpin(pid);
			if (stop) { return true; }
			pid = next;
		}
		return true;
	}
	//全局扫描
	template<class Fn>
	bool scan_all(Fn fn)
	{
		page_id pid = leftmost_leaf();
		while (pid != k_invalid_page)
		{
			page* p = pool_->fetch(pid);
			if (p == nullptr) { return false; }
			btree_node n(*p);
			const page_id next = n.next_leaf();
			bool stop = false;
			for (uint16_t i = 0; i < n.count(); i++)
			{
				const slice v = n.key_at(i);
				if (!fn(v, n.leaf_value_at(i)))
				{
					stop = true;
					break;
				}
			}
			pool_->unpin(pid);
			if (stop) { return true; }
			pid = next;
		}
		return true;
	}

	bool erase(slice key)
	{
		if (key.getlen() > 0 && key.getdate() == nullptr) { return false; }
		const std::string k = bt_copy(key);
		bool removed = false;
		if (!erase_from(meta_.root, k, removed))
		{
			if (removed) { meta_.key_count--; }
			return false;
		}
		if (!removed) { return false; }
		meta_.key_count--;

		//对于根 删除后 如果根只有一个孩子 变成根
		page* rp = pool_->fetch(meta_.root);
		if (rp != nullptr)
		{
			btree_node rn(*rp);
			const bool collapse = (!rn.is_leaf() && rn.count() == 0);
			const page_id only = collapse ? rn.first_child() : k_invalid_page;
			pool_->unpin(meta_.root);
			if (collapse && only != k_invalid_page)
			{
				meta_.root = only;
				meta_.height--;
			}
		}
		return save_meta();
	}

	bool verify()
	{
		if (meta_.magic != k_btree_magic) { return false; }
		if (meta_.height == 0 || meta_.root == k_invalid_page) { return false; }
		int leaf_depth = -1;
		uint64_t leaf_keys = 0;
		if (!verify_node(meta_.root, 0, leaf_depth, leaf_keys, nullptr, nullptr)) { return false; }
		if (leaf_keys != meta_.key_count) { return false; }
		if (static_cast<uint32_t>(leaf_depth) + 1 != meta_.height) { return false; }
		return true;
	}

private:
	page_id alloc_page() { return meta_.next_paged++; }

	bool save_meta()
	{
		page* p = pool_->fetch_or_create(0, page_type::meta);
		if (p == nullptr) { return false; }
		std::memcpy(p->body(), &meta_, sizeof(meta_));
		p->stamp_checksum();
		pool_->mark_dirty(0);
		pool_->unpin(0);//和第一行的函数成对使用
		return true;
	}

	page_id leftmost_leaf()const
	{
		page_id pid = meta_.root;
		while (pid != k_invalid_page)//对于btree而言 叶子节点下还有一层
		{
			page* p = pool_->fetch(pid);//对应页
			if (p == nullptr) { return k_invalid_page; }
			btree_node n(*p);//基本单位
			if (n.is_leaf())
			{
				pool_->unpin(pid);
				return pid;
			}
			const page_id c = n.first_child();
			pool_->unpin(pid);
			pid = c;
		}
		return k_invalid_page;
	}

	page_id find_leaf(page_id start, slice key)const
	{
		page_id pid = start;
		while (pid != k_invalid_page)//对于btree而言 叶子节点下还有一层
		{
			page* p = pool_->fetch(pid);//对应页
			if (p == nullptr) { return k_invalid_page; }
			btree_node n(*p);//基本单位
			if (n.is_leaf())
			{
				pool_->unpin(pid);
				return pid;
			}
			const uint16_t ci = n.child_index(key);
			const page_id c = n.child_at(ci);
			pool_->unpin(pid);
			pid = c;
		}
		return k_invalid_page;
	}

	//自底向上插入
	//split==true up_key up_right向上
	bool insert_into(page_id pid, const std::string& key, slice val, bool& split, std::string& up_key, page_id& up_right)
	{
		split = false;
		page* p = pool_->fetch(pid);
		if (p == nullptr) { pool_->unpin(pid); return false; }
		btree_node n(*p);

		//分为叶子和非叶
		if (n.is_leaf())
		{
			uint16_t idx = 0;
			if (n.leaf_lower_bound(slice(key.data(), key.size()), idx))//先确认是不是已经存在的叶子节点
			{
				pool_->unpin(pid);
				return false;
			}
			//不存在
			//先直接插入 前提是空间足够大
			if (n.can_fit(key.size(), val.getlen()))
			{
				n.insert_raw(idx, slice(key.data(), key.size()), val.getdate(), val.getlen());
				pool_->mark_dirty(pid);
				pool_->unpin(pid);
				return true;
			}
			//空间不够 裂
			//先拿出来
			std::vector<std::string>keys;
			std::vector<std::string>vals;
			n.collect_leaf(keys, vals);//现在在叶子节点
			//插入到临时数组中
			keys.insert(keys.begin() + idx, key);
			vals.insert(vals.begin() + idx, bt_copy(val));

			const size_t k = keys.size();
			std::vector<size_t> sizes(k);
			for (size_t i = 0; i < k; i++) { sizes[i] = k_btree_slot_size + keys[i].size() + vals[i].size(); }
			size_t m = 0;
			if (!bt_choose_split(sizes, false, m)) { pool_->unpin(pid); return false; }
			const page_id old_next = n.next_leaf();
			const page_id right_id = alloc_page();

			//左半部分可以直接重建 因为用着原来的空间
			if (!n.rebuild_leaf(pid, keys, vals, 0, m, right_id))
			{
				pool_->unpin(pid);
				return false;
			}
			pool_->mark_dirty(pid);
			pool_->unpin(pid);

			//右边
			page* rp = pool_->fetch_new(right_id, page_type::index);
			if (rp == nullptr) { return false; }
			if (!btree_node(*rp).rebuild_leaf(right_id, keys, vals, m, k, old_next))
			{
				pool_->unpin(right_id);
				return false;
			}
			pool_->mark_dirty(right_id);
			pool_->unpin(right_id);

			split = true;
			up_key = keys[m];
			up_right = right_id;
			return true;
		}
		else//非叶
		{
			//先找到叶子 所有数据都在叶子上
			const uint16_t ci = n.child_index(slice(key.data(), key.size()));//找到应该去哪里
			const page_id child = n.child_at(ci);
			pool_->unpin(pid);

			bool csplit = false;
			std::string ck;//放key
			page_id cr = k_invalid_page;//分裂后右孩子号

			//先尝试直接插入
			if (!insert_into(child, key, val, csplit, ck, cr)) { return false; }//不断递归确认到叶子
			if (!csplit) { return true; }

			//分裂了
			p = pool_->fetch(pid);
			if (p == nullptr) { pool_->unpin(pid); return false; }
			n = btree_node(*p);

			//当前节点没有满
			if (n.can_fit(ck.size(), sizeof(page_id)))
			{
				n.insert_raw(ci, slice(ck.data(), ck.size()), &cr, sizeof(page_id));
				pool_->mark_dirty(pid);
				pool_->unpin(pid);
				return true;
			}

			std::vector<std::string>keys;
			std::vector<page_id>children;
			n.collect_internal(keys, children);
			keys.insert(keys.begin() + ci, ck);
			children.insert(children.begin() + ci + 1, cr);

			const size_t k = keys.size();
			std::vector<size_t> sizes(k);
			for (size_t i = 0; i < k; i++) { sizes[i] = k_btree_slot_size + keys[i].size() + sizeof(page_id); }
			size_t m = 0;
			if (!bt_choose_split(sizes, true, m)) { pool_->unpin(pid); return false; }
			const page_id right_id = alloc_page();

			//同理
			if (!n.rebuild_internal(pid, keys, children, 0, m)) { pool_->unpin(pid); return false; }
			pool_->mark_dirty(pid);
			pool_->unpin(pid);

			page* rp = pool_->fetch_new(right_id, page_type::index);
			if (rp == nullptr) { return false; }
			if (!btree_node(*rp).rebuild_internal(right_id, keys, children, m + 1, k)) { pool_->unpin(right_id); return false; }
			pool_->mark_dirty(right_id);
			pool_->unpin(right_id);

			split = true;
			up_key = keys[m];
			up_right = right_id;
			return true;
		}
	}

	bool erase_from(page_id pid, const std::string& key, bool& removed)
	{
		removed = false;
		page* p = pool_->fetch(pid);
		if (p == nullptr) { return false; }
		btree_node n(*p);

		//在叶子节点才能删除
		if (n.is_leaf())
		{
			uint16_t idx = 0;
			if (!n.leaf_lower_bound(slice(key.data(), key.size()), idx))
			{
				pool_->unpin(pid);
				return true;
			}
			n.erase(idx);
			pool_->mark_dirty(pid);
			pool_->unpin(pid);
			removed = true;
			return true;
		}

		//不是叶子节点
		const uint16_t ci = n.child_index(slice(key.data(), key.size()));
		const page_id c = n.child_at(ci);
		pool_->unpin(pid);

		bool cremoved = false;
		if (!erase_from(c, key, cremoved)) { return false; }
		if (!cremoved) { return true; }
		removed = true;
		return fix_child(pid, ci);
	}

	//pid页的ci是否空 空则借或合并
	bool fix_child(page_id pid, uint16_t ci)
	{
		page_id cid = k_invalid_page;
		page_id lid = k_invalid_page;
		page_id rid = k_invalid_page;
		uint16_t n;
		{
			page* pp = pool_->fetch(pid);//取父节点
			if (pp == nullptr) { return false; }
			btree_node pn(*pp);

			n = pn.count();
			if (ci > n)
			{
				pool_->unpin(pid);
				return true;
			}
			cid = pn.child_at(ci);
			if (ci > 0)
			{
				lid = pn.child_at(ci - 1);
			}
			if (ci < n)
			{
				rid = pn.child_at(ci + 1);
			}
			pool_->unpin(pid);
		}

		//孩子还有东西
		{
			page* cp = pool_->fetch(cid);
			if (cp == nullptr) { return false; }
			const bool under = (btree_node(*cp).count() == 0);
			pool_->unpin(cid);
			if (!under) { return true; }
		}

		//左孩子可以借
		if (lid != k_invalid_page)
		{
			page* lp = pool_->fetch(lid);
			if (lp == nullptr) { return false; }
			const bool lend = (btree_node(*lp).count() >= 2);
			pool_->unpin(lid);
			if (lend && rotate_from_left(pid, ci)) { return true; }
		}
		//右孩子可以借
		if (rid != k_invalid_page)
		{
			page* rp = pool_->fetch(rid);
			if (rp == nullptr) { return false; }
			const bool rend = (btree_node(*rp).count() >= 2);
			pool_->unpin(rid);
			if (rend && rotate_from_right(pid, ci)) { return true; }
		}
		//都不行
		//合并
		if (lid != k_invalid_page) { return merge_children(pid, ci - 1); }
		if (rid != k_invalid_page) { return merge_children(pid, ci); }
		return true;
	}

	//改父节点的idx的key
	//由于记录是变长的 必须全部拆开才能重建
	bool set_parent_sep(page_id pid, uint16_t idx, slice key)
	{
		page* p = pool_->fetch(pid);
		if (p == nullptr) { return false; }
		btree_node n(*p);

		if (idx >= n.count())
		{
			pool_->unpin(pid);
			return false;
		}

		std::vector<std::string>keys;
		std::vector<page_id>children;
		n.collect_internal(keys, children);
		keys[idx] = bt_copy(key);

		const bool ok = n.rebuild_internal(pid, keys, children, 0, keys.size());
		pool_->mark_dirty(pid);
		pool_->unpin(pid);
		pool_->mark_dirty(pid);
		pool_->unpin(pid);
		return ok;
	}

	//删除后的再平衡 处理下溢
	//对于ci，其左兄弟ci-1有富裕
	//也要分叶子和非叶讨论
	//把左兄弟的最后一个给出
	//如果是非叶 左兄弟右孩子还要变更
	bool rotate_from_left(page_id pid, uint16_t ci)
	{
		page_id cid = k_invalid_page;//当前节点的页id
		page_id lid = k_invalid_page;//左兄弟的页id
		std::string sep;//保存左兄弟和当前节点的要变动的内容
		{
			page* pp = pool_->fetch(pid);//取父节点
			if (pp == nullptr) { return false; }
			btree_node pn(*pp);

			//取id
			cid = pn.child_at(ci);
			lid = pn.child_at(ci - 1);
			const slice s = pn.key_at(ci - 1);
			sep = bt_copy(s);
			pool_->unpin(pid);
		}

		page* cp = pool_->fetch(cid);
		if (cp == nullptr) { return false; }
		btree_node cn(*cp);
		page* lp = pool_->fetch(lid);
		if (lp == nullptr) { pool_->unpin(cid); return false; }
		btree_node ln(*lp);

		std::string new_sep;//新的

		if (cn.is_leaf())
		{
			const uint16_t li = static_cast<uint16_t>(ln.count() - 1);//左兄弟最后一条记录
			//值全部取出来
			const slice lk = ln.key_at(li);
			const slice lv = ln.leaf_value_at(li);
			new_sep = bt_copy(lk);
			const std::string v = bt_copy(lv);
			if (!cn.can_fit(lk.getlen(), lv.getlen()))
			{
				pool_->unpin(cid);
				pool_->unpin(lid);
				return false;
			}
			ln.erase(li);//删除
			cn.insert_raw(0, slice(new_sep.data(), new_sep.size()), v.data(), v.size());//重填
		}
		else//非叶
		{
			const uint16_t li = static_cast<uint16_t>(ln.count() - 1);//左兄弟最后一条记录
			const slice lk = ln.key_at(li);
			new_sep = bt_copy(lk);
			const page_id lc = ln.child_at(ln.count());//左兄弟最后一个孩子
			if (!cn.can_fit(sep.size(), sizeof(page_id)))
			{
				pool_->unpin(cid);
				pool_->unpin(lid);
				return false;
			}
			ln.erase(li);
			const page_id old_first = cn.first_child();
			cn.set_first_child(lc);
			page_id tmp = old_first;
			cn.insert_raw(0, slice(sep.data(), sep.size()), &tmp, sizeof(page_id));
		}
		pool_->mark_dirty(lid);
		pool_->mark_dirty(cid);
		pool_->unpin(cid);
		pool_->unpin(lid);
		set_parent_sep(pid, ci - 1, slice(new_sep.data(), new_sep.size()));
		return true;
	}

	bool rotate_from_right(page_id pid, uint16_t ci)
	{
		page_id cid = k_invalid_page;//当前节点的页id
		page_id rid = k_invalid_page;//左兄弟的页id
		std::string sep;//保存左兄弟和当前节点的要变动的内容
		{
			page* pp = pool_->fetch(pid);//取父节点
			if (pp == nullptr) { return false; }
			btree_node pn(*pp);

			//取id
			cid = pn.child_at(ci);
			rid = pn.child_at(ci + 1);
			const slice s = pn.key_at(ci);
			sep = bt_copy(s);
			pool_->unpin(pid);
		}

		page* cp = pool_->fetch(cid);
		if (cp == nullptr) { return false; }
		btree_node cn(*cp);
		page* rp = pool_->fetch(rid);
		if (rp == nullptr) { pool_->unpin(cid); return false; }
		btree_node rn(*rp);

		std::string new_sep;//新的

		if (cn.is_leaf())
		{
			const slice rk = rn.key_at(0);//第一个孩子
			const slice rv = rn.leaf_value_at(0);
			new_sep = bt_copy(rk);
			const std::string v = bt_copy(rv);
			if (!cn.can_fit(rk.getlen(), rv.getlen()))
			{
				pool_->unpin(cid);
				pool_->unpin(rid);
				return false;
			}
			rn.erase(0);//删除
			cn.insert_raw(cn.count(), slice(new_sep.data(), new_sep.size()), v.data(), v.size());//重填
			//用来更新父节点
			const slice nk = rn.key_at(0);
			new_sep = bt_copy(nk);
		}
		else//非叶
		{
			const page_id e0 = rn.first_child();
			const page_id e1 = rn.child_at(1);
			const slice rk = rn.key_at(0);
			new_sep = bt_copy(rk);
			if (!cn.can_fit(sep.size(), sizeof(page_id)))
			{
				pool_->unpin(cid);
				pool_->unpin(rid);
				return false;
			}
			rn.erase(0);
			rn.set_first_child(e1);
			page_id tmp = e0;
			cn.insert_raw(cn.count(), slice(sep.data(), sep.size()), &tmp, sizeof(page_id));
		}
		pool_->mark_dirty(rid);
		pool_->mark_dirty(cid);
		pool_->unpin(cid);
		pool_->unpin(rid);
		set_parent_sep(pid, ci, slice(new_sep.data(), new_sep.size()));
		return true;
	}

	//pid的li和li+1合并到li 并删除li+1
	bool merge_children(page_id pid, uint16_t li)
	{
		page_id lid = k_invalid_page;//当前节点的页id
		page_id rid = k_invalid_page;//左兄弟的页id
		std::string sep;//保存左兄弟和当前节点的要变动的内容
		{
			page* pp = pool_->fetch(pid);//取父节点
			if (pp == nullptr) { return false; }
			btree_node pn(*pp);

			//取id
			lid = pn.child_at(li);
			rid = pn.child_at(li + 1);
			const slice s = pn.key_at(li);
			sep = bt_copy(s);
			pool_->unpin(pid);
		}

		page* lp = pool_->fetch(lid);
		if (lp == nullptr) { return false; }
		btree_node ln(*lp);
		page* rp = pool_->fetch(rid);
		if (rp == nullptr) { pool_->unpin(lid); return false; }
		btree_node rn(*rp);

		std::string new_sep;//新的

		if (ln.is_leaf())
		{
			std::vector <std::string > k;
			std::vector<std::string>v;
			ln.collect_leaf(k, v);
			std::vector <std::string > k2;
			std::vector<std::string>v2;
			rn.collect_leaf(k2, v2);
			k.insert(k.end(), k2.begin(), k2.end());
			v.insert(v.end(), v2.begin(), v2.end());
			const page_id next = rn.next_leaf();
			ln.rebuild_leaf(lid, k, v, 0, k.size(), next);
		}
		else
		{
			std::vector <std::string > k;
			std::vector<page_id>p;
			ln.collect_internal(k, p);
			std::vector <std::string > k2;
			std::vector<page_id>p2;
			rn.collect_internal(k2, p2);
			k.push_back(sep);
			p.push_back(p2[0]);
			for (size_t i = 0; i < k2.size(); i++)
			{
				k.push_back(k2[i]);
				p.push_back(p2[i + 1]);
			}
			ln.rebuild_internal(lid, k, p, 0, k.size());
		}
		pool_->mark_dirty(lid);
		pool_->unpin(lid);
		pool_->unpin(rid);

		//子节点处理好了 从父节点摘
		{
			page* pp = pool_->fetch(pid);//取父节点
			if (pp == nullptr) { return false; }
			btree_node pn(*pp);

			pn.erase(li);
			pool_->mark_dirty(pid);
			pool_->unpin(pid);
		}
		return true;
	}

	bool verify_node(page_id pid, int depth, int& leaf_depth, uint64_t& leaf_keys, const std::string* lo, const std::string* hi)
	{
		page* p = pool_->fetch(pid);
		if (p == nullptr) { return false; }
		btree_node n(*p);
		if (!n.verify_layout())
		{
			pool_->unpin(pid);
			return false;
		}
		const uint16_t c = n.count();

		bool ok = true;
		if (n.is_leaf())//叶子节点
		{
			if (leaf_depth < 0) { leaf_depth = depth; }
			else if (leaf_depth != depth) { ok = false; }
			for (uint16_t i = 0; i < c; i++)
			{
				const slice k = n.key_at(i);
				const std::string ks = bt_copy(k);
				if (lo != nullptr && ks.compare(*lo) < 0)
				{
					ok = false;
					break;
				}
				if (hi != nullptr && ks.compare(*hi) >= 0)
				{
					ok = false;
					break;
				}
				leaf_keys++;
			}
			pool_->unpin(pid);
			return ok;
		}

		//把范围切小 迭代检测 比较只有叶子节点有数据
		std::vector<std::string>within;
		within.reserve(c);
		for (uint16_t i = 0; i < c; i++)
		{
			const slice s = n.key_at(i);
			within.emplace_back(bt_copy(s));
		}

		std::vector<page_id>kids;//c个点有c+1个孩子
		kids.reserve(c + 1);
		for (uint16_t i = 0; i <= c; i++)
		{
			kids.emplace_back(n.child_at(i));
		}

		pool_->unpin(pid);

		for (uint16_t i = 0; ok && i <= c; i++)
		{
			const std::string* clo = (i == 0) ? lo : &within[i - 1];
			const std::string* chi = (i == c) ? hi : &within[i];
			ok = verify_node(kids[i], depth + 1, leaf_depth, leaf_keys, clo, chi);
		}
		return ok;
	}

	Pool* pool_ = nullptr;
	btree_meta meta_ = {};
};