#pragma once
#include<cstdint>
#include<cstring>
#include<cstddef>
//一页在内存长什么样
// 每一页内部的排布：页头 32B 页体 4064B
// 怎么读写文件file_io.h 往页里塞记录record.h 缓存最近用过的页buffer_pool.h

inline constexpr uint32_t k_page_size = 4096;
using page_id = uint32_t;
inline constexpr page_id k_invalid_page = 0xFFFFFFFFu;
inline constexpr uint32_t k_page_magic = 0x50414745u;//十六进制无符号数

// FNV-1a 的两个常量。页校验和（本文件）和 WAL 记录校验和（wal.h）都用它算。
inline constexpr uint32_t k_fnv_offset_basis = 2166136261u;
inline constexpr uint32_t k_fnv_prime = 16777619u;

enum class page_type :uint16_t
{
	invalid = 0,//还没有初始化
	free = 1,//空闲页 以前用过 现在没有
	data = 2,//数据页 记录装在这里
	index = 3,//索引页 B+树节点
	meta = 4,//原数据页 目录
	overflow = 5,//溢出页 太大的放在这里
	last = 6,//类型总数的边界 做检查用
};

//页头 固定 32 字节 钉在每一页的最开头 只能是纯数据 无指针
struct page_header
{
	uint32_t magic;//只有是PAGE的时候才算是页号
	uint32_t id;//页号
	uint32_t lsn;//最后改动这页的日志序号
	uint32_t checksum;//页体的校验和 用来发现只写了一半的页
	uint16_t type;//类型 page_type
	uint16_t slot_count;//多少条记录
	uint16_t free_start;//空闲起点
	uint16_t free_end;//空闲终点
	uint32_t next;//逻辑上下一个页号
	uint32_t prev;//逻辑上上一个页号
};

static_assert(sizeof(page_header) == 32, "页头必须正好 32 字节");

class page
{
private:
	//4096 的整数倍地址
	//unsigned表明纯字节
	alignas(k_page_size)unsigned char raw_[k_page_size];
public:
	page() { clear(); }

	//页头
	//raw_的地址就是页头地址 前面的32B字节按照page_header的方式读取 后面的另有方式
	page_header* header() { return reinterpret_cast<page_header*>(raw_); }
	const page_header* header() const { return reinterpret_cast<const page_header*>(raw_); }

	//页体
	unsigned char* body() { return raw_ + sizeof(page_header); }
	const unsigned char* body()const { return raw_ + sizeof(page_header); }

	static constexpr size_t body_size() { return k_page_size - sizeof(page_header); }

	unsigned char* raw() { return raw_; }
	const unsigned char* raw()const { return raw_; }

	//初始化
	void clear() { std::memset(raw_, 0, k_page_size); }

	void init(page_id id, page_type t)
	{
		clear();
		page_header* h = header();
		h->magic = k_page_magic;
		h->id = id;
		h->type = static_cast<uint16_t>(t);
		h->lsn = 0;
		h->slot_count = 0;
		h->free_start = 0;
		h->free_end = static_cast<uint16_t>(body_size());
		h->next = k_invalid_page;
		h->prev = k_invalid_page;
		stamp_checksum();
	}

	//校验和
	//避免写数据写到一般设备停止运行导致缺失数据
	// FNV-1a 保证每一个字节的变动都可以被发现
	uint32_t compute_checksum()const
	{
		uint32_t h = k_fnv_offset_basis;
		const unsigned char* p = body();
		for (size_t i = 0; i < body_size(); i++)
		{
			h ^= p[i];//异或
			h *= k_fnv_prime;
		}
		return h;
	}
	void stamp_checksum() { header()->checksum = compute_checksum(); }
	bool checksum_ok() const { return header()->checksum == compute_checksum(); }

	//自检
	bool id_is(page_id id)const { return id == header()->id; }
	//整页自检
	bool verify()const
	{
		const page_header* h = header();
		if (h->magic != k_page_magic) { return false; }
		if (h->type >= static_cast<uint16_t>(page_type::last)) { return false; }
		if (h->free_start > h->free_end) { return false; }
		if (h->free_end > static_cast<uint32_t>(body_size())) { return false; }
		if (!checksum_ok()) { return false; }
		return true;
	}

	//页内空间
	size_t free_bytes()const
	{
		const size_t b = header()->free_start;
		const size_t e = header()->free_end;
		return (e > b) ? e - b : 0;
	}
	static bool in_body(size_t off, size_t len)
	{
		if (off > body_size()) { return false; }
		return len <= (body_size() - off);
	}

	page_id id() const { return header()->id; }
	page_type type() const { return static_cast<page_type>(header()->type); }
	uint16_t slot_count() const { return header()->slot_count; }
	uint32_t lsn() const { return header()->lsn; }
	page_id next() const { return header()->next; }
	page_id prev() const { return header()->prev; }

	void set_type(page_type t) { header()->type = static_cast<uint16_t>(t); }
	void set_slot_count(uint16_t n) { header()->slot_count = n; }
	void set_lsn(uint32_t v) { header()->lsn = v; }
	void set_next(page_id v) { header()->next = v; }
	void set_prev(page_id v) { header()->prev = v; }
	void set_free_range(uint16_t start, uint16_t end) { header()->free_start = start; header()->free_end = end; }
};

static_assert(k_page_size == 4096, "页的大小必须要4kB");
static_assert((k_page_size& (k_page_size - 1)) == 0, "页的大小必须是2的幂");
static_assert(sizeof(page) == k_page_size, "页应该刚好占有一页");
static_assert(alignof(page) == k_page_size, "page必须按页对齐");

//id从哪开始
inline uint64_t page_offset(page_id id) { return static_cast<uint64_t>(id) * k_page_size; }

//off字节属于那一页
inline page_id offset_page(uint64_t off) { return static_cast<page_id>(off / k_page_size); }

inline const char* page_type_name(page_type t)
{
	switch (t)
	{
	case page_type::free:     return "free";
	case page_type::data:     return "data";
	case page_type::index:    return "index";
	case page_type::meta:     return "meta";
	case page_type::overflow: return "overflow";
	default:                  return "invalid";
	}
}