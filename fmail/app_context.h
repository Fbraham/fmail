#pragma once
#include"router.h"
#include"event_loop.h"
#include"store.h"
#include"session.h"
#include"rate_limiter.h"
#include"thread_loop.h"

#include<functional>
#include<cstring>
#include<memory>
#include<utility>

class app_context : public route_ctx
{
public:
	store* db = nullptr;//邮箱数据
	session* sess = nullptr;//登录态
	rate_limiter* limit = nullptr;//限流
	thread_pool* pool = nullptr;//算 PBKDF2 的工人
	event_loop* loop = nullptr;//用来post回poll线程

	const char* ctx_kind() const override { return "app_context"; }
	static app_context* from(route_ctx& base)
	{
		return (std::strcmp(base.ctx_kind(), "app_context") == 0)
			? static_cast<app_context*>(&base) : nullptr;
	}


	template<class Work, class Then>
	bool offload(Work work, Then then)
	{
		if (pool == nullptr || loop == nullptr) { return false; }

		event_loop* lp = loop;
		std::shared_ptr<Work> w = std::make_shared<Work>(std::move(work));
		std::shared_ptr<Then> t = std::make_shared<Then>(std::move(then));

		return pool->submit([lp, w, t]()
			{
				(*w)();
				lp->post([t]() { (*t)(); });
			});
	}
	template<class Work>
	bool offload(Work work)
	{
		if (pool == nullptr) { return false; }
		std::shared_ptr<Work> w = std::make_shared<Work>(std::move(work));
		return pool->submit([w]() { (*w)(); });
	}
};
