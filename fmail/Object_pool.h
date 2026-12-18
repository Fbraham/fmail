#pragma once
#include<cstddef>
#include<cassert>
#include<new>
#include<cstdint>
#include<utility>
//作为各种池的对象
template<typename T, size_t N>
//申请好内存后只使用已有的
class Objectpool
{
private:
	union Slot
	{
		T object;
		Slot* next_free;
		Slot(){}
		~Slot(){}
		Slot(const Slot&) = delete;
		Slot& operator = (const Slot&) = delete;
	};

	Slot slot_arr[N];
	Slot* free_list;//空闲表表头
	size_t free_count;//空闲数 免得遍历
	bool used[N];//确定哪个使用了

	bool owns(const T* obj, size_t& index)const//找到位置后传参回去
	{
		if (obj == nullptr) { return false; }

		//转为uitptr_t才能判断
		uintptr_t p = reinterpret_cast<uintptr_t>(obj);
		uintptr_t start = reinterpret_cast<uintptr_t>(slot_arr);
		uintptr_t end = start + sizeof(Slot) * N;
		if (p < start || p >= end) { return false; }//还是不在范围
		//在范围里面
		//如果不在正确位置就报错 
		if ((p - start) % sizeof(Slot) != 0) { return false; }
		index = static_cast<size_t>((p - start) / sizeof(Slot));
		return true;
	}

public:
	Objectpool()
	{
		free_list = nullptr;
		free_count = N;
		for (size_t i = 0; i < N; i++)
		{
			//关键一行 placement new的用法
			new (&slot_arr[i].next_free)Slot* (i + 1 < N ? &slot_arr[i + 1] : nullptr);
			used[i] = false;
		}
		free_list = &slot_arr[0];
	}
	~Objectpool()
	{
		for (size_t i = 0; i < N; ++i)
		{
			if (used[i]) { slot_arr[i].object.~T(); }
		}
	}
	//禁止拷贝和赋值构造
	Objectpool(const Objectpool&) = delete;
	Objectpool& operator = (const Objectpool&) = delete;

	//T的类型不清楚 避免重构很多函数
	template<typename... Args>
	T* acquire(Args&&... args)
	{
		if (free_list == nullptr)
		{
			assert(false && "objectpool:pool if full");
			return nullptr;
		}
		Slot* tem = free_list;
		free_list = tem->next_free;
		//确认位置用的
		size_t index = static_cast<size_t>(tem - slot_arr);
		free_count--;

		//还是placement new的用法
		//forward用来完美转发，因为是不定参数，而且要做到左值对左值 右值对右值
		T* res = new(&tem->object)T(std::forward<Args>(args)...);
		used[index] = true;
		return res;
	}

	void release(T* obj)
	{
		//先确保本池
		size_t index = 0;
		if (!owns(obj, index)) { return; }

		//重点 必须是没有归还过的
		if (!used[index]) { return; }

		obj->~T();
		used[index] = false;

		new(&slot_arr[index].next_free)Slot* (free_list);
		free_list = &slot_arr[index];
		free_count++;
	}

	size_t remain() const
	{
		return free_count;
	}

	bool isFull() const
	{
		return free_count == 0;
	}
};
