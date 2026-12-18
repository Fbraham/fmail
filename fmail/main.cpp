//http://127.0.0.1:8080/ 
#include"mail_app.h"

#include<csignal>
#include<cstdio>
#include<cstdlib>
#include<cstring>
#include<string>

namespace
{
	//Ctrl+C的处理器 只置一个标志
	volatile std::sig_atomic_t g_stop = 0;
	void on_sigint(int) { g_stop = 1; }

	void print_usage()
	{
		std::printf(
			"fmail —— 阶段5 邮箱服务器\n"
			"\n"
			"用法：fmail [选项]\n"
			"  --port N       监听端口（默认 8080，0 = 系统分配）\n"
			"  --data PATH    数据文件（默认 fmail.db）\n"
			"  --wal PATH     预写日志（默认 fmail.wal）\n"
			"  --fresh        从空库开始（会丢掉旧数据）\n"
			"  --workers N    算哈希的工人线程数（默认 4）\n"
			"  --max-conns N  最多同时接受多少条连接（默认 1024，0 = 不限）\n"
			"  --req-deadline N  一条请求收完的总时限毫秒数（默认 15000，0 = 不启用）\n"
			"  --auto-ckpt N  日志涨到 N MB 就回收一次（默认 64，0 = 关掉）\n"
			"  --log          打印访问日志\n"
			"  -h, --help     显示帮助\n");
	}

	//严格解析正整数
	bool parse_u64(const char* s, uint64_t& out)
	{
		if (s == nullptr || *s == '\0') { return false; }
		uint64_t v = 0;
		for (const char* p = s; *p != '\0'; p++)
		{
			if (*p < '0' || *p > '9') { return false; }
			if (v > (static_cast<uint64_t>(-1) - static_cast<uint64_t>(*p - '0')) / 10) { return false; }
			v = v * 10 + static_cast<uint64_t>(*p - '0');
		}
		out = v;
		return true;
	}
}

int main(int argc, char** argv)
{
	SetConsoleOutputCP(CP_UTF8);

	mail_app::options o;

	for (int i = 1; i < argc; i++)
	{
		const std::string a = argv[i];

		//先确认后面真有值，再取
		if (a == "--port" || a == "--data" || a == "--wal" || a == "--workers"
			|| a == "--max-conns" || a == "--req-deadline" || a == "--auto-ckpt")
		{
			if (i + 1 >= argc)
			{
				std::fprintf(stderr, "[fmail] %s 后面要跟一个值\n", a.c_str());
				return 2;
			}
			const char* v = argv[++i];

			if (a == "--data") { o.data_path = v; }
			else if (a == "--wal") { o.wal_path = v; }
			else
			{
				uint64_t n = 0;
				if (!parse_u64(v, n))
				{
					std::fprintf(stderr, "[fmail] %s 的值不是数字：%s\n", a.c_str(), v);
					return 2;
				}
				if (a == "--port")
				{
					if (n > 65535)
					{
						std::fprintf(stderr, "[fmail] 端口要在 0~65535 之间\n");
						return 2;
					}
					o.port = static_cast<uint16_t>(n);
				}
				else if (a == "--workers")
				{
					if (n == 0 || n > 64)
					{
						std::fprintf(stderr, "[fmail] --workers 要在 1~64 之间\n");
						return 2;
					}
					o.workers = static_cast<size_t>(n);
				}
				else if (a == "--max-conns")
				{
					if (n > 1000000)
					{
						std::fprintf(stderr, "[fmail] --max-conns 太大了（上限 1000000）\n");
						return 2;
					}
					o.max_conns = static_cast<size_t>(n);
				}
				else if (a == "--auto-ckpt")
				{
					if (n > 4096)
					{
						std::fprintf(stderr, "[fmail] --auto-ckpt 太大了（上限 4096 MB）\n");
						return 2;
					}
					o.auto_checkpoint_bytes = static_cast<size_t>(n) * 1024u * 1024u;
				}
				else//--req-deadline
				{
					o.request_deadline_ms = n;
				}
			}
			continue;
		}

		if (a == "--fresh") { o.fresh = true; continue; }
		if (a == "--log") { o.log_requests = true; continue; }
		if (a == "-h" || a == "--help") { print_usage(); return 0; }

		std::fprintf(stderr, "[fmail] 不认识的参数：%s\n", a.c_str());
		print_usage();
		return 2;
	}

	//  先装信号处理：万一启动很久，Ctrl+C 也能停得下来
	std::signal(SIGINT, on_sigint);
	std::signal(SIGTERM, on_sigint);

	mail_app app;
	if (!app.start(o))
	{
		std::fprintf(stderr, "[fmail] 启动失败：%s\n", app.last_err().c_str());
		return 1;
	}

	std::printf("[fmail] 起来了。\n");
	std::printf("[fmail]   数据文件 : %s\n", o.data_path.c_str());
	std::printf("[fmail]   预写日志 : %s\n", o.wal_path.c_str());
	std::printf("[fmail]   工人线程 : %zu\n", o.workers);
	std::printf("[fmail]   连接上限 : %zu（0 = 不限）\n", o.max_conns);
	std::printf("[fmail]   请求接收时限 : %llu ms（0 = 不限）\n",
		static_cast<unsigned long long>(o.request_deadline_ms));
	std::printf("[fmail]   自动检查点 : %zu MB（0 = 关，日志不再自动回收）\n",
		o.auto_checkpoint_bytes / (1024u * 1024u));
	if (o.fresh) { std::printf("[fmail]    --fresh：这次的库是从空开始的\n"); }
	std::printf("[fmail]   请在浏览器打开： http://127.0.0.1:%u/\n", static_cast<unsigned>(app.port()));
	std::printf("[fmail]   按 Ctrl+C 退出（退出前会做一次 checkpoint，已提交的邮件不会丢）\n");
	std::fflush(stdout);

	while (g_stop == 0)
	{
		if (!app.run_once(200)) { break; }//服务器没了就退出来
	}

	std::printf("\n[fmail] 收到退出信号，正在关库……\n");
	std::fflush(stdout);

	app.close();

	std::printf("[fmail] 已安全退出。\n");
	return 0;
}
