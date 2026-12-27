#include "pch.h"
#include "StockFetchThread.h"
#include "DataManager.h"
#include "Common.h"
#include "Stock.h"
#include "StockHttpFetcher.h"
#include "NetFetch.h"
#include "FloatingWnd.h"
#include <afxwin.h>
#include <afxinet.h>
#include <cmath>

// 图表数据类型索引（与 m_chart_last_fetch 数组对应）
// 按间隔从短到长排列，遍历时从前往后即可保证短间隔任务优先
// 日K线不在定时队列中，SetFocusStockId 时获取一次即可
enum ChartType
{
	CHART_IOPV = 0,			// ETF基金IOPV（3秒）
	CHART_TIMELINE,			// 分时图（10秒）
	CHART_MIN5_KLINE,		// 5分钟K线（60秒）
	CHART_MIN30_KLINE,		// 30分钟K线（600秒）
	CHART_COUNT
};

CStockFetchThread& CStockFetchThread::Instance()
{
	// 常驻单例，故意不参与 CRT 静态析构：
	// 函数内 static 的构造晚于 Stock::m_instance / CDataManager::m_instance，
	// 会先于它们析构，在 DLL 卸载阶段触发 Stop() 并造成析构顺序倒置与重复 Stop。
	// 线程由 Stock::~Stock() 显式调用 Stop() 统一收尾。
	static CStockFetchThread* instance = new CStockFetchThread;
	return *instance;
}

CStockFetchThread::CStockFetchThread()
{
}

CStockFetchThread::~CStockFetchThread()
{
	// 不在此处调用 Stop()：析构发生在 CRT/DLL 卸载阶段，此时已不适合等待或销毁线程
}

void CStockFetchThread::Start()
{
	std::lock_guard<std::mutex> stopLock(m_stop_mutex);
	if (m_started.load())
	{
		CCommon::WriteLog(L"[FetchThread] 已启动过，跳过", g_data.m_log_path.c_str());
		return;
	}

	AFX_MANAGE_STATE(AfxGetStaticModuleState());

	m_log_path = g_data.m_log_path;
	m_stopping = false;
	m_chart_exited = false;
	m_realtime_exited = false;
	CNetFetch::SetAbort(false);

	// 保持 MFC 默认的 m_bAutoDelete=TRUE：CWinThread 对象与线程句柄由 MFC 在工作线程
	// 真正结束时自行释放，Stop() 在 DLL 卸载阶段绝不能触碰它们。
	// 先以挂起状态创建两个线程，全部成功后再一并启动，避免只启动一半。
	CWinThread* pThread = AfxBeginThread(KLineDataThreadProc, this, THREAD_PRIORITY_NORMAL, 0, CREATE_SUSPENDED);
	if (pThread == nullptr)
		return;

	CWinThread* pRtThread = AfxBeginThread(RealtimeThreadProc, this, THREAD_PRIORITY_NORMAL, 0, CREATE_SUSPENDED);
	if (pRtThread == nullptr)
	{
		m_stopping = true;
		ResumeThread(pThread->m_hThread);
		return;
	}

	m_started = true;

	ResumeThread(pThread->m_hThread);
	ResumeThread(pRtThread->m_hThread);
}

void CStockFetchThread::Stop()
{
	std::lock_guard<std::mutex> stopLock(m_stop_mutex);
	if (!m_started.exchange(false))
		return;

	m_stopping = true;
	// 通知正在执行的 WinINet 请求尽快放弃，避免退出时长时间卡在 HTTP 上
	CNetFetch::SetAbort(true);

	// 唤醒图表线程
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_has_task = false;
		m_task = nullptr;
		m_background_tasks.clear();
	}
	m_cv.notify_all();

	// 唤醒实时行情线程：必须在持锁状态下通知，否则可能发生在线程检查 m_stopping
	// 之后、进入 wait_for 之前，导致唤醒丢失、线程睡到下一个定时周期
	{
		std::lock_guard<std::mutex> lock(m_realtime_mutex);
		m_realtime_cv.notify_all();
	}

	// 关键：绝不能在此 WaitForSingleObject / WaitForMultipleObjects 等待线程句柄结束。
	// Stop() 由 Stock 全局对象析构调用，位于 DLL_PROCESS_DETACH 的加载器锁内；
	// 工作线程从 Run()/RunRealtime() 返回后，CRT 的 _endthreadex 需要同一把加载器锁
	// 来派发 DLL_THREAD_DETACH（以及 MFC 的线程清理），于是形成 ABBA 死锁：
	// 线程已经执行完业务代码（退出标记已置位），句柄却永远不会变为已信号状态。
	// 这里只等待两个线程执行完 Stock.dll 内的代码（退出标记在 Run() 返回前设置），
	// 之后的 MFC/CRT 收尾在加载器锁释放后自然完成；也不 delete CWinThread、
	// 不 CloseHandle、不 TerminateThread，一切交由 MFC 的 m_bAutoDelete 管理。
	DWORD waitStart = GetTickCount();
	while (!m_chart_exited.load() || !m_realtime_exited.load())
	{
		if (GetTickCount() - waitStart >= 2000)
		{
			// 仅在异常超时时记录日志，正常退出保持安静
			char msg[128];
			sprintf_s(msg, "[FetchThread] Stop timeout: chart=%d realtime=%d",
				m_chart_exited.load() ? 1 : 0, m_realtime_exited.load() ? 1 : 0);
			OutputDebugStringA(msg);
			OutputDebugStringA("\n");
			CCommon::WriteLog(msg, m_log_path.empty() ? nullptr : m_log_path.c_str());
			m_busy = false;
			return;
		}
		Sleep(10);
	}

	m_busy = false;
	m_realtime_last_fetch = 0;
}

void CStockFetchThread::PostTask(Task task)
{
	if (!m_started.load() || m_stopping.load())
		return;
	if (m_busy.load())
		return;

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_busy.load() || m_has_task || m_stopping.load())
			return;
		m_task = std::move(task);
		m_has_task = true;
	}
	m_cv.notify_one();
}

void CStockFetchThread::PostBackgroundTask(Task task)
{
	if (!m_started.load() || m_stopping.load())
		return;

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_stopping.load())
			return;
		m_background_tasks.push_back(std::move(task));
	}
	m_cv.notify_one();
}

void CStockFetchThread::SetFocusStockId(const std::wstring& stockId)
{
	bool changed = false;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_focus_stock_id == stockId)
			return;
		m_focus_stock_id = stockId;
		// 重置图表计时器，使线程立即获取新股数据
		memset(m_chart_last_fetch, 0, sizeof(m_chart_last_fetch));
		changed = true;
	}
	if (changed)
	{
		m_cv.notify_one();
		// 日K线数据每天只变化一次，切换股票时获取一次即可，无需定时轮询
		// 通过 PostTask 投递到工作线程执行，避免在主线程做网络请求
		PostTask([stockId]() {
			CStockFetchThread::Instance().FetchDayKLine(stockId, 750);
			});
	}
}

std::wstring CStockFetchThread::GetFocusStockId() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_focus_stock_id;
}

time_t CStockFetchThread::GetChartInterval(int type)
{
	switch (type)
	{
	case CHART_TIMELINE:		return 10;		// 分时图：盘中实时变化，10秒
	case CHART_MIN5_KLINE:		return 60;		// 5分钟K线：60秒
	case CHART_MIN30_KLINE:		return 600;		// 30分钟K线：10分钟
	case CHART_IOPV:			return 3;		// ETF基金IOPV：实时估值，3秒
	default: return 10;
	}
}

UINT CStockFetchThread::KLineDataThreadProc(LPVOID pParam)
{
	CStockFetchThread* pThis = static_cast<CStockFetchThread*>(pParam);
	pThis->GetKLineData();
	return 0;
}

void CStockFetchThread::GetKLineData()
{
	AFX_MANAGE_STATE(AfxGetStaticModuleState());
	struct CExitFlagScope
	{
		CStockFetchThread* p;
		explicit CExitFlagScope(CStockFetchThread* p) : p(p) {}
		~CExitFlagScope() { p->m_chart_exited.store(true); }
	} exitFlagScope(this);

	if (m_stopping.load())
		return;
	// 初始化时获取一次全量数据
	FetchAllData();

	// 逐笔成交：启动时全量抓取一次（当日首抓整批覆盖写入），之后由主循环每 TICK_INTERVAL 秒增量抓取
	FetchTransactions();
	m_tick_last_fetch = time(nullptr);

	while (true)
	{
		// 1. 先检查是否有投递的即时任务（日K线/后台任务）
		Task task;
		bool isBackgroundTask = false;
		{
			std::lock_guard<std::mutex> lock(m_mutex);

			// 优先级：常规任务 > 后台任务 > 图表定时任务（实时行情在独立线程）
			if (m_has_task)
			{
				task = std::move(m_task);
				m_task = nullptr;
				m_has_task = false;
				m_busy = true;
			}
			else if (!m_background_tasks.empty())
			{
				task = std::move(m_background_tasks.front());
				m_background_tasks.pop_front();
				isBackgroundTask = true;
			}
		}

		// 执行即时任务
		if (task)
		{
			if (m_stopping.load())
				return;
			try
			{
				task();
			}
			catch (CInternetException* e)
			{
				e->Delete();
			}
			catch (...)
			{
			}
			if (!isBackgroundTask)
				m_busy = false;
			// UI刷新由1秒定时器检查dirty标识驱动，此处仅更新数据
			continue;
		}

		// 2. 检查图表定时任务
		std::wstring stockId;
		time_t now = time(nullptr);
		int chartType = -1;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_stopping.load())
				return;
			stockId = m_focus_stock_id;

			if (!stockId.empty())
			{
				// 查找间隔已到的图表任务
				// enum 按间隔从短到长排列，从前往后遍历保证短间隔任务优先执行
				for (int i = 0; i < CHART_COUNT; i++)
				{
					// IOPV 仅对基金代码获取，且仅在交易时段获取
					if (i == CHART_IOPV &&
						(!CCommon::IsFundCode(stockId) || !CCommon::IsMarketSession()))
						continue;

					time_t interval = GetChartInterval(i);
					time_t elapsed = now - m_chart_last_fetch[i];
					if (elapsed >= interval)
					{
						chartType = i;
						break;
					}
				}

				// 调度诊断日志（限频10秒）
				static time_t lastScheduleLog = 0;
				if (now - lastScheduleLog >= 10)
				{
					lastScheduleLog = now;
				}
			}
			else
			{
				// 调度诊断日志（限频10秒）
				static time_t lastEmptyLog = 0;
				if (now - lastEmptyLog >= 10)
				{
					lastEmptyLog = now;
					CCommon::WriteLog("[ChartThread] stockId empty, skip chart tasks", g_data.m_log_path.c_str());
				}
			}
		}

		// 执行图表任务
		if (chartType >= 0)
		{
			if (m_stopping.load())
				return;
			try
			{
				switch (chartType)
				{
				case CHART_TIMELINE:
					FetchTimeline(stockId);
					break;
				case CHART_MIN5_KLINE:
					FetchMin5KLine(stockId, 250);
					break;
				case CHART_MIN30_KLINE:
					FetchMin30KLine(stockId, 250);
					break;
				case CHART_IOPV:
					FetchFundIOPV(stockId);
					break;
				}
			}
			catch (CInternetException* e)
			{
				e->Delete();
			}
			catch (...)
			{
			}

			// 更新该类型的上次获取时间
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				m_chart_last_fetch[chartType] = time(nullptr);
			}
			// UI刷新由1秒定时器检查dirty标识驱动，此处仅更新数据
			continue;  // 执行完一个图表任务后立即检查下一个
		}

		// 2.5 其余基金净值（IOPV）定时获取：轮询每个基金，保证非关注基金也持续更新
		// 关注基金由上面的 CHART_IOPV 高频获取，这里只负责剩余基金
		if (CCommon::IsMarketSession())
		{
			bool doSweep = false;
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				if (m_stopping.load())
					return;
				time_t now = time(nullptr);
				if (now - m_all_fund_iopv_last_fetch >= ALL_FUND_IOPV_INTERVAL)
				{
					m_all_fund_iopv_last_fetch = now;
					doSweep = true;
				}
			}
			if (doSweep)
			{
				if (m_stopping.load())
					return;
				try
				{
					FetchAllFundsIOPV();
				}
				catch (CInternetException* e)
				{
					e->Delete();
				}
				catch (...)
				{
				}
				continue;  // 立即检查下一个任务/到期项
			}
		}

		// 2.6 逐笔成交定时获取：每 TICK_INTERVAL 秒抓取关注股票的最新成交
		{
			bool doTick = false;
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				if (m_stopping.load())
					return;
				if (time(nullptr) - m_tick_last_fetch >= TICK_INTERVAL)
				{
					m_tick_last_fetch = time(nullptr);
					doTick = true;
				}
			}
			if (doTick)
			{
				if (m_stopping.load())
					return;
				try
				{
					FetchTransactions();
				}
				catch (CInternetException* e)
				{
					e->Delete();
				}
				catch (...)
				{
				}
				continue;  // 立即检查下一个任务/到期项
			}
		}

		// 3. 没有即时任务也没有到时的图表任务，计算等待时间
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			if (m_stopping.load())
				return;

			// 计算最近的图表任务还需要等多久
			time_t minWaitSec = 1;  // 默认1秒轮询一次（确保能及时响应新投递的任务）
			if (!m_focus_stock_id.empty())
			{
				now = time(nullptr);
				for (int i = 0; i < CHART_COUNT; i++)
				{
					if (i == CHART_IOPV && !CCommon::IsFundCode(m_focus_stock_id))
						continue;
					time_t interval = GetChartInterval(i);
					time_t elapsed = now - m_chart_last_fetch[i];
					time_t remaining = interval - elapsed;
					if (remaining > 0 && remaining < minWaitSec)
						minWaitSec = remaining;
				}
			}

			// 等待：可被 PostTask/PostBackgroundTask/SetFocusStockId/Stop 提前唤醒
			m_cv.wait_for(lock, std::chrono::seconds(minWaitSec));
		}
	}
}

UINT CStockFetchThread::RealtimeThreadProc(LPVOID pParam)
{
	CStockFetchThread* pThis = static_cast<CStockFetchThread*>(pParam);
	pThis->GetRealtimeData();
	return 0;
}

void CStockFetchThread::GetRealtimeData()
{
	AFX_MANAGE_STATE(AfxGetStaticModuleState());
	struct CExitFlagScope
	{
		CStockFetchThread* p;
		explicit CExitFlagScope(CStockFetchThread* p) : p(p) {}
		~CExitFlagScope() { p->m_realtime_exited.store(true); }
	} exitFlagScope(this);

	time_t lastFetch = 0;

	while (true)
	{
		if (m_stopping.load())
			return;

		bool bTradingSession = CCommon::IsMarketSession();
		bool bFullDay = g_data.m_setting_data.m_full_day == 1;
		bool bHttpFetch = bTradingSession || bFullDay;

		// ===== 非交易时段：不做 HTTP 行情抓取，等待（可被 Stop 唤醒） =====
		if (!bHttpFetch)
		{
			std::unique_lock<std::mutex> lock(m_realtime_mutex);
			if (m_stopping.load())
				return;
			m_realtime_cv.wait_for(lock, std::chrono::seconds(5));
			continue;
		}

		// ===== 交易/全日时段：通过 HTTP 获取数据 =====
		time_t now = time(nullptr);
		time_t interval = bTradingSession ? REALTIME_INTERVAL_TRADING : REALTIME_INTERVAL_LUNCH;

		if (g_data.m_setting_data.m_stock_codes.empty())
		{
			// 无股票代码时重置文本
			if (m_realtime_last_fetch != 0)
			{
				g_data.ResetText();
				m_realtime_last_fetch = now;
			}
			std::unique_lock<std::mutex> lock(m_realtime_mutex);
			if (m_stopping.load())
				return;
			m_realtime_cv.wait_for(lock, std::chrono::seconds(5));
			continue;
		}

		time_t elapsed = now - lastFetch;
		if (elapsed >= interval)
		{
			FetchRealtimeByHttp();
			lastFetch = time(nullptr);
			m_realtime_last_fetch = lastFetch;
			continue;
		}

		// 等待到下次获取，可被 Stop 提前唤醒
		std::unique_lock<std::mutex> lock(m_realtime_mutex);
		if (m_stopping.load())
			return;
		m_realtime_cv.wait_for(lock, std::chrono::seconds(interval - elapsed));
	}
}

// ===== 数据获取编排方法实现（fetcher + apply）=====
// 每个方法完成"获取→解析→存储"的完整流程，由工作线程调用

void CStockFetchThread::FetchRealtimeByHttp()
{
	const auto& codes = g_data.m_setting_data.m_stock_codes;
	if (codes.empty())
	{
		g_data.ResetText();
		return;
	}

	// 实时行情（新浪，含五档盘口）
	std::vector<std::wstring> outCodes;
	std::string resp;
	if (g_http_fetcher.FetchRealtimeHtml(codes, outCodes, resp))
		g_data.ApplyRealtimeData(outCodes, resp);

	// 通知浮动窗口盘口数据更新
	Stock::Instance().NotifyFloatingWndOrderBookUpdate();
}

// 逐笔成交明细：抓取关注股票最近成交并写入数据库
//  - 当日首次抓取（或找不到上次锚点）时整天覆盖写入，其余情况只追加新增部分
//  - 数据供净流入图、盘口逐档累计成交量、成交明细等界面按分钟聚合使用
void CStockFetchThread::FetchTransactions()
{
	std::wstring code = GetFocusStockId();
	if (code.empty())
		return;

	const std::string today = CCommon::get_stock_trade_date();
	TickFetchState state;
	auto stateIt = m_tick_states.find(code);
	if (stateIt != m_tick_states.end())
		state = stateIt->second;

	bool firstToday = (state.date != today || !state.hasLast);

	std::vector<STOCK::Transaction> ticks;
	if (!g_http_fetcher.FetchTransactions(code, ticks))
		return;

	size_t startIdx = 0;
	if (!firstToday)
	{
		// 从后往前找与上次最后一条相同的成交，作为增量起点
		int anchor = -1;
		for (int i = static_cast<int>(ticks.size()) - 1; i >= 0; --i)
		{
			const auto& t = ticks[i];
			if (t.timeKey == state.lastTimeKey && t.buyOrSell == state.lastBuyOrSell
				&& t.vol == state.lastVol && fabs(t.price - state.lastPrice) < 1e-6)
			{
				anchor = i;
				break;
			}
		}
		// 找不到锚点（断点/长时间未抓取/分页滚动）时从整批追加：靠唯一索引去重，不覆盖已有数据
		startIdx = (anchor < 0) ? 0 : static_cast<size_t>(anchor) + 1;
	}

	if (firstToday)
	{
		g_data.ApplyTransactions(code, ticks, true);
	}
	else if (startIdx < ticks.size())
	{
		std::vector<STOCK::Transaction> increment(ticks.begin() + startIdx, ticks.end());
		g_data.ApplyTransactions(code, increment, false);
	}
	else
	{
		return;   // 无新增成交
	}

	TickFetchState& newState = m_tick_states[code];
	newState = state;
	newState.date = today;
	newState.lastTimeKey = ticks.back().timeKey;
	newState.lastPrice = ticks.back().price;
	newState.lastVol = ticks.back().vol;
	newState.lastBuyOrSell = ticks.back().buyOrSell;
	newState.hasLast = true;
}

void CStockFetchThread::FetchTimeline(const std::wstring& code)
{
	std::string resp;
	bool ok = g_http_fetcher.FetchTimeline(code, resp);
	g_data.ApplyTimeline(code, resp, ok);
}

void CStockFetchThread::FetchDayKLine(const std::wstring& code, int days)
{
	std::string resp;
	bool ok = g_http_fetcher.FetchDayKLine(code, days, resp);
	g_data.ApplyDayKLine(code, resp, ok);
}

void CStockFetchThread::FetchMin5KLine(const std::wstring& code, int datalen)
{
	std::string resp;
	bool ok = g_http_fetcher.FetchMin5KLine(code, datalen, resp);
	g_data.ApplyMin5KLine(code, resp, ok);
}

void CStockFetchThread::FetchMin30KLine(const std::wstring& code, int datalen)
{
	std::string resp;
	bool ok = g_http_fetcher.FetchMin30KLine(code, datalen, resp);
	g_data.ApplyMin30KLine(code, resp, ok);
}

void CStockFetchThread::FetchFundIOPV(const std::wstring& code)
{
	// 仅上交所ETF支持IOPV获取（深交所基金原天天基金接口已移除），避免无效请求与失败日志
	if (code.rfind(L"sh", 0) != 0)
		return;

	std::string resp;
	bool ok = g_http_fetcher.FetchFundIOPV(code, resp);
	g_data.ApplyFundIOPV(code, resp, ok);
}

void CStockFetchThread::FetchAllFundsIOPV()
{
	// 收集上交所基金代码，排除关注基金（关注基金由 CHART_IOPV 高频获取，这里只负责其余基金）
	const auto& codes = g_data.m_setting_data.m_stock_codes;
	std::wstring focusId = GetFocusStockId();
	std::vector<std::wstring> fundCodes;
	fundCodes.reserve(codes.size());
	for (const auto& code : codes)
	{
		if (code.rfind(L"sh", 0) == 0 && CCommon::IsFundCode(code) && code != focusId)
			fundCodes.push_back(code);
	}
	if (fundCodes.empty())
		return;

	// 轮询取出本轮要获取的基金
	std::wstring fundCode;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_all_fund_iopv_index >= fundCodes.size())
			m_all_fund_iopv_index = 0;
		fundCode = fundCodes[m_all_fund_iopv_index];
		m_all_fund_iopv_index++;
	}

	FetchFundIOPV(fundCode);
}

void CStockFetchThread::FetchChipDistribution(const std::wstring& code)
{
	// 1. 检查数据库是否有当日缓存
	if (g_data.TryApplyCachedChipDistribution(code))
		return;

	// 2. 从缓存获取流通股本（筹码计算需要）
	STOCK::Volume circulatingAShares = g_data.GetCirculatingAShares(code);

	// 3. 获取筹码K线并计算
	std::vector<STOCK::ChipKLinePoint> klines;
	if (g_http_fetcher.FetchChipKLines(code, circulatingAShares, klines))
		g_data.ApplyChipDistribution(code, klines, circulatingAShares);
}

void CStockFetchThread::FetchAllData()
{
	// 初始化时获取一次实时行情
	FetchRealtimeByHttp();

	// 预加载所有股票的日K线、基础数据和筹码分布
	for (const auto& code : g_data.m_setting_data.m_stock_codes)
	{
		if (m_stopping.load())
			return;
		if (!g_data.HasKLineCache(code, STOCK::Period::DAY))
			FetchDayKLine(code, 750);
		if (!g_data.HasKLineCache(code, STOCK::Period::MIN5))
			FetchMin5KLine(code, 250);
		if (!g_data.HasKLineCache(code, STOCK::Period::MIN30))
			FetchMin30KLine(code, 250);
		if (CCommon::IsFundCode(code))
			FetchFundIOPV(code);
		FetchChipDistribution(code);
	}

	// 获取关注股票的图表数据
	std::wstring focusId = GetFocusStockId();
	if (!focusId.empty())
	{
		FetchTimeline(focusId);
	}
}