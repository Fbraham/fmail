#pragma once
//指针移动
#include<cstddef>
#include<cstdlib>
#include<new>
#include<cassert>
#include<cstdint>
//申请内存、重置、查看用量
class arena
{
private:
	//起点 当前 剩余 总共
	char* start;
	char* current;
	size_t remain;
	size_t total;
public:
	arena(size_t initial_size)
	{
		//申请空间
		//失败抛出异常
		//malloc返回void* 使用static_cast<>转换为char*
		//内存分配至少为1（输入为0）
		start = static_cast<char*>(malloc(initial_size ? initial_size : 1));
		if (!start) { throw std::bad_alloc(); }
		current = start;
		remain = initial_size ? initial_size : 1;
		total = initial_size ? initial_size : 1;
	}
	~arena()
	{
		free(start);
	}

	//分配
	//空间不足返回nullptr
	char* allocate(size_t byte)
	{
		if (byte > remain) { return nullptr; }
		char* result = current;
		current += byte;
		remain -= byte;
		return result;
	}
	//对齐分配
	char* allocate_aligned(size_t byte,size_t aligned_size=8)//尽量满足不同设备最小字节和最大字节 平衡点
	{
		if (byte > remain) { return nullptr; }
		//首先对aligned_size判断，其值必须要2的多少倍，并求幂
		assert(aligned_size != 0 && (aligned_size & (aligned_size - 1)) == 0);
		//取地址
		//获取地址转为整数计算 需要使用<cstdint>中的uintptr_t 保存数据 reinterpret_cast从比特转为数值（跨层面）
		uintptr_t add = reinterpret_cast<uintptr_t>(current);
		//填充字节
		size_t pad = (aligned_size - add % aligned_size) % aligned_size;
		//检测大小
		if (pad > remain - byte) { return  nullptr; }

		current += pad;
		remain -= pad;

		char* result = current;
		current += byte;
		remain -= byte;
		return result;

	}
	//重置
	void reset()
	{
		current = start;
		remain = total;
	}
	//用量
	size_t used() const
	{
		return current - start;
	}

	//同时禁止拷贝构造
	arena(const arena&) = delete;
	arena& operator=(const arena&) = delete;
	arena(arena&&) = delete;
	arena& operator=(arena&&) = delete;

};