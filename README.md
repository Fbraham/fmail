# fmail —— 从零手写的 C++ 邮箱服务器

一个不依赖第三方库、从最底层一点点搭起来的邮件系统：自己写内存分配、自己写网络库、自己写存储引擎，上面再跑一个带 Web 界面的 HTTP 邮箱服务。

> **关于本项目的来历**：这个项目是在 **AI 编程助手的代码引导与协作下完成的**。从最初的 `Slice`、`Arena`、`FixedBuffer`、`Object_pool` 这些基础零件，到 B+ 树、WAL 与崩溃恢复，再到事件驱动的网络层和整套 Web API，开发过程中大量代码是在 AI 的引导、讲解与结对编写下逐步搭起来的。这是一次「从零手写、把底层原理真正过一遍」的实践。

项目定位是**底层练兵**：不用现成的数据库或网络框架替代，追求可读性与正确性，而不是堆砌炫技式的优化。

---

## 分层架构

代码按「自底向上」的顺序组织，每一层都建立在前一层之上：

| 层次 | 主要文件 | 做了什么 |
|------|----------|----------|
| 基础组件 | `Slice.h`、`Arena.h`、`FixedBuffer.h`、`Object_pool.h`、`logger.h` | 字符串视图、 arena 内存分配、定长缓冲、对象池、生产者/消费者异步日志 |
| 存储引擎 | `page.h`、`file_io.h`、`record.h`、`buffer_pool.h`、`btree.h`、`wal.h`、`transaction.h`、`database.h` | 4096 字节定长页、文件读写、CLOCK 页面缓存、**B+ 树索引**、**WAL 预写日志 + 事务影子表 + 崩溃恢复** |
| 网络层 | `win_header.h`、`net_common.h`、`socket.h`、`poller.h`、`event_loop.h`、`thread_loop.h`、`timer.h`、`http_parser.h`、`router.h`、`http_server.h` | 基于 Windows IOCP 的事件循环、HTTP 解析与路由、请求时限与连接管理、工作线程池 |
| 应用层 | `store.h`、`mail_app.h`、`session.h`、`rate_limiter.h`、`password_hash.h`、`sanitizer.h`、`app_context.h`、`web_pages.h` | 邮箱业务（账号、邮件、附件、搜索）、会话与限流、PBKDF2 密码、输入清洗、内置前端页面 |

存储层的一句话概括：**先写日志，再改数据**（`wal.h`），配合事务影子表与检查点，保证已提交的邮件在异常退出后不丢。

---

## 核心特性

- **自研存储引擎**：定长页 + 页头校验（FNV-1a），B+ 树索引，CLOCK 页面淘汰，不使用 SQLite 等现成库。
- **事务与崩溃恢复**：WAL 记录 `begin / commit / abort / page_update / checkpoint`，事务用影子表延迟更新，启动时按日志重做。
- **事件驱动网络**：IOCP 完成端口 + 单线程事件循环，配合工作线程池处理密码哈希等耗时任务。
- **完整邮箱业务**：注册、登录、收发信、收件箱/发件箱、邮件详情、未读/已读/删除、全文搜索、附件分片上传与下载。
- **凭据安全**：密码用 PBKDF2-HMAC-SHA256、21 万次迭代、16 字节随机盐存储；输入做清洗与长度限制。
- **服务治理**：连接数与请求体大小限制、请求接收时限、频率限制、访问日志开关、Ctrl+C 优雅退出并做 checkpoint。

## HTTP API

```
POST /api/register          注册
POST /api/login             登录
GET  /api/inbox             收件箱列表
POST /api/send              发信
GET  /api/mail/:id          邮件详情
POST /api/attach/new        上传附件（建槽）
POST /api/attach/put        上传附件（收一片，边收边写）
POST /api/attach/seal       上传附件（收尾）
GET  /api/attach/:mid/:idx  下载附件
GET  /api/search            搜索
```

另外还有 `/api/me`、`/api/unread`、`/api/read`、`/api/delete`、`/api/logout` 等接口。

---

## 编译与运行

环境：**Windows + Visual Studio（MSVC，x64）**。项目依赖 Windows 原生 API（IOCP、BCrypt），暂不支持 Linux/macOS。

1. 用 Visual Studio 打开 `fmail.sln`。
2. 选择 `x64` 配置，编译 `fmail` 项目。
3. 运行生成的 `fmail.exe`，浏览器访问 <http://127.0.0.1:8080/>。

命令行选项（直接跟在 exe 后面）：

```
--port N          监听端口（默认 8080，0 = 系统分配）
--data PATH       数据文件（默认 fmail.db）
--wal PATH        预写日志（默认 fmail.wal）
--fresh           从空库开始（会丢掉旧数据）
--workers N       算哈希的工人线程数（默认 4）
--max-conns N     最多同时接受多少条连接（默认 1024，0 = 不限）
--req-deadline N  一条请求收完的总时限毫秒数（默认 15000，0 = 不启用）
--auto-ckpt N     日志涨到 N MB 就回收一次（默认 64，0 = 关掉）
--log             打印访问日志
-h, --help        显示帮助
```

按 `Ctrl+C` 退出时会做一次 checkpoint，已提交的邮件不会丢。

---

## 说明

这是一个学习与练手性质的项目，接口和内部实现都还在演进中；代码里的中文注释会解释「为什么这么写」，方便回看设计取舍。
