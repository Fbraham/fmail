#pragma once
#include"page.h"
#include"Slice.h"

#include<cstdint>
#include<cstring>
#include<algorithm>

//也遵循page的4KB大小 故同理32KB+4064KB
//槽目录            空闲区           记录数据
//0      free_start         free_end           4064
//数据从后往前填充 都可以使用中间的空闲区

struct page_slot
{
	uint16_t off;//如果等于0表示记录被删了
	uint16_t len;//4064填不满65536
};
static_assert(sizeof(page_slot) == 4, "一个槽4个字节");
//无效
inline constexpr uint16_t k_no_slot = 0xFFFFu;//即65536
//最多多少个槽
inline constexpr uint16_t k_page_slot_max = static_cast<uint16_t>(page::body_size() / sizeof(page_slot));

class record_page
{
public:
	explicit record_page(page& p) :p_(&p) {}

	page& raw_page() { return *p_; }
	const page& raw_page()const { return *p_; }

	static void format(page& p, page_id id) { p.init(id, page_type::data); }

	bool is_record_page()const
	{
		const page& p = *p_;
		return p.header()->magic == k_page_magic && p.type() == page_type::data && p.slot_count() <= k_page_slot_max;
	}

	uint16_t slot_count()const { return p_->header()->slot_count; }
	uint16_t slot_limit()const { return k_page_slot_max; }
	uint16_t low_water()const { return p_->header()->free_start; }
	uint16_t high_water()const { return p_->header()->free_end; }

	size_t free_bytes()const { return p_->free_bytes(); }
	size_t occupied_bytes()const { return p_->body_size() - free_bytes(); }

	static constexpr size_t max_record_bytes() { return page::body_size() - sizeof(page_slot); }

	uint16_t live_count()const
	{
		uint16_t t = 0;
		for (uint16_t i = 0; i < slot_count(); i++)
		{
			if (slots()[i].off != 0) { t++; }
		}
		return t;
	}
	//墓碑占有字节
	size_t tombstone_bytes()const
	{
		return static_cast<size_t>(slot_count() - live_count()) * sizeof(page_slot);
	}

	bool alive(uint16_t i)const
	{
		if (i >= slot_count()) { return false; }
		return slots()[i].off != 0;
	}

	uint16_t insert(slice rec)
	{
		const size_t len = rec.getlen();
		if (len > max_record_bytes()) { return k_no_slot; }
		if (len > 0 && rec.getdate() == nullptr) { return k_no_slot; }

		const uint16_t n = slot_count();
		if (n >= k_page_slot_max) { return k_no_slot; }

		const size_t need = sizeof(page_slot) + len;
		if (need > free_bytes()) { return k_no_slot; }

		page_header* h = p_->header();
		const uint16_t data_off = static_cast<uint16_t>(h->free_end - len);
		if (len > 0) { std::memcpy(p_->body() + data_off, rec.getdate(), len); }

		page_slot* s = &slots()[n];
		s->len = static_cast<uint16_t>(len);
		s->off = data_off;

		h->slot_count = n + 1;
		h->free_start = h->free_start + sizeof(page_slot);
		h->free_end = data_off;
		p_->stamp_checksum();
		return n;
	}

	bool get(uint16_t i, slice& out)const
	{
		if (!alive(i)) { return false; }
		const page_slot* s = &slots()[i];
		out = slice(reinterpret_cast<const char*>(p_->body()) + s->off, s->len);
		return true;
	}

	bool set(uint16_t i, slice res)
	{
		if (!alive(i)) { return false; }
		const size_t len = res.getlen();
		if (len > 0 && res.getdate() == nullptr) { return false; }//避免没有内容

		page_slot* s = &slots()[i];
		if (len > s->len) { return false; }//避免过长覆盖了其他slot里面的数据
		if (len > 0) { std::memcpy(p_->body() + s->off, res.getdate(), len); }
		s->len = static_cast<uint16_t>(len);
		p_->stamp_checksum();
		return true;
	}

	//攒够了在全部搬出 避免过大的开销
	bool erase(uint16_t i)
	{
		if (!alive(i)) { return false; }
		page_slot* s = &slots()[i];
		s->off = 0;
		s->len = 0;
		p_->stamp_checksum();
		return true;
	}

	void reset()
	{
		p_->set_slot_count(0);
		p_->set_free_range(0, static_cast<uint16_t>(page::body_size()));
		p_->stamp_checksum();
	}

	uint16_t first()const
	{
		for (uint16_t i = 0; i < slot_count(); i++)
		{
			if (slots()[i].off != 0) { return i; }
		}
		return k_no_slot;
	}
	uint16_t next(uint16_t i)const
	{
		const uint16_t n = slot_count();
		if (i >= n) { return k_no_slot; }
		for (uint16_t j = i + 1; j < n; j++)
		{
			if (slots()[j].off != 0) { return j; }
		}
		return k_no_slot;
	}

	//把所有活记录往页尾挤紧 墓碑和洞一起回收 槽号不变
	void compact()
	{
		const uint16_t n = slot_count();
		if (n == 0)//空
		{
			p_->set_free_range(0, static_cast<uint16_t>(page::body_size()));
			p_->stamp_checksum();
			return;
		}

		//取活地址
		uint16_t order[k_page_slot_max];
		uint16_t live = 0;
		for (uint16_t i = 0; i < n; i++)
		{
			if (slots()[i].off != 0) { order[live++] = i; }
		}
		//把活着的从大到小排序 大的本质上靠近页尾
		std::sort(order, order + live, [this](uint16_t a, uint16_t b) {return slots()[a].off > slots()[b].off; });

		uint16_t dst = static_cast<uint16_t>(page::body_size());
		for (uint16_t k = 0; k < live; k++)
		{
			page_slot* s = &slots()[order[k]];
			dst = dst - s->len;//前移
			if (dst != s->off)//确定发生了实际前移
			{
				std::memmove(p_->body() + dst, p_->body()+s->off, s->len);
				s->off = dst;
			}
		}
		p_->set_free_range(static_cast<uint16_t>(sizeof(page_slot)) * n, dst);
		p_->stamp_checksum();
	}

	bool verify_layout()const
	{
		const page& p = *p_;
		const page_header* h = p.header();
		if (h->magic != k_page_magic) { return false; }
		if (h->type != static_cast<uint16_t>(page_type::data)) { return false; }
		if (!p.checksum_ok()) { return false; }

		const uint16_t n = h->slot_count;
		if (n > k_page_slot_max) { return false; }
		if (h->free_start != static_cast<uint16_t>(sizeof(page_slot) * n)) { return false; }
		if (h->free_start > h->free_end) { return false; }
		if (h->free_end > static_cast<uint16_t>(page::body_size())) { return false; }

		const page_slot* s = slots();
		for (uint16_t i = 0; i < n; i++)
		{
			if (s[i].off == 0) { continue; }
			if (s[i].off < h->free_end) { return false; }
			if (!page::in_body(s[i].off, s[i].len)) { return false; }
			for (uint16_t j = i + 1; j < n; j++)
			{
				if (s[j].off == 0) { continue; }
				if (overlap(s[i], s[j])) { return false; }
			}
		}
		return true;
	}
private:
	page_slot* slots() { return reinterpret_cast<page_slot*>(p_->body()); }
	const page_slot* slots()const { return reinterpret_cast<const page_slot*>(p_->body()); }

	static bool overlap(const page_slot& a, const page_slot& b)
	{
		const uint32_t ae = static_cast<uint32_t>(a.off) + a.len;
		const uint32_t be = static_cast<uint32_t>(b.off) + b.len;
		return a.off < be && b.off < ae;
	}

	page* p_;
};