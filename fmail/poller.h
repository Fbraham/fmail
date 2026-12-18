#pragma once
#include"win_header.h"
#include"net_common.h"
#include<vector>
#include<unordered_map>
#include<cstddef>

class poller//不关心任何fd的生死，只登记、等待
{
public:
	static constexpr short k_read = POLLRDNORM;
	static constexpr short k_write = POLLWRNORM;

	static bool is_readable(short re)
	{
		return (re & (POLLRDNORM | POLLHUP | POLLERR | POLLNVAL)) != 0;//位与运算 全部一致才为1
	}
	static bool is_writable(short re)
	{
		return (re & POLLWRNORM) != 0;
	}
	static bool is_broken(short re)
	{
		return (re & (POLLERR | POLLNVAL)) != 0;
	}
	static bool is_hangup(short re)
	{
		return (re & POLLHUP) != 0;
	}

	bool add(SOCKET fd, short events, void* user = nullptr);
	bool mod(SOCKET fd, short events);
	bool del(SOCKET fd);
	bool has(SOCKET fd)const;
	void* user_of(SOCKET fd)const;
	short events_of(SOCKET fd)const;
	short revents_of(SOCKET fd)const;
	size_t size()const { return ents_.size(); }
	int last_err()const { return last_err_; }

	int wait(int timeout_ms);

	size_t ready_count()const { return rfd_.size(); }
	SOCKET ready_fd(size_t i)const { return rfd_[i]; }
	short ready_revents(size_t i)const { return rre_[i]; }
	void* ready_user(size_t i)const { return rusr_[i]; }
	void clear();

	size_t stale_count()const { return stale_.size(); }
	SOCKET stale_fd(size_t i)const { return stale_[i]; }
	size_t drop_stale();
private:
	struct entry
	{
		SOCKET fd_ = INVALID_SOCKET;
		short events_ = 0;//我关心的
		void* user_ = nullptr;
		short revents_ = 0;//系统给的
	};
	std::vector<entry>ents_;
	std::unordered_map<SOCKET, size_t>idx_;//便于读取的下标
	std::vector<WSAPOLLFD>pfds_;//pollfd

	//不需要存events 因为这个自己关注的生命周期更长
	std::vector<SOCKET>rfd_;
	std::vector<short>rre_;
	std::vector<void*>rusr_;
	std::vector<SOCKET>stale_;

	int last_err_ = 0;
};

inline bool poller::add(SOCKET fd, short events, void* user)
{
	if (fd == INVALID_SOCKET) { return false; }
	if (idx_.find(fd) != idx_.end()) { return false; }

	entry e;
	e.fd_ = fd;
	e.events_ = events;
	e.user_ = user;

	idx_[fd] = ents_.size();
	ents_.push_back(e);
	return true;
}
inline bool poller::mod(SOCKET fd, short events)
{
	const auto it = idx_.find(fd);
	if (it == idx_.end()) { return false; }
	ents_[it->second].events_ = events;//it->对应size_t
	return true;
}
inline bool poller::del(SOCKET fd)
{
	const auto it = idx_.find(fd);
	if (it == idx_.end()) { return false; }

	const size_t i = it->second;//取下表
	idx_.erase(it);//删除最后一个

	const size_t last = ents_.size() - 1;
	if (i != last)
	{
		ents_[i] = ents_[last];//
		idx_[ents_[i].fd_] = i;
	}
	ents_.pop_back();
	return true;
}

inline bool poller::has(SOCKET fd)const
{
	return idx_.find(fd) != idx_.end();
}
inline void* poller::user_of(SOCKET fd)const
{
	const auto it = idx_.find(fd);
	return (it == idx_.end()) ? nullptr : ents_[it->second].user_;
}
inline short poller::events_of(SOCKET fd)const
{
	const auto it = idx_.find(fd);
	return (it == idx_.end()) ? static_cast<short>(0) : ents_[it->second].events_;
}
inline short poller::revents_of(SOCKET fd)const
{
	const auto it = idx_.find(fd);
	return (it == idx_.end()) ? static_cast<short>(0) : ents_[it->second].revents_;
}

inline void poller::clear()
{
	ents_.clear();
	idx_.clear();
}
inline size_t poller::drop_stale()
{
	size_t n = 0;
	for (size_t i = 0; i < stale_.size(); i++)
	{
		if (del(stale_[i])) { n++; }
	}
	stale_.clear();//释放空间
	return n;
}
inline int poller::wait(int timeout_ms)//核心
{
	//先清空上一轮的
	rfd_.clear();
	rre_.clear();
	rusr_.clear();
	stale_.clear();
	last_err_ = 0;
	for (size_t i = 0; i < ents_.size(); i++) { ents_[i].revents_ = 0; }
	if (ents_.empty())
	{
		if (timeout_ms > 0) { ::Sleep(static_cast<DWORD>(timeout_ms)); }//0 -1一样直接返回
		return 0;
	}

	pfds_.resize(ents_.size());
	for (size_t i = 0; i < ents_.size(); i++)
	{
		pfds_[i].fd = ents_[i].fd_;
		pfds_[i].events = ents_[i].events_;
		pfds_[i].revents = 0;
	}
	const int rc = ::WSAPoll(pfds_.data(), static_cast<ULONG>(pfds_.size()), timeout_ms);

	for (size_t i = 0; i < pfds_.size(); i++)
	{
		const short re = pfds_[i].revents;
		ents_[i].revents_ = re;

		if ((re & POLLNVAL) != 0)
		{
			stale_.push_back(ents_[i].fd_);
			continue;
		}
		if (re != 0)
		{
			rfd_.push_back(ents_[i].fd_);
			rre_.push_back(re);
			rusr_.push_back(ents_[i].user_);
		}
	}
	if (rc == SOCKET_ERROR)
	{
		//all is bad fd
		last_err_ = net_last_error();
		return -1;
	}
	return static_cast<int>(rfd_.size());
}