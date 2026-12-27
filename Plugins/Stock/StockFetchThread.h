#pragma once
#include <windows.h>
#include <functional>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <string>
#include <deque>
#include <map>
#include "StockDef.h"

// 股票数据获取专用工作线程
// 将所有网络数据获取与 UI 交互彻底分离：
//  - 持有两个长期运行的后台线程，避免每次请求都创建/销毁线程
//  - 实时行情线程：自主定时获取所有股票价格+五档（盘中2秒，午休60秒）
//  - 图表线程：处理即时任务/后台任务/图表定时获取（分时/K线/IOPV），并每5秒抓取关注股票的逐笔成交
//  - 两个线程独立运行，互不阻塞
//  - 切换股票时调用 SetFocusStockId，图表线程自动重置计时器并立即获取新股数据
class CStockFetchThread
{
public:
	using Task = std::function<void()>;

	static CStockFetchThread& Instance();

	// 启动工作线程（实时行情线程 + 图表线程，幂等，重复调用安全）
	void Start();
	// 通知所有工作线程退出并等待其结束（在主线程退出前调用）
	void Stop();

	// 投递一个常规任务到工作线程（用于日K线等一次性请求）
	// 线程未启动、正在退出或当前正忙于执行同类任务时，忽略本次请求
	void PostTask(Task task);
	// 投递一个后台任务到工作线程（排队执行，不丢弃）
	// 用于预加载、筹码峰等不可丢弃的任务
	void PostBackgroundTask(Task task);

	// 工作线程是否正忙于执行常规任务
	bool IsBusy() const { return m_busy.load(); }

	// 设置当前关注股票ID（图表数据将针对此股票定时获取）
	// 切换股票时自动重置图表计时器，使线程立即获取新股数据
	void SetFocusStockId(const std::wstring& stockId);
	// 获取当前关注的股票ID
	std::wstring GetFocusStockId() const;

	// ===== 数据获取编排方法（fetcher + apply）=====
	// 由调用方（Run/RunRealtime/外部PostTask lambda）在工作线程中调用
	// 每个方法完成"获取→解析→存储"的完整流程

	// 实时行情（新浪，含五档）
	void FetchRealtimeByHttp();
	// 逐笔成交明细（新浪）：抓取关注股票并写入数据库，供净流入图/盘口/明细使用
	void FetchTransactions();
	// 分时图（新浪）
	void FetchTimeline(const std::wstring& code);
	// 日K线（新浪）
	void FetchDayKLine(const std::wstring& code, int days = 750);
	// 5分钟K线（新浪）
	void FetchMin5KLine(const std::wstring& code, int datalen = 250);
	// 30分钟K线（新浪）
	void FetchMin30KLine(const std::wstring& code, int datalen = 250);
	// ETF基金IOPV（上交所）
	void FetchFundIOPV(const std::wstring& code);
	// 筹码分布（含DB缓存检查+K线获取+计算入库）
	void FetchChipDistribution(const std::wstring& code);
	// 初始化全量数据获取（线程启动时调用一次）
	void FetchAllData();

private:
	CStockFetchThread();
	~CStockFetchThread();
	CStockFetchThread(const CStockFetchThread&) = delete;
	CStockFetchThread& operator=(const CStockFetchThread&) = delete;

	//K线数据独立线程
	static UINT KLineDataThreadProc(LPVOID pParam);
	void GetKLineData();

	// 实时行情+成交明细独立线程
	static UINT RealtimeThreadProc(LPVOID pParam);
	void GetRealtimeData();

	// 各图表数据类型的获取间隔（秒）
	static time_t GetChartInterval(int type);
	// 各图表数据类型的上次获取时间
	time_t m_chart_last_fetch[4] = {};  // IOPV, Timeline, Min5KLine, Min30KLine

	// 其余基金净值（IOPV）定时获取：轮询每个非关注基金代码，保证所有基金持续更新
	time_t m_all_fund_iopv_last_fetch = 0;  // 上次执行全基金轮询的时间
	size_t m_all_fund_iopv_index = 0;       // 本轮待获取的基金下标（轮询）
	static const time_t ALL_FUND_IOPV_INTERVAL = 3;  // 每次轮询间隔（秒）
	void FetchAllFundsIOPV();               // 获取下一个非关注基金的IOPV

	// 实时行情定时获取
	time_t m_realtime_last_fetch = 0;	// 上次获取实时行情的时间
	static const time_t REALTIME_INTERVAL_TRADING = 2;	// 盘中实时行情间隔（秒）
	static const time_t REALTIME_INTERVAL_LUNCH = 60;	// 午休期间间隔（秒）

// 逐笔成交定时获取（图表线程）：启动时全量一次，之后每 TICK_INTERVAL 秒增量一次
time_t m_tick_last_fetch = 0;	// 上次抓取逐笔成交的时间
static const time_t TICK_INTERVAL = 5;	// 逐笔成交抓取间隔（秒）

	// 逐笔成交抓取状态（按股票代码保存，用于计算增量范围）
	struct TickFetchState
	{
		std::string date;            // 已抓取的交易日 YYYY-MM-DD
		std::string lastTimeKey;     // 最后一条成交的时间（HH:MM:SS）
		double lastPrice{ 0.0 };
		STOCK::Volume lastVol{ 0 };
		int lastBuyOrSell{ 2 };
		bool hasLast{ false };
	};
	std::map<std::wstring, TickFetchState> m_tick_states;

	// 线程已执行完本 DLL 内代码的标记（供 Stop() 无死锁等待）
	std::atomic<bool> m_chart_exited{ false };
	std::atomic<bool> m_realtime_exited{ false };
	// 在 Start() 时缓存日志路径，供退出异常时写日志，避免 g_data 已析构
	std::wstring m_log_path;

	// 串行化 Start/Stop，避免并发调用时句柄与对象状态竞争
	std::mutex m_stop_mutex;
	mutable std::mutex m_mutex;
	std::condition_variable m_cv;
	std::atomic<bool> m_started{ false };
	std::atomic<bool> m_stopping{ false };

	// 实时行情线程独立的同步设施（与图表线程互不干扰）
	std::mutex m_realtime_mutex;
	std::condition_variable m_realtime_cv;

	// 常规任务（实时行情）
	std::atomic<bool> m_busy{ false };
	Task m_task;
	bool m_has_task{ false };

	// 后台任务队列（预加载、筹码峰等，排队执行不丢弃）
	std::deque<Task> m_background_tasks;

	// 当前关注的股票ID（图表数据获取目标）
	std::wstring m_focus_stock_id;

	// 两个 CWinThread 对象由 MFC 以 m_bAutoDelete=TRUE 自行管理：
	// Stop() 运行在 DLL_PROCESS_DETACH（加载器锁内），不能等待句柄、delete 对象或 CloseHandle，
	// 否则与工作线程退出时的 DLL_THREAD_DETACH / MFC 线程清理形成死锁。
	// 退出是否完成一律通过 m_chart_exited / m_realtime_exited 判断。
};
