#pragma once
#include "Slice.h"
#include<cstdlib>
#include<cassert>
#include<new>
#include<cstring>
//动态字节缓冲
//先写再读，所以恒有 write_index >= read_index
class fixedbuffer
{
private:
	char* date;
	size_t capacity;
	size_t initial_size;
	size_t read_index;
	size_t write_index;
	//如果prepend空间不够用 8B装12B的情况
	void grow(size_t need)
	{
		//重新分配使用realloc
		size_t newcap = capacity > 0 ? capacity : initial_size;
		while (newcap < need)
		{
			newcap *= 2;
		}
		char* result = static_cast<char*>(std::realloc(date, newcap));
		//异常处理
		assert(result != nullptr);
		date = result;
		capacity = newcap;
	}
public:
	fixedbuffer(size_t initialsize)
	{
		capacity = initialsize;
		initial_size = initialsize;
		read_index = 0;
		write_index = 0;

		if (capacity == 0) { capacity = initial_size = 1; }
		date = static_cast<char*>(std::malloc(capacity));//和arena中同理
		if (date == nullptr)
		{
			throw std::bad_alloc();
		}
	}
	~fixedbuffer()
	{
		free(date);
		date = nullptr;
	}

	void append(const char* src, size_t len)
	{
		//先判断参数
		if (len == 0 || src == nullptr)
		{
			return;
		}
		//确认空间是否够用
		ensure_capacity(len);
		std::memcpy(this->date + write_index, src, len);
		write_index += len;
	}
	//重构
	void append(slice exp)
	{
		append(exp.getdate(), exp.getlen());
	}
	void prepend(const char* src, size_t len)
	{
		if (len == 0 || src == nullptr)
		{
			return;
		}
		//明确空间
		size_t read = readable_byte();
		if (read + len > capacity)
		{
			grow(read + len);
		}
		//选择read
		size_t newReader = capacity - read;//可读数据整体推到尾部，前区空出 capacity-read 的连续空间
		if (read > 0)
		{
			std::memmove(this->date + newReader, this->date + read_index, read);
		}
		read_index = newReader - len;
		write_index = capacity;
		std::memcpy(this->date + read_index, src, len);
	}
	void prepend(slice exp)
	{
		prepend(exp.getdate(), exp.getlen());
	}

	//read
	slice peek() const
	{
		return slice(date + read_index, readable_byte());
	}
	slice read(size_t len)
	{
		//防溢出
		if (len > readable_byte()) { len = readable_byte(); }
		slice result(date + read_index, len);
		read_index += len;
		return result;
	}
	slice read_all()
	{
		slice result = peek();
		retrieve_all();
		return result;
	}
	void retrieve(size_t len)
	{
		if (readable_byte() <= len)
		{
			retrieve_all();
		}
		else
		{
			read_index += len;
		}
	}
	void retrieve_all()
	{
		//逻辑清空 因为先写再读
		read_index = 0;
		write_index = 0;
	}
	//查询状态 只读
	size_t readable_byte() const
	{
		return write_index - read_index;
	}
	size_t writable_byte() const
	{
		return capacity - write_index;
	}
	size_t prependable_byte() const
	{
		return read_index;
	}
	//确定空间
	//虽然 index 一开始都是 0，但先写再读，恒有 write_index >= read_index
	void ensure_capacity(size_t len)
	{
		//空闲区够用
		if (writable_byte() >= len) { return; }
		//prepend+writable_byte够
		//逻辑平移 prepend区变为0
		size_t read = readable_byte();
		if (prependable_byte() + writable_byte() >= len)
		{
			if (read > 0 && read_index != 0)//可读数据不在开头才需要搬
			{
				std::memmove(date, date + read_index, read);
			}
			read_index = 0;
			write_index = read;
			return;
		}

		//不够
		grow(read + len);
	}
	void reset()
	{
		read_index = 0;
		write_index = 0;
	}
	char* getdate()
	{
		return date;
	}
	size_t getinitial_size()
	{
		return initial_size;
	}
	size_t getreadindex()
	{
		return read_index;
	}
	size_t getwriteindex()
	{
		return write_index;
	}
};