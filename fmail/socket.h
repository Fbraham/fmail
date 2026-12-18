#pragma once
#include"win_header.h"
#include"net_common.h"

#include<cstdint>
#include<string>
#include<climits>

//revc返回三个值但是对于<0的时候有两个意思 没数据 真出错
enum class io_status
{
	ok = 0,
	would_block,
	peer_closed,
	error
};

struct io_result
{
	io_status st = io_status::error;
	int bytes = 0;//OK有意义
	int err = 0;//ERROE有意义
};

//一个fd一个主人
class tcp_socket
{
public:
	static constexpr SOCKET k_invalid = INVALID_SOCKET;

	tcp_socket() = default;
	explicit tcp_socket(SOCKET fd) :fd_(fd) {}

	~tcp_socket() { close(); }
	tcp_socket(const tcp_socket&) = delete;
	tcp_socket& operator=(const tcp_socket&) = delete;
	tcp_socket(tcp_socket&& o)noexcept :fd_(o.fd_), last_err_(o.last_err_)
	{
		o.fd_ = k_invalid;
	}
	tcp_socket& operator=(tcp_socket&& o)noexcept
	{
		if (this != &o)
		{
			close();
			fd_ = o.fd_;
			last_err_ = o.last_err_;
			o.fd_ = k_invalid;
		}
		return *this;
	}

	bool valid()const { return fd_ != k_invalid; }
	SOCKET native()const { return fd_; }
	int last_err()const { return last_err_; }
	std::string last_err_text()const { return error_text(last_err_); }
	SOCKET release()
	{
		const SOCKET fd = fd_;
		fd_ = k_invalid;
		return fd;
	}

	void close()
	{
		if (fd_ != k_invalid)
		{
			::closesocket(fd_);
			fd_ = k_invalid;
		}
	}

	//只关发送方 接收方还开着
	bool shutdown_send() { return fd_ != k_invalid && ::shutdown(fd_, SD_SEND) == 0; }
	bool shutdown_both() { return fd_ != k_invalid && ::shutdown(fd_, SD_BOTH) == 0; }

	bool set_nonblocking(bool on = true)
	{
		if (fd_ == k_invalid) { return false; }
		u_long mode = on ? 1u : 0u;
		if (::ioctlsocket(fd_, FIONBIO, &mode) != 0)
		{
			last_err_ = net_last_error();
			return false;
		}
		return true;
	}

	bool set_reuseaddr(bool on = true) { return set_int_opt(SOL_SOCKET, SO_REUSEADDR, on ? 1 : 0); }
	bool set_exclusive_addr(bool on = true) { return set_int_opt(SOL_SOCKET, SO_EXCLUSIVEADDRUSE, on ? 1 : 0); }
	bool set_keepalive(bool on = true) { return set_int_opt(SOL_SOCKET, SO_KEEPALIVE, on ? 1 : 0); }
	bool set_nodelay(bool on = true) { return set_int_opt(IPPROTO_TCP, TCP_NODELAY, on ? 1 : 0); }
	bool set_send_buf(int byte) { return set_int_opt(SOL_SOCKET, SO_SNDBUF, byte); }
	bool set_recv_buf(int byte) { return set_int_opt(SOL_SOCKET, SO_RCVBUF, byte); }

	bool get_int_opt(int level, int name, int& out)const
	{
		if (fd_ == k_invalid) { return false; }
		int v = 0;
		int len = static_cast<int>(sizeof(v));
		if (::getsockopt(fd_, level, name, reinterpret_cast<char*>(&v), &len) != 0)
		{
			return false;
		}
		out = v;
		return true;
	}

	static tcp_socket listen_on(uint16_t port, int backlog = 64)
	{
		ensure_wsa();

		tcp_socket s;
		s.fd_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (s.fd_ == k_invalid)
		{
			s.last_err_ = net_last_error();
			return s;
		}
		s.set_exclusive_addr(true);
		s.set_nodelay(true);
		//IPV4结构体
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_ANY);
		a.sin_port = htons(port);

		if (::bind(s.fd_, reinterpret_cast<sockaddr*>(&a), static_cast<int>(sizeof(a))) != 0)
		{
			s.last_err_ = net_last_error();
			s.close();
			return s;
		}
		if (::listen(s.fd_, backlog) != 0)
		{
			s.last_err_ = net_last_error();
			s.close();
			return s;
		}
		if (!s.set_nonblocking(true))
		{
			s.close();
			return s;
		}
		return s;
	}

	static tcp_socket create()
	{
		ensure_wsa();
		tcp_socket s;
		s.fd_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (s.fd_ == k_invalid)
		{
			s.last_err_ = net_last_error();
		}
		return s;
	}
	//阻塞式连接
	//主动连接 作为客户端
	bool connect_to(const char* host, uint16_t port)
	{
		ensure_wsa();
		close();

		//构造地址
		addrinfo hints{};
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_STREAM;
		hints.ai_protocol = IPPROTO_TCP;

		addrinfo* res = nullptr;
		std::string svc = std::to_string(static_cast<unsigned>(port));
		const int gai = ::getaddrinfo(host, svc.c_str(), &hints, &res);
		if (gai != 0)
		{
			last_err_ = gai;
			return false;
		}

		bool ok = false;
		//遍历地址尝试连接
		for (addrinfo* p = res; p != nullptr; p = p->ai_next)
		{
			const SOCKET fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
			if (fd == k_invalid) { continue; }
			if (::connect(fd, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0)
			{
				fd_ = fd;
				ok = true;
				break;
			}
			last_err_ = net_last_error();
			::closesocket(fd);
		}
		::freeaddrinfo(res);
		if (!ok) { return false; }
		set_nodelay(true);
		return true;
	}
	//被动等别人连接 服务端
	//前面已经有socket连接了 但是需要返回一个新的作为连接
	tcp_socket accept_peer(std::string* peer_out = nullptr, int* err_out = nullptr)
	{
		tcp_socket fresh;
		if (fd_ == k_invalid)
		{
			fresh.last_err_ = WSAENOTSOCK;
			if (err_out != nullptr) { *err_out = fresh.last_err_; }
			return fresh;
		}
		sockaddr_in a{};
		int len = static_cast<int>(sizeof(a));
		const SOCKET c = ::accept(fd_, reinterpret_cast<sockaddr*>(&a), &len);
		if (c == k_invalid)
		{
			fresh.last_err_ = net_last_error();
			if (err_out != nullptr) { *err_out = fresh.last_err_; }
			return fresh;
		}

		fresh.fd_ = c;
		fresh.set_nonblocking(true);
		fresh.set_nodelay(true);

		if (peer_out != nullptr) { *peer_out = address_text(a); }
		if (err_out != nullptr) { *err_out = 0; }
		return fresh;
	}

	//地址
	std::string peer_text()const//对端地址
	{
		sockaddr_in a{};
		int len = static_cast<int>(sizeof(a));
		if (fd_ == k_invalid) { return std::string(); }
		if (::getpeername(fd_, reinterpret_cast<sockaddr*>(&a), &len) != 0) { return std::string(); }
		return address_text(a);
	}
	std::string local_text()const//本端地址
	{
		sockaddr_in a{};
		int len = static_cast<int>(sizeof(a));
		if (fd_ == k_invalid) { return std::string(); }
		if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&a), &len) != 0) { return std::string(); }
		return address_text(a);
	}
	uint16_t local_port()const//本端端口
	{
		sockaddr_in a{};
		int len = static_cast<int>(sizeof(a));
		if (fd_ == k_invalid) { return 0; }
		if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&a), &len) != 0) { return 0; }
		return ntohs(a.sin_port);//ntohs network to host short转为主机字节序
	}

	io_result recv_some(char* buf, int len)//收
	{
		io_result r;
		if (fd_ == k_invalid)
		{
			r.st = io_status::error;
			r.err = WSAENOTSOCK;
			return r;
		}
		const int n = ::recv(fd_, buf, len, 0);
		if (n > 0)
		{
			r.st = io_status::ok;
			r.bytes = n;
			return r;
		}
		if (n == 0)
		{
			r.st = io_status::peer_closed;
			return r;
		}
		r.err = net_last_error();
		r.st = is_would_block(r.err) ? io_status::would_block : io_status::error;
		return r;
	}
	io_result send_some(const char* buf, size_t len)//发
	{
		io_result r;
		if (fd_ == k_invalid)
		{
			r.st = io_status::error;
			r.err = WSAENOTSOCK;
			return r;
		}
		if (len == 0)
		{
			r.st = io_status::ok;
			r.bytes = 0;
			return r;
		}
		const int want = (len > static_cast<size_t>(INT_MAX)) ? INT_MAX : static_cast<int>(len);
		const int n = ::send(fd_, buf, want, 0);
		if (n >= 0)
		{
			r.st = io_status::ok;
			r.bytes = n;
			return r;
		}
		r.err = net_last_error();
		r.st = is_would_block(r.err) ? io_status::would_block : io_status::error;
		return r;
	}
private:
	bool set_int_opt(int level, int name, int value)
	{
		if (fd_ == k_invalid) { return false; }
		if (::setsockopt(fd_, level, name, reinterpret_cast<const char*>(&value), static_cast<int>(sizeof(value))) != 0)
		{
			last_err_ = net_last_error();
			return false;
		}
		return true;
	}
	static std::string address_text(const sockaddr_in& a)
	{
		char host[64] = { 0 };
		char serv[16] = { 0 };
		const int rc = ::getnameinfo(reinterpret_cast<const sockaddr*>(&a), static_cast<int>(sizeof(a)), host, static_cast<DWORD>(sizeof(host)),
			serv, static_cast<DWORD>(sizeof(serv)), NI_NUMERICHOST | NI_NUMERICSERV);
		if (rc != 0)
		{
			return std::string();
		}
		return std::string(host) + ":" + serv;
	}
	SOCKET fd_ = k_invalid;
	int last_err_ = 0;
};