#pragma once
#include"win_header.h"
#include"net_common.h"
#include"socket.h"
#include"poller.h"
#include"timer.h"
#include<cstdint>
#include<string>
#include<functional>
#include<mutex>
#include<unordered_map>
#include<vector>
#include<utility>

class event_loop;
//把poller和socket拼在一起
class connection
{
public:
	connection(const connection&) = delete;
	connection& operator=(const connection&) = delete;

	uint64_t id()const { return id_; }
	SOCKET fd()const { return sock_.native(); }
	const std::string& peer()const { return peer_; }
	tcp_socket& socket() { return sock_; }
	const tcp_socket& socket()const { return sock_; }

	const char* data()const { return in_.data() + in_off_; }
	size_t size()const { return in_.size() - in_off_; }//in_还剩多少空间
	void consume(size_t n);
	std::string talk_all();

	void send(const char* p, size_t n);
	void send(const std::string& s) { send(s.data(), s.size()); }
	size_t pending()const { return out_.size() - out_off_; }

	bool alive()const { return !dead_; }
	bool eof()const { return eof_; }
	bool closing()const { return closing_; }
	bool dead()const { return dead_; }
	int last_err()const { return last_err_; }

	void close();
	void abort();
private:
	friend class event_loop;
	connection(tcp_socket s, uint64_t id, event_loop* loop);
	io_result flush_some();

	tcp_socket sock_;
	uint64_t id_ = 0;
	std::string peer_;//地址信息
	event_loop* loop_ = nullptr;//事件循环

	std::string in_;//收缓冲区
	size_t in_off_ = 0;//consume的字节数
	std::string out_;//发缓冲区
	size_t out_off_ = 0;//已经发送的字节数

	bool eof_ = false;
	bool eof_notified_ = false;
	bool closing_ = false;
	bool dead_ = false;
	int last_err_ = 0;
};

class event_loop
{
public:
	static constexpr size_t k_send_chunk = 256u * 1024u;//常见的内核缓存
	static constexpr size_t k_read_chunk = 16u * 1024u;
	static constexpr size_t k_max_read_per_round = 1024u * 1024u;
	static constexpr size_t k_max_accept_per_round = 64;

	using open_fn = std::function<void(connection&)>;//新连接建立
	using msg_fn = std::function<void(connection&, const char*, size_t) >;//收到数据
	using eof_fn = std::function<void(connection&)>;//对端关闭发送
	using close_fn = std::function<void(connection&)>;//彻底关闭

	event_loop() = default;
	~event_loop()
	{
		while (!conns_.empty()) { close_conn(conns_.begin()->second); }
		reap();
		listener_.close();
		close_wakeup();
		pl_.clear();
	}
	event_loop(const event_loop&) = delete;
	event_loop& operator=(const event_loop&) = delete;

	void on_open(open_fn f) { h_open_ = std::move(f); }
	void on_message(msg_fn f) { h_msg_ = std::move(f); }
	void on_eof(eof_fn f) { h_eof_ = std::move(f); }
	void on_close(close_fn f) { h_close_ = std::move(f); }

	bool listen_on(uint16_t port, int backlog = 64)
	{
		if (listener_.valid())//先确认状态
		{
			pl_.del(listener_.native());//必须要先删 不然系统回收资源后pl_里面还存旧数据
			listener_.close();
		}

		tcp_socket l = tcp_socket::listen_on(port, backlog);//新的监听
		if (!l.valid())
		{
			last_err_ = l.last_err();
			return false;
		}

		listener_ = std::move(l);//替换
		listen_port_ = listener_.local_port();

		if (!pl_.add(listener_.native(), poller::k_read, nullptr))
		{
			last_err_ = WSAEINVAL;
			listener_.close();
			return false;
		}
		return true;
	}
	uint16_t listen_port()const { return listen_port_; }
	bool listening()const { return listener_.valid(); }

	int run_once(int timeout_ms)
	{
		//确保计时器的时间符合timer.h里面的要求
		// poll 最多睡到"最近一个到期的定时器"为止：空闲淘汰和请求接收期限都要照顾到。
		// （两边各维护自己的 deadline，取最近的。少了任何一个，对应的防护就会迟到。）
		int wait_ms = timeout_ms;
		{
			uint64_t next = timer::k_never;
			if (idle_timeout_ms_ > 0)
			{
				const uint64_t nd = idle_timers_.next_deadline();
				if (nd < next) { next = nd; }
			}
			if (recv_deadline_ms_ > 0)
			{
				const uint64_t rd = recv_timers_.next_deadline();
				if (rd < next) { next = rd; }
			}
			if (next != timer::k_never)
			{
				const uint64_t now = mono_clock::now_ms();
				const uint64_t d = (next > now) ? (next - now) : 0;
				if (d < static_cast<uint64_t>(wait_ms)) { wait_ms = static_cast<int>(d); }
			}
		}

		const int n = pl_.wait(wait_ms);

		if (n < 0) { last_err_ = pl_.last_err(); }

		if (pl_.stale_count() > 0) { absorb_stale(); }

		if (n > 0)
		{
			for (size_t i = 0; i < pl_.ready_count(); i++)
			{
				const SOCKET fd = pl_.ready_fd(i);
				if (!pl_.has(fd)) { continue; }
				const short re = pl_.revents_of(fd);

				if (listener_.valid() && fd == listener_.native())
				{
					on_listener_ready();
					continue;
				}

				if (wakeup_open_ && fd == wake_rd_.native())
				{
					drain_wakeup();//把信号读掉，不然下一轮 poll 立刻又返回
					continue;
				}

				connection* c = find(fd);
				if (c == nullptr || c->dead_) { continue; }

				if (poller::is_readable(re)) { on_readable(c); }
				if (!c->dead_ && (c->pending() > 0 || c->closing_)) { drive_write(c); }
			}
		}
		run_pending();
		sweep_recv();
		sweep_idle();
		reap();
		return n;
	}
	void run(int timeout_ms = 1000)
	{
		running_ = true;
		while (running_)
		{
			if (pl_.size() == 0) { break; }
			run_once(timeout_ms);
		}
		running_ = false;
	}
	void stop() { running_ = false; }
	bool running()const { return running_; }

	size_t conn_count()const { return conns_.size(); }
	connection* find(SOCKET fd)const
	{
		const auto it = conns_.find(fd);
		return(it == conns_.end()) ? nullptr : it->second;
	}

	connection* by_id(uint64_t id)const
	{
		for (const auto& kv : conns_)
		{
			if (kv.second != nullptr && kv.second->id() == id) { return kv.second; }
		}
		return nullptr;
	}
	std::string conn_list_text()
	{
		std::string s;
		for (const auto& kv : conns_)
		{
			s += "#" + std::to_string(kv.second->id()) + "(" + kv.second->peer() + ")";
		}
		return s;
	}
	poller& poll() { return pl_; }
	int last_err()const { return last_err_; }

	bool open_wakeup()
	{
		if (wakeup_open_) { return true; }
		ensure_wsa();

		tcp_socket l = tcp_socket::listen_on(0, 8);//随机端口
		if (!l.valid()) { last_err_ = l.last_err(); return false; }

		tcp_socket w = tcp_socket::create();
		if (!w.valid()) { last_err_ = w.last_err(); l.close(); return false; }

		if (!w.connect_to("127.0.0.1", l.local_port()))
		{
			last_err_ = w.last_err(); l.close(); return false;
		}

		// listener 是非阻塞的，accept 可能一下拿不到（本机回环正常一次就成）。
		// 重试几次，连接建立了就能拿到。
		tcp_socket r;
		for (int i = 0; i < 200; i++)
		{
			r = l.accept_peer();
			if (r.valid()) { break; }
			::Sleep(1);
		}
		l.close();
		if (!r.valid()) { last_err_ = r.last_err(); w.close(); return false; }

		w.set_nonblocking(true);//写端非阻塞：缓冲满时只是"写不进去"，绝不卡住调用线程
		wake_rd_ = std::move(r);
		wake_wr_ = std::move(w);

		if (!pl_.add(wake_rd_.native(), poller::k_read, nullptr))
		{
			last_err_ = WSAEINVAL;
			wake_rd_.close();
			wake_wr_.close();
			return false;
		}
		wakeup_open_ = true;
		return true;
	}
	void close_wakeup()
	{
		if (!wakeup_open_) { return; }
		wakeup_open_ = false;
		if (pl_.has(wake_rd_.native())) { pl_.del(wake_rd_.native()); }
		wake_rd_.close();
		wake_wr_.close();
	}
	bool wakeup_open()const { return wakeup_open_; }

	// 投一个任务到 poll 线程执行。任何线程都能调。
	// 返回 false = 没任务 / 唤醒管道没开（需先 open_wakeup）。
	bool post(std::function<void()> fn)
	{
		if (!fn) { return false; }
		{
			std::lock_guard<std::mutex> lk(wake_mu_);
			if (!wakeup_open_) { return false; }
			jobs_.push_back(std::move(fn));
			posted_++;
		}
		const char b = 'w';//内容无所谓，就是个"醒醒"的信号
		wake_wr_.send_some(&b, 1);//非阻塞；失败也无所谓（能失败说明对端已经可读了）
		return true;
	}

	// poll 线程执行积压的任务，返回执行了几条。run_once 内部会自动调。
	size_t run_pending()
	{
		std::vector<std::function<void()>> batch;
		{
			std::lock_guard<std::mutex> lk(wake_mu_);
			batch.swap(jobs_);//先换出来：任务里再 post 的会进下一轮，不会无限递归
		}
		if (batch.empty()) { return 0; }

		drain_wakeup();//先把信号读干净（否则下一轮 poll 会空转）

		for (size_t i = 0; i < batch.size(); i++)
		{
			if (batch[i]) { batch[i](); }
		}
		posted_ran_ += batch.size();
		return batch.size();
	}
	size_t pending()const
	{
		std::lock_guard<std::mutex> lk(wake_mu_);
		return jobs_.size();
	}
	uint64_t posted()const { return posted_; }
	uint64_t posted_ran()const { return posted_ran_; }

	void close_all()
	{
		while (!conns_.empty()) { close_conn(conns_.begin()->second); }
		reap();
	}

	bool close_on_eof()const { return close_on_eof_; }
	void set_close_on_eof(bool on) { close_on_eof_ = on; }

	void set_idle_timeout(uint64_t ms) { idle_timeout_ms_ = ms; }
	uint64_t idle_timeout()const { return idle_timeout_ms_; }
	uint64_t idle_kicked()const { return idle_kicked_; }//被空闲淘汰掉多少条
	size_t timer_tracked()const { return idle_timers_.tracked(); }
	void set_recv_deadline(uint64_t ms) { recv_deadline_ms_ = ms; }
	uint64_t recv_deadline()const { return recv_deadline_ms_; }
	uint64_t slow_kicked()const { return slow_kicked_; }//被接收期限关掉多少条
	size_t recv_tracked()const { return recv_timers_.tracked(); }

	void note_recv(connection* c, bool in_progress)
	{
		if (recv_deadline_ms_ == 0) { return; }
		if (c == nullptr || c->dead_) { return; }

		const uint64_t fd = static_cast<uint64_t>(c->sock_.native());
		if (fd == static_cast<uint64_t>(INVALID_SOCKET)) { return; }

		if (in_progress)
		{
			if (!recv_timers_.has(fd))
			{
				recv_timers_.push(fd, mono_clock::now_ms() + recv_deadline_ms_);
			}
			return;
		}
		if (!recv_timers_.empty()) { recv_timers_.cancel(fd); }
	}

	void set_max_conns(size_t n) { max_conns_ = n; }
	size_t max_conns()const { return max_conns_; }
	uint64_t conn_rejected()const { return conn_rejected_; }//因为超上限被拒掉多少条

	void request_close(connection* c)//优雅关
	{
		if (c == nullptr || c->dead_ || c->closing_) { return; }
		c->closing_ = true;

		if (c->pending() == 0)
		{
			close_conn(c);
			return;
		}
		update_events(c);
	}
	void request_abort(connection* c)
	{
		close_conn(c);
	}
	void update_events(connection* c)
	{
		if (c == nullptr || c->dead_) { return; }

		const SOCKET fd = c->sock_.native();
		if (fd == INVALID_SOCKET || !pl_.has(fd)) { return; }

		short ev = poller::k_read;
		if (c->pending() > 0) { ev = static_cast<short>(ev | poller::k_write); }
		pl_.mod(fd, ev);
	}

private:
	//把唤醒管道上的字节读干净（不读光，poll 会一直认为可读 ⇒ 空转）
	void drain_wakeup()
	{
		if (!wakeup_open_) { return; }
		char buf[256];
		for (;;)
		{
			const io_result r = wake_rd_.recv_some(buf, static_cast<int>(sizeof(buf)));
			if (r.st == io_status::ok) { continue; }
			break;//would_block / peer_closed / error 都停
		}
	}
	void on_listener_ready()
	{
		for (size_t i = 0; i < k_max_accept_per_round; i++)//防止超时
		{
			int err = 0;
			tcp_socket s = listener_.accept_peer(nullptr, &err);
			if (!s.valid())
			{
				if (err != WSAEWOULDBLOCK)//发送端关闭
				{
					last_err_ = err;
				}
				return;
			}

			const SOCKET fd = s.native();

			if (max_conns_ > 0 && conns_.size() >= max_conns_)
			{
				s.close();
				conn_rejected_++;
				continue;
			}

			connection* c = new connection(std::move(s), next_id_++, this);

			if (!pl_.add(fd, poller::k_read, c))
			{
				delete c;
				continue;
			}
			conns_[fd] = c;
			touch(fd);
			if (h_open_) { h_open_(*c); }
		}
	}
	void on_readable(connection* c)
	{
		touch(c->sock_.native());
		char buf[8192];
		size_t got = 0;
		//循环读取
		for (;;)
		{
			const io_result r = c->sock_.recv_some(buf, static_cast<int>(sizeof(buf)));
			if (r.st == io_status::ok)
			{
				c->in_.append(buf, static_cast<size_t>(r.bytes));
				got += static_cast<size_t>(r.bytes);
				if (got >= k_max_read_per_round) { break; }
				continue;
			}
			if (r.st == io_status::would_block) { break; }
			if (r.st == io_status::peer_closed)
			{
				c->eof_ = true;
				break;
			}
			c->last_err_ = r.err;
			c->eof_ = true;
			break;
		}

		if (!c->dead_ && h_msg_ && c->size() > 0)
		{
			h_msg_(*c, c->data(), c->size());
		}
		if (c->dead_) { return; }
		if (c->eof_ && !c->eof_notified_)
		{
			c->eof_notified_ = true;
			if (h_eof_) { h_eof_(*c); }
		}
		if (c->dead_) { return; }//避免关闭了链接

		if (c->eof_ && close_on_eof_)
		{
			request_close(c);
			return;
		}
		if (c->eof_)
		{
			update_events(c);//用户处理
		}
	}
	void drive_write(connection* c)
	{
		while (c->pending() > 0)
		{
			const io_result r = c->flush_some();
			if (r.st == io_status::ok)
			{
				if (r.bytes == 0) { break; }
				continue;
			}
			if (r.st == io_status::would_block) { break; }
			c->last_err_ = r.err;
			request_abort(c);
			return;
		}
		if (c->dead_) { return; }
		if (c->pending() == 0 && c->closing_) { close_conn(c); return; }
		update_events(c);
	}
	void close_conn(connection* c)
	{
		if (c == nullptr || c->dead_) { return; }
		c->dead_ = true;

		const SOCKET fd = c->sock_.native();
		if (fd != INVALID_SOCKET)
		{
			pl_.del(fd);//现在主要也是最重要的表里删除
		}
		c->sock_.close();
		conns_.erase(fd);
		idle_timers_.cancel(static_cast<uint64_t>(fd));
		recv_timers_.cancel(static_cast<uint64_t>(fd));
		zombies_.push_back(c);
	}
	void touch(uint64_t id)
	{
		if (idle_timeout_ms_ == 0) { return; }
		if (id == static_cast<uint64_t>(INVALID_SOCKET)) { return; }
		idle_timers_.push(id, mono_clock::now_ms() + idle_timeout_ms_);
	}
	void sweep_recv()
	{
		if (recv_deadline_ms_ == 0) { return; }

		recv_expired_.clear();
		recv_timers_.pop_expired(mono_clock::now_ms(), recv_expired_);

		for (size_t i = 0; i < recv_expired_.size(); i++)
		{
			connection* c = find(static_cast<SOCKET>(recv_expired_[i]));
			if (c == nullptr) { continue; }
			close_conn(c);
			slow_kicked_++;
		}
	}
	void sweep_idle()
	{
		if (idle_timeout_ms_ == 0) { return; }

		expired_.clear();
		idle_timers_.pop_expired(mono_clock::now_ms(), expired_);

		for (size_t i = 0; i < expired_.size(); i++)
		{
			connection* c = find(static_cast<SOCKET>(expired_[i]));
			if (c == nullptr) { continue; }
			close_conn(c);
			idle_kicked_++;
		}
	}
	void absorb_stale()
	{
		for (size_t i = 0; i < pl_.stale_count(); i++)
		{
			const SOCKET fd = pl_.stale_fd(i);
			connection* c = find(fd);
			if (c != nullptr) { close_conn(c); }
		}
		pl_.drop_stale();
	}
	void reap()
	{
		if (zombies_.empty()) { return; }

		std::vector<connection*>z;
		z.swap(zombies_);

		for (size_t i = 0; i < z.size(); i++)
		{
			if (h_close_) { h_close_(*z[i]); }//通知用户
			delete z[i];
		}
	}

	poller pl_;//多路复用
	tcp_socket listener_;//建立新连接
	uint16_t listen_port_ = 0;//端口号
	std::unordered_map<SOCKET, connection*>conns_;//通过连接找connection
	std::vector<connection*>zombies_;//延迟销毁已关闭但尚未真正删除的连接对象

	open_fn h_open_;
	msg_fn h_msg_;
	eof_fn h_eof_;
	close_fn h_close_;

	uint64_t next_id_ = 1;
	bool running_ = false;
	bool close_on_eof_ = true;
	int last_err_ = 0;

	tcp_socket wake_rd_;//被 poll 的一端（只管"可读"这个信号）
	tcp_socket wake_wr_;//写的一端（任何线程 post 时往这里写 1 字节）
	mutable std::mutex wake_mu_;//保护 jobs_ / wakeup_open_
	std::vector<std::function<void()>> jobs_;
	bool wakeup_open_ = false;
	uint64_t posted_ = 0;
	uint64_t posted_ran_ = 0;

	timer idle_timers_;//空闲淘汰用的定时器（纯算法，不认识 socket）
	std::vector<uint64_t> expired_;//sweep 的暂存，复用免得每轮分配
	uint64_t idle_timeout_ms_ = 0;
	uint64_t idle_kicked_ = 0;

	timer recv_timers_;//id 同样是 fd；和 idle_timers_ 各存各的，互不影响
	std::vector<uint64_t> recv_expired_;//sweep_recv 的暂存
	uint64_t recv_deadline_ms_ = 0;
	uint64_t slow_kicked_ = 0;

	size_t max_conns_ = 0;
	uint64_t conn_rejected_ = 0;
};

inline connection::connection(tcp_socket s, uint64_t id, event_loop* loop) :sock_(std::move(s)), id_(id), loop_(loop)
{
	peer_ = sock_.peer_text();
}
inline void connection::consume(size_t n)
{
	if (n == 0) { return; }
	if (n >= size())
	{
		in_.clear();
		in_off_ = 0;
		return;
	}
	in_off_ += n;
	if (in_off_ >= 65536 && in_off_ * 2 >= in_.size())//64K
	{
		in_.erase(0, in_off_);//从0删in_off_字节
		in_off_ = 0;
	}
}
inline std::string connection::talk_all()
{
	std::string r(in_.data(), size());
	in_.clear();
	in_off_ = 0;
	return r;
}
inline void connection::send(const char* p, size_t n)
{
	if (dead_ || n == 0) { return; }
	out_.append(p, n);
	if (loop_ != nullptr) { loop_->update_events(this); }//关注fd可写，不然要一直等
}
inline io_result connection::flush_some()
{
	io_result r;
	if (pending() == 0)
	{
		out_.clear();
		out_off_ = 0;
		r.st = io_status::ok;
		r.bytes = 0;
		return r;
	}
	size_t want = pending();
	if (want > event_loop::k_send_chunk) { want = event_loop::k_send_chunk; }
	r = sock_.send_some(out_.data() + out_off_, want);
	if (r.st == io_status::ok)
	{
		out_off_ += static_cast<size_t>(r.bytes);
		if (out_off_ >= out_.size())
		{
			out_.clear();
			out_off_ = 0;
		}
	}
	return r;
}
inline void connection::close()
{
	if (loop_ != nullptr) { loop_->request_close(this); }
}
inline void connection::abort()
{
	if (loop_ != nullptr) { loop_->request_abort(this); }
}