#pragma once
#include<cstddef>
#include<cstring>//memcmp
//不涉及具体数据，提供操作
class slice
{
private:
	const char* date;
	size_t len;
public:
	slice()
	{
		date = nullptr;
		len = 0;
	}

	slice(const char* a, size_t b)
	{
		date = a;
		len = b;
	}

	~slice()
	{

	}
	const char* getdate() const
	{
		return date;
	}

	size_t getlen() const
	{
		return len;
	}

	bool isempty() const
	{
		return len == 0;//(nullptr,0) and (ptr,0) is same!!!
	}

	void remove(size_t n)
	{
		if (len >= n)
		{
			date += n;
			len -= n;
		}
	}

	char operator[](size_t i)const
	{
		return date[i];
	}

	int compare(const slice& other) const
	{
		size_t min = len < other.len ? len : other.len;
		int r = std::memcmp(date, other.date, min);
		if (r != 0)
		{
			return r;
		}
		if (len < other.len) { return -1; };
		if (len > other.len) { return 1; };
		return 0;
	}
};
