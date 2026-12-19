#include "pch.h"
#include "FloatingWnd.h"
#include <afxinet.h>
#include <memory>
#include <map>
#include "Common.h"
#include "DataManager.h"
#include <Stock.h>
#include <algorithm>
#include <set>
#include <cstdlib>
#include "OptionsDlg.h"
#include "TradeRecordDialog.h"
#include "EstVolumeDialog.h"
#include "StockFetchThread.h"
#include "SmartSignalTestDlg.h"
#include "ChartColors.h"
#include "StockListPanel.h"
#include "CallAuctionChart.h"

// 大盘指数优先级列表与 GetStockPriority 已移至 Stock.h/Stock.cpp，供各模块共享

// 颜色常量已移至 ChartColors.h，供各图表模块共享
const int s_timeLineCount = 25;
const int s_5minCount = 16;
const int s_30minCount = 16;

void DrawPricePointLabel(CDC& memDC, int pointX, int pointY, int chartLeft, int chartTop, int chartWidth, int chartHeight,
	STOCK::Price price, bool isHigh, COLORREF color)
{
	CString label = CCommon::FormatFloat(price);
	CSize labelSize = memDC.GetTextExtent(label);
	const int gap = g_data.RDPI(4);
	const int arrowGap = g_data.RDPI(10);
	const int chartRight = chartLeft + chartWidth;
	const int chartBottom = chartTop + chartHeight;

	int labelX = pointX - labelSize.cx / 2;
	int labelY = isHigh ? pointY - labelSize.cy - arrowGap : pointY + arrowGap;
	bool useSideLabel = labelX < chartLeft || labelX + labelSize.cx > chartRight;

	if (useSideLabel)
	{
		if (pointX < chartLeft + chartWidth / 2)
		{
			label.Format(_T("\u2190%s"), CCommon::FormatFloat(price));
			labelSize = memDC.GetTextExtent(label);
			labelX = pointX + gap;
		}
		else
		{
			label.Format(_T("%s\u2192"), CCommon::FormatFloat(price));
			labelSize = memDC.GetTextExtent(label);
			labelX = pointX - labelSize.cx - gap;
		}
		labelY = pointY - labelSize.cy / 2;
		labelX = max(chartLeft, min(labelX, chartRight - labelSize.cx));
		labelY = max(chartTop, min(labelY, chartBottom - labelSize.cy));
		memDC.SetTextColor(color);
		memDC.TextOut(labelX, labelY, label);
		return;
	}

	labelY = max(chartTop, min(labelY, chartBottom - labelSize.cy));
	memDC.SetTextColor(color);
	memDC.TextOut(labelX, labelY, label);

	int fromX = labelX + labelSize.cx / 2;
	int fromY = isHigh ? labelY + labelSize.cy : labelY;
	if (abs(pointY - fromY) > g_data.RDPI(2))
	{
		CPen pen(PS_SOLID, 1, color);
		CPen* pOldPen = memDC.SelectObject(&pen);
		memDC.MoveTo(fromX, fromY);
		memDC.LineTo(pointX, pointY);

		int dir = (pointY >= fromY) ? 1 : -1;
		int arrowLen = g_data.RDPI(4);
		int arrowHalf = g_data.RDPI(3);
		memDC.MoveTo(pointX, pointY);
		memDC.LineTo(pointX - arrowHalf, pointY - dir * arrowLen);
		memDC.MoveTo(pointX, pointY);
		memDC.LineTo(pointX + arrowHalf, pointY - dir * arrowLen);
		memDC.SelectObject(pOldPen);
	}
}

#define ORDER_BOOK_WIDTH          g_data.RDPI(128)     // 右侧信息面板宽度

// 分时界面三列分屏布局：从左到右依次为30分钟、5分钟、分时，宽度比例 3:4:5
struct SplitTimelineColumns
{
	int x[3]{ 0, 0, 0 };   // 各列起点（含该列左侧Y轴留白）
	int w[3]{ 0, 0, 0 };   // 各列宽度
};

static SplitTimelineColumns CalcSplitTimelineColumns(int chartWidth)
{
	SplitTimelineColumns cols;
	cols.w[0] = chartWidth * 3 / 10;
	cols.x[1] = cols.w[0];
	cols.w[1] = chartWidth * 3 / 10;
	cols.x[2] = cols.x[1] + cols.w[1];
	cols.w[2] = chartWidth - cols.x[2];
	return cols;
}

// 命中测试：返回鼠标所在的分屏列索引（0=30分钟 1=5分钟 2=分时），未命中返回-1
static int HitTestSplitTimelineColumn(const SplitTimelineColumns& cols, int x, int yAxisWidth)
{
	for (int i = 0; i < 3; i++)
	{
		if (x >= cols.x[i] + yAxisWidth && x < cols.x[i] + cols.w[i])
			return i;
	}
	return -1;
}

// K线数据转为分时数据点（时间取 HH:MM）
static std::vector<STOCK::TimelinePoint> ConvertKLineToTimelinePoints(const std::vector<STOCK::KLinePoint>& src)
{
	std::vector<STOCK::TimelinePoint> points;
	points.reserve(src.size());
	for (const auto& kp : src)
	{
		STOCK::TimelinePoint tp;
		auto spacePos = kp.day.find(' ');
		if (spacePos != std::string::npos && kp.day.length() > spacePos + 5)
			tp.time = kp.day.substr(spacePos + 1, 5);
		else if (kp.day.length() >= 5 && kp.day[2] == ':')
			tp.time = kp.day.substr(0, 5);
		else
			tp.time = kp.day;
		tp.fullTime = kp.day;
		tp.price = kp.close;
		tp.openPrice = kp.open;
		tp.averagePrice = kp.close;
		tp.volume = kp.volume;
		tp.amount = static_cast<STOCK::Amount>(kp.volume) * kp.close;
		points.push_back(tp);
	}
	return points;
}

// 将时间文本解析为当日分钟数，支持 "HH:MM" 和 "YYYY-MM-DD HH:MM"；失败返回-1
static int ParseTimeToMinutes(const std::string& s)
{
	size_t colon = s.find(':');
	if (colon == std::string::npos || colon < 2)
		return -1;
	int hh = atoi(s.substr(colon - 2, 2).c_str());
	int mm = atoi(s.substr(colon + 1, 2).c_str());
	if (hh >= 0 && hh < 24 && mm >= 0 && mm < 60)
		return hh * 60 + mm;
	return -1;
}

// 解析日期 "YYYY-MM-DD" 为单调递增的日序号；无日期返回0
static long long ParseDateOrdinal(const std::string& s)
{
	if (s.size() < 10)
		return 0;
	int y = atoi(s.substr(0, 4).c_str());
	int m = atoi(s.substr(5, 2).c_str());
	int d = atoi(s.substr(8, 2).c_str());
	if (y < 1900 || m < 1 || m > 12 || d < 1 || d > 31)
		return 0;
	return static_cast<long long>(y * 12 + (m - 1)) * 32 + d;
}

enum {
	IDC_TIMELINE_BTN = 1001,
	IDC_KLINE_BTN = 1002,
	IDC_CLOSE_BTN = 1005,
	IDM_CLOSE_WINDOW = 1006,
	IDC_MA_BTN = 1007,
	IDC_MIN5_KLINE_BTN = 1008,
	IDC_BOLL_BTN = 1009,
	IDC_ZOOM_OUT_BTN = 1010,
	IDC_ZOOM_IN_BTN = 1011,
	IDC_INDICATOR_MACD_BTN = 1012,
	IDC_INDICATOR_KDJ_BTN = 1013,
	IDC_MIN30_KLINE_BTN = 1014,
	IDC_INDICATOR_WR_BTN = 1015,
	IDC_INDICATOR_RSI_BTN = 1016,
	IDC_INDICATOR_MACD_SIGNAL_BTN = 1017,
	IDC_CHIP_PEAK_BTN = 1018,
	IDC_ORDER_BOOK_BTN = 1019,
	IDC_EXPAND_BTN = 1020,
	IDC_TOGGLE_STOCK_LIST_BTN = 1021,
	IDC_REFRESH_TIMER = 1023,
	IDC_TICK_DETAIL_BTN = 1024,
	IDC_BOLL_BLINK_TIMER = 1025
};

BEGIN_MESSAGE_MAP(CFloatingWnd, CWnd)
	ON_WM_PAINT()
	ON_WM_ERASEBKGND()
	ON_WM_LBUTTONDOWN()
	ON_WM_RBUTTONDOWN()
	ON_WM_CREATE()
	ON_WM_MOUSEMOVE()
	ON_WM_LBUTTONUP()
	ON_WM_MOUSEWHEEL()
	ON_WM_DESTROY()
	ON_WM_TIMER()
	ON_WM_CTLCOLOR()
	ON_WM_DRAWITEM()
	ON_MESSAGE((WM_USER + 100), OnUpdateStatus)
	ON_MESSAGE((WM_USER + 102), OnShowEditDialog)
	ON_MESSAGE((WM_USER + 103), OnShowAddDialog)
	ON_MESSAGE((WM_USER + 104), OnShowTradeDialog)
	ON_MESSAGE(IDM_CLOSE_WINDOW, OnCloseWindow)
	ON_BN_CLICKED(IDC_TIMELINE_BTN, &CFloatingWnd::OnBnClickedTimeLineBtn)
	ON_BN_CLICKED(IDC_KLINE_BTN, &CFloatingWnd::OnBnClickedKLineBtn)
	ON_BN_CLICKED(IDC_CLOSE_BTN, &CFloatingWnd::OnBnClickedCloseBtn)
	ON_BN_CLICKED(IDC_MA_BTN, &CFloatingWnd::OnBnClickedMABtn)
	ON_BN_CLICKED(IDC_MIN5_KLINE_BTN, &CFloatingWnd::OnBnClickedMin5KLineBtn)
	ON_BN_CLICKED(IDC_MIN30_KLINE_BTN, &CFloatingWnd::OnBnClickedMin30KLineBtn)
	ON_BN_CLICKED(IDC_BOLL_BTN, &CFloatingWnd::OnBnClickedBollBtn)
	ON_BN_CLICKED(IDC_ZOOM_OUT_BTN, &CFloatingWnd::OnBnClickedZoomOutBtn)
	ON_BN_CLICKED(IDC_ZOOM_IN_BTN, &CFloatingWnd::OnBnClickedZoomInBtn)
	ON_BN_CLICKED(IDC_INDICATOR_MACD_BTN, &CFloatingWnd::OnBnClickedIndicatorMACDBtn)
	ON_BN_CLICKED(IDC_INDICATOR_MACD_SIGNAL_BTN, &CFloatingWnd::OnBnClickedIndicatorMACDSignalBtn)
	ON_BN_CLICKED(IDC_INDICATOR_KDJ_BTN, &CFloatingWnd::OnBnClickedIndicatorKDJBtn)
	ON_BN_CLICKED(IDC_INDICATOR_WR_BTN, &CFloatingWnd::OnBnClickedIndicatorWRBtn)
	ON_BN_CLICKED(IDC_INDICATOR_RSI_BTN, &CFloatingWnd::OnBnClickedIndicatorRSIBtn)
	ON_BN_CLICKED(IDC_CHIP_PEAK_BTN, &CFloatingWnd::OnBnClickedChipPeakBtn)
	ON_BN_CLICKED(IDC_ORDER_BOOK_BTN, &CFloatingWnd::OnBnClickedOrderBookBtn)
	ON_BN_CLICKED(IDC_TICK_DETAIL_BTN, &CFloatingWnd::OnBnClickedTickDetailBtn)
	ON_BN_CLICKED(IDC_EXPAND_BTN, &CFloatingWnd::OnBnClickedExpandBtn)
	ON_BN_CLICKED(IDC_TOGGLE_STOCK_LIST_BTN, &CFloatingWnd::OnBnClickedToggleStockListBtn)
END_MESSAGE_MAP()

int CFloatingWnd::OnCreate(LPCREATESTRUCT lpCreateStruct)
{
	if (CWnd::OnCreate(lpCreateStruct) == -1)
		return -1;

	const int btnWidth = g_data.RDPI(40);
	const int btnHeight = g_data.RDPI(22);
	const int btnGap = 0;  // 按钮之间不留缝隙

	const int closeBtnWidth = g_data.RDPI(20);
	const int closeBtnHeight = g_data.RDPI(18);
	const int cx = lpCreateStruct->cx;
	// 顶部按钮统一靠右排列：分时、5分、30分、日K、放大、X（与关闭按钮挨着，
	// 自绘按钮高亮当前模式背景）；标题文字改为从最左侧开始显示
	// 静态布局仅作占位，OnPaint 中会统一重新定位
	CRect klineRect(0, 0, btnWidth, btnHeight);
	m_btnKLine.Create(_T("日K"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, klineRect, this, IDC_KLINE_BTN);

	CRect timelineRect(0, 0, btnWidth, btnHeight);
	m_btnTimeLine.Create(_T("分时"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, timelineRect, this, IDC_TIMELINE_BTN);

	CRect min5KLineRect(0, 0, btnWidth, btnHeight);
	m_btnMin5KLine.Create(_T("5分"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, min5KLineRect, this, IDC_MIN5_KLINE_BTN);

	CRect min30KLineRect(0, 0, btnWidth, btnHeight);
	m_btnMin30KLine.Create(_T("30分"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, min30KLineRect, this, IDC_MIN30_KLINE_BTN);

	CRect closeBtnRect(cx - closeBtnWidth, g_data.RDPI(2), cx, g_data.RDPI(2) + closeBtnHeight);
	m_btnClose.Create(_T("X"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_FLAT, closeBtnRect, this, IDC_CLOSE_BTN);

	const int rightBtnWidth = g_data.RDPI(40);

	CRect chipPeakBtnRect(closeBtnRect.left - rightBtnWidth, g_data.RDPI(2), closeBtnRect.left, g_data.RDPI(2) + btnHeight);
	m_btnChipPeak.Create(_T("CM"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_FLAT, chipPeakBtnRect, this, IDC_CHIP_PEAK_BTN);

	// 明细按钮（MX）在 PK 与 CM 之间
	CRect tickDetailBtnRect(closeBtnRect.left - rightBtnWidth * 2, g_data.RDPI(2), closeBtnRect.left - rightBtnWidth, g_data.RDPI(2) + btnHeight);
	m_btnTickDetail.Create(_T("MX"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_FLAT, tickDetailBtnRect, this, IDC_TICK_DETAIL_BTN);

	CRect orderBookBtnRect(0, 0, rightBtnWidth, btnHeight);
	m_btnOrderBook.Create(_T("PK"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_FLAT, orderBookBtnRect, this, IDC_ORDER_BOOK_BTN);

	CRect bollBtnRect(0, 0, rightBtnWidth, btnHeight);
	m_btnBoll.Create(_T("BL"), WS_CHILD | BS_OWNERDRAW, bollBtnRect, this, IDC_BOLL_BTN);
	m_btnBoll.ShowWindow(SW_HIDE);

	CRect maBtnRect(0, 0, rightBtnWidth, btnHeight);
	m_btnMA.Create(_T("MA"), WS_CHILD | BS_OWNERDRAW, maBtnRect, this, IDC_MA_BTN);
	m_btnMA.ShowWindow(SW_HIDE);

	// MACD/KDJ指标切换按钮（初始隐藏，在OnPaint中定位）
	m_btnIndicatorMACD.Create(_T("MACD"), WS_CHILD | BS_OWNERDRAW, CRect(0, 0, 0, 0), this, IDC_INDICATOR_MACD_SIGNAL_BTN);
	m_btnIndicatorKDJ.Create(_T("KDJ"), WS_CHILD | BS_OWNERDRAW, CRect(0, 0, 0, 0), this, IDC_INDICATOR_KDJ_BTN);
	m_btnIndicatorWR.Create(_T("W&&R"), WS_CHILD | BS_OWNERDRAW, CRect(0, 0, 0, 0), this, IDC_INDICATOR_WR_BTN);
	m_btnIndicatorRSI.Create(_T("RSI"), WS_CHILD | BS_OWNERDRAW, CRect(0, 0, 0, 0), this, IDC_INDICATOR_RSI_BTN);
	m_btnIndicatorCJL.Create(_T("CJL"), WS_CHILD | BS_PUSHBUTTON, CRect(0, 0, 0, 0), this, IDC_INDICATOR_MACD_BTN);
	m_btnIndicatorCJL.ShowWindow(SW_HIDE);
	m_btnIndicatorMACD.ShowWindow(SW_HIDE);
	m_btnIndicatorKDJ.ShowWindow(SW_HIDE);
	m_btnIndicatorWR.ShowWindow(SW_HIDE);
	m_btnIndicatorRSI.ShowWindow(SW_HIDE);

	// 初始分时模式下，基金默认显示净值曲线
	m_showJZCurve = CCommon::IsFundCode(m_stock_id);

	UpdateModeButtons();
	UpdatePeriodComboVisibility();

	// 固定1秒定时检查：数据变化时才重绘，无变化则跳过
	SetTimer(IDC_REFRESH_TIMER, 1000, NULL);
	// 布林带触轨闪烁：500ms 翻转相位，仅在有触轨时重绘图表区域
	SetTimer(IDC_BOLL_BLINK_TIMER, 500, NULL);

	Invalidate();
	return 0;
}

// 处理消息
LRESULT CFloatingWnd::OnUpdateStatus(WPARAM wParam, LPARAM lParam)
{
	// wParam=0: 图表数据更新，wParam=1: 盘口数据更新
	if (wParam == 1)
		m_orderBookDirty = true;
	else
		m_chartDirty = true;
	return 0;
}

CFloatingWnd::CFloatingWnd() : m_isDestroying(FALSE), m_viewMode(defualt_view_mode)
{
}

CFloatingWnd::~CFloatingWnd()
{
	// 标记窗口正在销毁
	m_isDestroying = TRUE;
	if (m_CTransparentWnd.GetSafeHwnd())
		m_CTransparentWnd.DestroyWindow();
}

BOOL CFloatingWnd::Create(CFont* font, CPoint pt, std::wstring stock_id)
{
	m_stock_id = stock_id;
	// 注册窗口类
	WNDCLASS wndcls;
	HINSTANCE hInst = AfxGetInstanceHandle();
	if (!(::GetClassInfo(hInst, L"CTransparentWnd", &wndcls)))
	{
		wndcls.style = CS_HREDRAW | CS_VREDRAW;  // 不使用CS_DBLCLKS，让双击也发送WM_LBUTTONDOWN
		wndcls.lpfnWndProc = ::DefWindowProc;
		wndcls.cbClsExtra = wndcls.cbWndExtra = 0;
		wndcls.hInstance = hInst;
		wndcls.hIcon = NULL;
		wndcls.hCursor = LoadCursor(NULL, IDC_ARROW);
		// wndcls.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
		wndcls.hbrBackground = NULL; // 重要：设置为NULL
		wndcls.lpszMenuName = NULL;
		wndcls.lpszClassName = L"CTransparentWnd";
		if (!AfxRegisterClass(&wndcls))
			return FALSE;
	}

	// 设置父窗口指针
	m_CTransparentWnd.SetParent(this);

	m_pfont = font;

	// 获取包含鼠标点的显示器
	HMONITOR hMonitor = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
	MONITORINFO mi = { sizeof(MONITORINFO) };
	GetMonitorInfo(hMonitor, &mi);
	CRect screenRect = mi.rcWork; // 工作区域

	// 创建透明全屏窗口
	if (!m_CTransparentWnd.CreateEx(WS_EX_TOOLWINDOW /* | WS_EX_LAYERED */ /* | WS_EX_TRANSPARENT */,
		L"CTransparentWnd", L"", WS_POPUP | WS_VISIBLE,
		screenRect, NULL, 0, NULL))
	{
		TRACE(L"Failed to create transparent window\n");
		return FALSE;
	}

	const int WIDTH = g_data.RDPI(g_data.m_setting_data.m_kline_width);
	const int HEIGHT = g_data.RDPI(g_data.m_setting_data.m_kline_height);

	// 固定在屏幕左下角（任务栏上方）
	int x = screenRect.left + 3;
	int y = screenRect.bottom - HEIGHT;
	y = max(screenRect.top, y);

	CRect rect(x, y, x + WIDTH, y + HEIGHT);

	// 创建实际的浮动窗口
	if (!CreateEx(WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
		AfxRegisterWndClass(CS_HREDRAW | CS_VREDRAW),
		L"", WS_POPUP | WS_VISIBLE | WS_BORDER | WS_CLIPCHILDREN,
		rect, &m_CTransparentWnd, 0))
	{
		TRACE(L"Failed to create floating window\n");
		m_CTransparentWnd.DestroyWindow();
		return FALSE;
	}

	// 确保浮动窗口在最顶层
	BringWindowToTop();
	SetForegroundWindow();

	// 设置弹出窗口半透明（180兼顾可读性和隐蔽性）
	HWND hWnd = this->m_hWnd;
	::SetWindowLongPtr(hWnd, GWL_EXSTYLE, ::GetWindowLongPtr(hWnd, GWL_EXSTYLE) | WS_EX_LAYERED);
	::SetLayeredWindowAttributes(hWnd, RGB(255, 255, 255), 220, LWA_ALPHA);

	// 设置父窗口完全透明
	m_CTransparentWnd.SetLayeredWindowAttributes(0, 0, LWA_ALPHA);
	m_CTransparentWnd.ShowWindow(SW_SHOW);

	TRACE(L"Windows created successfully\n");
	return TRUE;
}

// ========== OnPaint ==========
void CFloatingWnd::OnPaint()
{
	CPaintDC dc(this);
	CRect rect;
	GetClientRect(&rect);
	CDC memDC;
	CBitmap memBitmap;
	memDC.CreateCompatibleDC(&dc);
	memBitmap.CreateCompatibleBitmap(&dc, rect.Width(), rect.Height());
	CBitmap* pOldBitmap = memDC.SelectObject(&memBitmap);
	memDC.FillSolidRect(rect, COLOR_WHITE);
	memDC.SetBkMode(TRANSPARENT);

	PaintGeom g = CalcPaintGeom(rect.Width(), rect.Height());
	PaintData d = LoadPaintData();

	// 每帧重置布林带触轨标记，由后续绘制置位（供闪烁定时器判断是否需要重绘）
	m_timelineChart.m_bollAlertActive = false;

	if (m_viewMode != UI_VIEW_OVERVIEW)
	{
		PositionUIButtons(g);

		if (m_showStockList && !g.splitTimelineMode)
			m_stockListPanel.Draw(memDC, 0, 0, g.stockListWidth, g.h, m_stock_id);

		if (m_viewMode == UI_VIEW_AUCTION)
			DrawAuctionView(memDC, g, d);
		else if (g.splitTimelineMode && (!d.timelinePoint.empty() || HasSplitKLineData()))
			DrawSplitTimeline(memDC, g, d);
		else if (!d.timelinePoint.empty())
			DrawSingleColumnChart(memDC, g, d);
		else
		{
			CPen pMiddleLine(PS_DASHDOT, 1, COLOR_GRAY_MIDDLE);
			memDC.SelectObject(&pMiddleLine);
			memDC.SetTextColor(COLOR_GRAY_PURPLE);
			memDC.TextOut((g.chartWidth - memDC.GetTextExtent(loading_state_txt).cx) / 2,
				g.headerHeight + g_data.RDPI(10), loading_state_txt);
		}

		DrawStatusBars(memDC, g);
	}

	if (m_viewMode == UI_VIEW_OVERVIEW)
		DrawOverviewView(memDC, g.w, g.h);

	dc.BitBlt(0, 0, rect.Width(), rect.Height(), &memDC, 0, 0, SRCCOPY);
	memDC.SelectObject(pOldBitmap);
}

void CFloatingWnd::DrawSingleColumnChart(CDC& memDC, const PaintGeom& g, const PaintData& d)
{
	int w = g.w, h = g.h;
	int priceChartTop = g.priceChartTop;
	int priceChartHeight = g.priceChartHeight;
	int macdChartHeight = g.macdChartHeight;
	int kdjChartHeight = g.kdjChartHeight;
	int volumeChartHeight = g.volumeChartHeight;
	int headerHeight = g.headerHeight;
	int relatedBarHeight = g.relatedBarHeight;
	int indexBarHeight = g.indexBarHeight;
	int yAxisWidth = g.yAxisWidth;
	int stockListWidth = g.stockListWidth;
	int chartWidth = g.chartWidth;
	int singleBarHeight = g.singleBarHeight;
	bool isIndexKLine = g.isIndexKLine;
	const auto& realtimeData = d.realtimeData;
	auto timelinePoint = d.timelinePoint;
	const auto& klineData = d.klineData;
	const auto& chipData = d.chipData;

	CStockIndicator::CalcAllRollingAvgPrices(timelinePoint);

	int totalPoints = static_cast<int>(timelinePoint.size());
	int visibleCount = min(m_timelineVisibleCount, totalPoints);
	int maxOffset = max(0, totalPoints - visibleCount);
	int prevMaxOffset = max(0, m_timelineLastTotalPoints - visibleCount);
	bool wasAtLatest = (m_timelineScrollOffset < 0 || m_timelineScrollOffset >= prevMaxOffset);
	if (wasAtLatest) m_timelineScrollOffset = maxOffset;
	m_timelineLastTotalPoints = totalPoints;
	int startIndex = max(0, min(m_timelineScrollOffset, maxOffset));
	std::vector<STOCK::TimelinePoint> subTimeline(timelinePoint.begin() + startIndex,
		timelinePoint.begin() + startIndex + visibleCount);

	TimelineDrawContext ctx;
	ctx.chartLeft = stockListWidth + yAxisWidth;
	ctx.chartWidth = chartWidth - stockListWidth - yAxisWidth;
	ctx.windowWidth = w;
	ctx.chartHeight = h;
	const int titleH = g_data.RDPI(16);
	int origPriceTop = priceChartTop;
	int origVolTop = priceChartTop + priceChartHeight;
	int origIndicatorTop = origVolTop + volumeChartHeight;
	int kdjChartHeightEff = m_showKdjChart ? kdjChartHeight : 0;
	// KDJ隐藏时MACD向下占满剩余区域，与净流入图各占下方一半
	int macdChartHeightEff = m_showKdjChart ? macdChartHeight
		: (h - indexBarHeight - g.xAxisLabelHeight - origIndicatorTop);
	int origKdjTop = origIndicatorTop + macdChartHeightEff;
	ctx.priceChartTop = origPriceTop + titleH;
	ctx.priceChartHeight = priceChartHeight - titleH;
	ctx.volumeChartTop = origVolTop + titleH;
	ctx.volumeChartHeight = volumeChartHeight - titleH;
	ctx.macdChartTop = origIndicatorTop + titleH;
	ctx.macdChartHeight = macdChartHeightEff - titleH;
	ctx.positionY = origKdjTop + kdjChartHeightEff + g_data.RDPI(2);
	ctx.realtimeData = realtimeData;
	ctx.timelinePoint = &subTimeline;
	ctx.fullTimeline = &timelinePoint;
	ctx.startIndex = startIndex;
	ctx.visibleCount = visibleCount;
	ctx.xAxisPoints = (m_viewMode >= UI_VIEW_MIN5_KLINE) ? 0 : m_timelineVisibleCount;
	ctx.klineData = &klineData;

	{
		bool sizeChanged = (totalPoints != m_lastIndicatorDataSize);
		bool modeChanged = (m_viewMode != m_lastIndicatorViewMode);
		if (!m_indicatorLoaded || sizeChanged || modeChanged || !m_indicatorModel.IsValid())
		{
			m_indicatorLoaded = true;
			m_lastIndicatorDataSize = totalPoints;
			m_lastIndicatorViewMode = m_viewMode;
			m_indicatorModel.UpdateAll(timelinePoint, klineData, m_viewMode);
		}
		ctx.indicatorModel = &m_indicatorModel;
		ctx.overlayKDJInMacd = m_overlayKDJInMacd;
	}

	if (!subTimeline.empty())
	{
		const auto& lastPt = subTimeline.back();
		ctx.ma1 = lastPt.price; ctx.ma5 = lastPt.ma5;
		ctx.ma10 = lastPt.ma10; ctx.ma20 = lastPt.ma20;
		if (subTimeline.size() >= 2)
		{
			const auto& prevPt = subTimeline[subTimeline.size() - 2];
			ctx.prevMa1 = prevPt.price; ctx.prevMa5 = prevPt.ma5;
			ctx.prevMa10 = prevPt.ma10; ctx.prevMa20 = prevPt.ma20;
		}
	}

	{
		STOCK::Price visMax = 0;
		STOCK::Price visMin = (std::numeric_limits<STOCK::Price>::max)();
		for (const auto& tp : subTimeline)
		{
			if (tp.price > 0)
			{
				visMax = (std::max)(visMax, tp.price);
				visMin = (std::min)(visMin, tp.price);
			}
			if (m_viewMode < UI_VIEW_MIN5_KLINE && tp.averagePrice > 0)
			{
				visMax = (std::max)(visMax, tp.averagePrice);
				visMin = (std::min)(visMin, tp.averagePrice);
			}
		}
		if (m_viewMode >= UI_VIEW_MIN5_KLINE && ctx.klineData)
		{
			const auto& klineRef = *ctx.klineData;
			for (int i = 0; i < visibleCount && (startIndex + i) < static_cast<int>(klineRef.size()); i++)
			{
				const auto& kp = klineRef[startIndex + i];
				if (kp.high > 0) visMax = (std::max)(visMax, kp.high);
				if (kp.low > 0) visMin = (std::min)(visMin, kp.low);
			}
		}
		if (m_showBollBands && ctx.indicatorModel && !timelinePoint.empty())
		{
			const auto& upperSeq = ctx.indicatorModel->GetBollUpper();
			const auto& lowerSeq = ctx.indicatorModel->GetBollLower();
			const int totalCount = static_cast<int>(timelinePoint.size());
			for (int i = 0; i < visibleCount && (startIndex + i) < totalCount; i++)
			{
				int globalIdx = startIndex + i;
				if (globalIdx >= static_cast<int>(upperSeq.size())) continue;
				if (upperSeq[globalIdx] > 0) visMax = (std::max)(visMax, upperSeq[globalIdx]);
				if (lowerSeq[globalIdx] > 0) visMin = (std::min)(visMin, lowerSeq[globalIdx]);
			}
		}
		if (m_showJZCurve && m_viewMode < UI_VIEW_MIN5_KLINE)
		{
			// 遍历 subTimeline 中已有的 iopv 值
			for (const auto& tp : subTimeline)
			{
				if (tp.iopv > 0)
				{
					visMax = (std::max)(visMax, tp.iopv);
					visMin = (std::min)(visMin, tp.iopv);
				}
			}
			// 额外纳入 realtimeData.iopv（当前实时净值），避免 FetchTimeline 刷新后
			// 数据库缓存合并尚未来得及恢复 iopv 时，Y 轴范围不包含净值导致来回跳动
			if (ctx.realtimeData.iopv > 0)
			{
				visMax = (std::max)(visMax, ctx.realtimeData.iopv);
				visMin = (std::min)(visMin, ctx.realtimeData.iopv);
			}
		}
		if (visMin == (std::numeric_limits<STOCK::Price>::max)() || visMax <= visMin)
		{
			STOCK::Price priceLimit = ctx.realtimeData.priceLimit;
			visMax = ctx.realtimeData.prevClosePrice + priceLimit;
			visMin = ctx.realtimeData.prevClosePrice - priceLimit;
		}
		const double DIV_COUNT = (m_viewMode >= UI_VIEW_MIN5_KLINE) ? 4.0 : 6.0;
		const double MIN_STEP = 0.001;
		double axisMin, axisMax, niceStep;
		CStockIndicator::CalcNiceAxisRange(visMin, visMax, DIV_COUNT, MIN_STEP, axisMin, axisMax, niceStep);
		ctx.maxPrice = axisMax; ctx.minPrice = axisMin;
		ctx.niceStep = niceStep;
		ctx.unitY = ctx.priceChartHeight / (ctx.maxPrice - ctx.minPrice);
	}

	memDC.SaveDC();
	memDC.OffsetViewportOrg(stockListWidth + yAxisWidth, 0);

	CTimelineChart::HoverState tlHover;
	tlHover.viewMode = m_viewMode;
	tlHover.isHoveringVolume = m_isHoveringVolume;
	tlHover.hoveredBarIndex = m_hoveredBarIndex;
	tlHover.hoveredData = m_hoveredData;
	tlHover.hoverMa1 = m_hoverMa1; tlHover.hoverMa5 = m_hoverMa5;
	tlHover.hoverMa10 = m_hoverMa10; tlHover.hoverMa20 = m_hoverMa20;
	tlHover.hoverPrevMa1 = m_hoverPrevMa1; tlHover.hoverPrevMa5 = m_hoverPrevMa5;
	tlHover.hoverPrevMa10 = m_hoverPrevMa10; tlHover.hoverPrevMa20 = m_hoverPrevMa20;
	tlHover.hoverTip = m_hoverTip;
	tlHover.timelinePriceTitleTip = m_timelinePriceTitleTip;
	tlHover.timelineVolumeTitleTip = m_timelineVolumeTitleTip;
	tlHover.timelineMacdTitleTip = m_timelineMacdTitleTip;
	tlHover.timelineKdjTitleTip = m_timelineKdjTitleTip;
	tlHover.timelineWrTitleTip = m_timelineWrTitleTip;
	tlHover.timelineRsiTitleTip = m_timelineRsiTitleTip;
	tlHover.showMA = m_showMA;
	tlHover.showBollBands = m_showBollBands;
	tlHover.showTrendView = m_showTrendView;
	tlHover.showChipPeak = m_showChipPeak;
	tlHover.expandedMode = m_expandedMode;
	tlHover.timelineScrollOffset = m_timelineScrollOffset;
	tlHover.timelineVisibleCount = m_timelineVisibleCount;
	tlHover.timelineLastTotalPoints = m_timelineLastTotalPoints;
	tlHover.stockId = m_stock_id;
	tlHover.mousePos = m_mousePos;

	m_timelineChart.DrawTimelineHeader(memDC, ctx, tlHover);
	m_timelineChart.DrawTradingDayBands(memDC, ctx, tlHover);
	m_timelineChart.DrawTimelineGridAndLines(memDC, ctx, tlHover);
	m_timelineChart.DrawPriceChartArea(memDC, ctx, origPriceTop, priceChartHeight, tlHover);
	if (volumeChartHeight > 0)
	{
		CIndicatorChart::HoverState volHover;
		volHover.isHoveringVolume = m_isHoveringVolume;
		volHover.hoveredBarIndex = m_hoveredBarIndex;
		volHover.viewMode = m_viewMode;
		volHover.timelineVolumeTitleTip = m_timelineVolumeTitleTip;
		// 日K界面仍显示成交量图；分时/5分/30分显示实时净流入图
		if (m_viewMode == UI_VIEW_DAY_KLINE)
			m_indicatorChart.DrawVolumeChartArea(memDC, ctx, origVolTop, volumeChartHeight, false, volHover);
		else
			m_indicatorChart.DrawNetInflowChartArea(memDC, ctx, origVolTop, volumeChartHeight, false, volHover);
	}
	{
		CIndicatorChart::HoverState macdHover;
		macdHover.viewMode = m_viewMode;
		macdHover.timelineMacdTitleTip = m_timelineMacdTitleTip;
		macdHover.hoveredBarIndex = m_hoveredBarIndex;
		m_indicatorChart.DrawMacdChartArea(memDC, ctx, origIndicatorTop, macdChartHeightEff, m_timelineMacdTitleTip, macdHover);
	}
	if (m_showKdjChart)
	{
		CIndicatorChart::HoverState indicatorHover;
		indicatorHover.isHoveringVolume = m_isHoveringVolume;
		indicatorHover.hoveredBarIndex = m_hoveredBarIndex;
		indicatorHover.viewMode = m_viewMode;
		indicatorHover.timelineKdjTitleTip = m_timelineKdjTitleTip;
		indicatorHover.timelineWrTitleTip = m_timelineWrTitleTip;
		indicatorHover.timelineRsiTitleTip = m_timelineRsiTitleTip;
		indicatorHover.timelineVolumeTitleTip = m_timelineVolumeTitleTip;
		auto indicatorType = static_cast<CIndicatorChart::TimelineIndicator>(m_timelineIndicator);
		m_indicatorChart.DrawIndicatorChartArea(memDC, ctx, origKdjTop, kdjChartHeight, true, indicatorType, indicatorHover);
	}
	m_indicatorChart.DrawTimeLabels(memDC, ctx);
	m_timelineChart.DrawTimelineHoverOverlay(memDC, ctx, tlHover);

	memDC.RestoreDC(-1);
	ApplySignalColors(tlHover.bollSignalColor, tlHover.macdSignalColor, tlHover.kdjSignalColor,
		tlHover.wrSignalColor, tlHover.rsiSignalColor, tlHover.maSignalColor);

	if (m_showTickDetail)
		m_orderBookPanel.DrawTickDetail(memDC, chartWidth, g.w,
			h - headerHeight - indexBarHeight - singleBarHeight, m_orderBook);
	else if (m_showChipPeak)
		m_chipPeakPanel.Draw(memDC, chartWidth, g.w, h - headerHeight - indexBarHeight - singleBarHeight,
			realtimeData, chipData, timelinePoint, m_viewMode);
	else
		m_orderBookPanel.Draw(memDC, chartWidth, g.w, h - headerHeight - indexBarHeight - singleBarHeight,
			m_orderBook, klineData, m_viewMode);
}
// ==================== OnPaint 子函数实现 ====================

PaintGeom CFloatingWnd::CalcPaintGeom(int w, int h)
{
	PaintGeom g;
	g.w = w; g.h = h; g.x = 0; g.y = 0;
	g.isIndex = (GetStockPriority(m_stock_id) < 200);
	g.isIndexKLine = g.isIndex && m_viewMode >= UI_VIEW_MIN5_KLINE;
	g.splitTimelineMode = (m_viewMode == UI_VIEW_TIMELINE);
	g.stockListWidth = (m_showStockList && !g.splitTimelineMode) ? g_data.RDPI(65) : 0;
	g.orderBookWidth = g.isIndexKLine ? 0 : ORDER_BOOK_WIDTH;
	g.chartWidth = w - g.orderBookWidth;
	g.yAxisWidth = g_data.RDPI(priceWidth);
	g.headerHeight = g_data.RDPI(26);
	g.xAxisLabelHeight = g_data.RDPI(20);
	g.singleBarHeight = g_data.RDPI(20);
	g.relatedBarHeight = g.singleBarHeight * 2;   // 关联股票栏高度翻倍（以中心为0轴绘制）
	g.indexBarHeight = g.singleBarHeight;
	int chartArea = h - g.headerHeight - g.relatedBarHeight - g.xAxisLabelHeight - g.indexBarHeight;
	if (m_expandedMode)
	{
		g.priceChartHeight = chartArea * 3 / 5;
		g.macdChartHeight = chartArea / 5;
		g.kdjChartHeight = chartArea / 5;
		g.volumeChartHeight = 0;
	}
	else
	{
		g.priceChartHeight = chartArea * 2 / 5;
		if (m_showKdjChart)
		{
			g.macdChartHeight = chartArea / 5;
			g.kdjChartHeight = chartArea / 5;
			g.volumeChartHeight = chartArea / 5;
		}
		else
		{
			// KDJ隐藏时下方只剩净流入和MACD两幅图，各占价格图下方区域的一半（3/10）
			g.macdChartHeight = chartArea * 3 / 10;
			g.kdjChartHeight = 0;
			g.volumeChartHeight = chartArea * 3 / 10;
		}
	}
	g.priceChartTop = g.headerHeight + g.relatedBarHeight;
	return g;
}

PaintData CFloatingWnd::LoadPaintData()
{
	PaintData d;
	std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
	auto stockData = g_data.GetStockData(m_stock_id);
	if (!stockData)
		return d;

	d.realtimeData = stockData->info;
	d.chipData = stockData->chipDistribution;
	m_orderBook.UpdateFromStockInfo(d.realtimeData);
	m_orderBook.RefreshTransCache();

	auto convertKLine = [&](const std::vector<STOCK::KLinePoint>& src, bool daily)
		{
			for (const auto& kp : src)
			{
				STOCK::TimelinePoint tp;
				if (daily)
				{
					tp.time = (kp.day.length() >= 10) ? kp.day.substr(5, 5) : kp.day;
					tp.fullTime = kp.day;
				}
				else
				{
					auto spacePos = kp.day.find(' ');
					if (spacePos != std::string::npos && kp.day.length() > spacePos + 5)
						tp.time = kp.day.substr(spacePos + 1, 5);
					else if (kp.day.length() >= 5 && kp.day[2] == ':')
						tp.time = kp.day.substr(0, 5);
					else
						tp.time = kp.day;
					tp.fullTime = kp.day;
				}
				tp.price = kp.close;
				tp.openPrice = kp.open;
				tp.averagePrice = kp.close;
				tp.volume = kp.volume;
				tp.amount = static_cast<STOCK::Amount>(kp.volume) * kp.close;
				d.timelinePoint.push_back(tp);
			}
		};

	if (m_viewMode == UI_VIEW_DAY_KLINE)
	{
		auto klineObj = stockData->getKLineData();
		if (klineObj) { d.klineData = klineObj->data; convertKLine(d.klineData, true); }
	}
	else if (m_viewMode == UI_VIEW_MIN5_KLINE)
	{
		auto obj = stockData->getMin5KLineData();
		if (obj) { d.klineData = obj->data; convertKLine(d.klineData, false); }
	}
	else if (m_viewMode == UI_VIEW_MIN30_KLINE)
	{
		auto obj = stockData->getMin30KLineData();
		if (obj) { d.klineData = obj->data; convertKLine(d.klineData, false); }
	}
	else
	{
		auto timelineData = stockData->getTimelineData();
		if (timelineData) d.timelinePoint = timelineData->data;
		auto klineObj = stockData->getKLineData();
		if (klineObj) d.klineData = klineObj->data;
	}
	d.callAuctionData = stockData->callAuctionData;
	return d;
}

void CFloatingWnd::PositionUIButtons(const PaintGeom& g)
{
	const int titleH = g_data.RDPI(16);
	int origVolTop = g.priceChartTop + g.priceChartHeight;
	int origIndicatorTop = origVolTop + g.volumeChartHeight;
	// KDJ隐藏时MACD图会向下占满原KDJ区域：MACD按钮占上半，KDJ按钮占下半
	int macdEffH = m_showKdjChart ? g.macdChartHeight : (g.macdChartHeight + g.kdjChartHeight);
	int btnW = g.yAxisWidth - g_data.RDPI(4);
	int btnX = g.stockListWidth + g_data.RDPI(2);
	int btnGap = g_data.RDPI(1);

	// MA/BL/MACD 在 MACD 区域
	int macdAreaTop = origIndicatorTop + titleH;
	int macdAreaBottom = origIndicatorTop + macdEffH;
	int macdAreaH = max(1, macdAreaBottom - macdAreaTop);
	int macdGroupH = m_showKdjChart ? macdAreaH : max(1, macdAreaH / 2);
	int macdBtnH = max(g_data.RDPI(16), (macdGroupH - btnGap * 2) / 3);
	// 分时界面分屏时，图表区左侧的指标按钮会压住30分钟列，全部隐藏
	bool showChartBtns = !g.splitTimelineMode;
	SafeSetWindowPos(m_btnMA, btnX, macdAreaTop, btnW, macdBtnH);
	SafeSetWindowPos(m_btnBoll, btnX, macdAreaTop + macdBtnH + btnGap, btnW, macdBtnH);
	SafeSetWindowPos(m_btnIndicatorMACD, btnX, macdAreaTop + (macdBtnH + btnGap) * 2, btnW, macdBtnH);
	SafeShowWindow(m_btnMA, showChartBtns);
	SafeShowWindow(m_btnBoll, showChartBtns);
	SafeShowWindow(m_btnIndicatorMACD, showChartBtns);

	// KDJ/W&R/RSI：KDJ显示时独占其区域；隐藏时占用MACD区域下半部分
	int kdjAreaTop = m_showKdjChart
		? (origIndicatorTop + g.macdChartHeight + titleH)
		: (macdAreaTop + macdAreaH / 2);
	int kdjAreaBottom = m_showKdjChart
		? (origIndicatorTop + g.macdChartHeight + g.kdjChartHeight)
		: macdAreaBottom;
	int kdjAreaH = max(1, kdjAreaBottom - kdjAreaTop);
	int kdjBtnH = max(g_data.RDPI(16), (kdjAreaH - btnGap * 2) / 3);
	int btn4Y = kdjAreaTop;
	int btn5Y = btn4Y + kdjBtnH + btnGap;
	int btn6Y = min(btn5Y + kdjBtnH + btnGap, kdjAreaBottom - kdjBtnH);
	SafeSetWindowPos(m_btnIndicatorKDJ, btnX, btn4Y, btnW, kdjBtnH);
	SafeSetWindowPos(m_btnIndicatorWR, btnX, btn5Y, btnW, kdjBtnH);
	SafeSetWindowPos(m_btnIndicatorRSI, btnX, btn6Y, btnW, kdjBtnH);
	SafeShowWindow(m_btnIndicatorKDJ, showChartBtns);
	SafeShowWindow(m_btnIndicatorWR, showChartBtns);
	SafeShowWindow(m_btnIndicatorRSI, showChartBtns);
	SafeShowWindow(m_btnIndicatorCJL, false);
	m_btnIndicatorMACD.Invalidate();

	int closeBtnW = g_data.RDPI(20);
	int closeBtnH = g_data.RDPI(18);
	int headerBtnTop = g_data.RDPI(2);
	// 顶部按钮统一靠右
	SafeSetWindowPos(m_btnClose, g.w - closeBtnW, headerBtnTop, closeBtnW, closeBtnH);
	SafeSetWindowPos(m_btnKLine, g.w - closeBtnW * 2 - g_data.RDPI(40), headerBtnTop, g_data.RDPI(40), g_data.RDPI(22));
	SafeSetWindowPos(m_btnMin30KLine, g.w - closeBtnW * 2 - g_data.RDPI(40) * 2, headerBtnTop, g_data.RDPI(40), g_data.RDPI(22));
	SafeSetWindowPos(m_btnMin5KLine, g.w - closeBtnW * 2 - g_data.RDPI(40) * 3, headerBtnTop, g_data.RDPI(40), g_data.RDPI(22));
	SafeSetWindowPos(m_btnTimeLine, g.w - closeBtnW * 2 - g_data.RDPI(40) * 4, headerBtnTop, g_data.RDPI(40), g_data.RDPI(22));

	// 筹码峰/盘口按钮定位
	int obTitleH = g_data.RDPI(16);
	int obBtnW = g_data.RDPI(34);
	int obBtnH = min(obTitleH, g_data.RDPI(16));
	int obBtnTop = g.headerHeight + g.singleBarHeight + (obTitleH - obBtnH) / 2;   // 与盘口标题栏对齐（均幅区下方）
	bool showObBtns = !g.isIndexKLine;
	SafeSetWindowPos(m_btnChipPeak, g.w - obBtnW, obBtnTop, obBtnW, obBtnH);
	SafeShowWindow(m_btnChipPeak, showObBtns);
	SafeSetWindowPos(m_btnTickDetail, g.w - obBtnW * 2, obBtnTop, obBtnW, obBtnH);
	SafeShowWindow(m_btnTickDetail, showObBtns);
	SafeSetWindowPos(m_btnOrderBook, g.w - obBtnW * 3, obBtnTop, obBtnW, obBtnH);
	SafeShowWindow(m_btnOrderBook, showObBtns);
}

void CFloatingWnd::DrawStatusBars(CDC& memDC, const PaintGeom& g)
{
	// 关联股票栏
	int relatedBarY = g.headerHeight;
	// 左侧图表区整块填充；右侧盘口列只填充均幅区所在的上半行，
	// 下半行留给盘口标题栏，使其紧贴均幅区下方（不出现空白）
	const int obColumnW = g.w - g.chartWidth;
	memDC.FillSolidRect(0, relatedBarY, g.chartWidth, g.relatedBarHeight, RGB(240, 240, 240));
	if (obColumnW > 0)
		memDC.FillSolidRect(g.chartWidth, relatedBarY, obColumnW, g.singleBarHeight, RGB(240, 240, 240));
	memDC.SetBkMode(TRANSPARENT);
	m_statusBarPanel.DrawRelatedStatusBar(memDC, g.w, relatedBarY, g.relatedBarHeight, m_stock_id, m_viewMode);

	std::vector<std::wstring> relatedCodes = g_data.GetRelatedStockCodes(m_stock_id);
	bool isRelatedMode = !relatedCodes.empty();
	if (isRelatedMode)
	{
		int avgAreaWidth = g_data.RDPI(128);
		int avgAreaX = g.w - avgAreaWidth - 2;
		const int lineOffsets[] = { avgAreaWidth / 4, avgAreaWidth / 2, avgAreaWidth * 3 / 4 };
		CPen pen(PS_SOLID, 1, RGB(180, 180, 180));
		CPen* pOldPen = memDC.SelectObject(&pen);
		for (int off : lineOffsets)
		{
			int midX = avgAreaX + off;
			memDC.MoveTo(midX, relatedBarY);
			memDC.LineTo(midX, relatedBarY + g.singleBarHeight);   // 均幅区域保持原来单行高度
		}
		memDC.SelectObject(pOldPen);
		pen.DeleteObject();
	}

	// 底部系统状态栏
	int bottomBarY = g.h - g.indexBarHeight;
	memDC.FillSolidRect(0, bottomBarY, g.w, g.indexBarHeight, RGB(240, 240, 240));
	memDC.SetBkMode(TRANSPARENT);
	m_statusBarPanel.DrawSystemStatusBar(memDC, g.w, bottomBarY, g.singleBarHeight);
}

void CFloatingWnd::DrawOverviewView(CDC& memDC, int w, int h)
{
	const int headerH = g_data.RDPI(26);
	CSize textSize = memDC.GetTextExtent(_T("Ay"));
	const int statusBarHeight = textSize.cy + g_data.RDPI(6);

	auto stockCodes = g_data.m_setting_data.m_stock_codes;
	int indexCount = 0;
	{
		std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
		for (const auto& code : stockCodes)
		{
			auto stockData = g_data.GetStockData(code);
			if (stockData && stockData->info.is_ok && GetStockPriority(code) < 200)
				indexCount++;
		}
	}
	const int indexSectionHeight = indexCount > 0 ? g_data.RDPI(56) : 0;
	int totalRows = (int)stockCodes.size() - indexCount;
	int totalTableH = headerH + totalRows * headerH;
	int availableHeight = h - headerH - statusBarHeight - indexSectionHeight;
	int maxScrollOffset = max(0, totalTableH - availableHeight);
	if (m_vScrollOffset < 0) m_vScrollOffset = 0;
	if (m_vScrollOffset > maxScrollOffset) m_vScrollOffset = maxScrollOffset;

	if (indexCount > 0)
	{
		std::vector<std::pair<std::wstring, STOCK::StockInfo>> indices;
		std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
		for (const auto& code : stockCodes)
		{
			auto stockData = g_data.GetStockData(code);
			if (stockData && stockData->info.is_ok && GetStockPriority(code) < 200)
				indices.push_back({ code, stockData->info });
		}
		m_overviewPanel.DrawIndexSection(memDC, 0, headerH, w, indices);
	}

	int tableTop = headerH + indexSectionHeight + 3;
	int tableHeight = h - tableTop - statusBarHeight;
	m_overviewPanel.DrawOverviewTable(memDC, 0, tableTop, w, tableHeight, m_vScrollOffset, h, m_overviewRows);
}

void CFloatingWnd::DrawAuctionView(CDC& memDC, const PaintGeom& g, const PaintData& d)
{
	// 局部别名，直接搬原始 OnPaint 代码
	int w = g.w, h = g.h;
	int priceChartTop = g.priceChartTop;
	int priceChartHeight = g.priceChartHeight;
	int macdChartHeight = g.macdChartHeight;
	int kdjChartHeight = g.kdjChartHeight;
	int volumeChartHeight = g.volumeChartHeight;
	int headerHeight = g.headerHeight;
	int relatedBarHeight = g.relatedBarHeight;
	int indexBarHeight = g.indexBarHeight;
	int yAxisWidth = g.yAxisWidth;
	int stockListWidth = g.stockListWidth;
	int chartWidth = g.chartWidth;
	bool isIndexKLine = g.isIndexKLine;
	const auto& realtimeData = d.realtimeData;
	const auto& klineData = d.klineData;
	const auto& timelinePoint = d.timelinePoint;
	const auto& callAuctionData = d.callAuctionData;
	const auto& chipData = d.chipData;

	// 竞价模式：主图价格和副图成交量各占一半
	int totalChartHeight = priceChartHeight + macdChartHeight + kdjChartHeight + volumeChartHeight;
	int halfChartHeight = totalChartHeight / 2;
	const int titleH = g_data.RDPI(16);
	int origPriceTop = priceChartTop;
	int origVolTop = priceChartTop + halfChartHeight;

	TimelineDrawContext ctx;
	ctx.chartLeft = stockListWidth + yAxisWidth;
	ctx.chartWidth = chartWidth - stockListWidth - yAxisWidth;
	ctx.windowWidth = w;
	ctx.chartHeight = h;
	ctx.priceChartTop = origPriceTop + titleH;
	ctx.priceChartHeight = halfChartHeight - titleH;
	ctx.volumeChartTop = origVolTop + titleH;
	ctx.volumeChartHeight = halfChartHeight - titleH;
	ctx.macdChartTop = origVolTop + titleH;
	ctx.macdChartHeight = halfChartHeight - titleH;
	ctx.positionY = origVolTop + halfChartHeight + g_data.RDPI(2);
	ctx.realtimeData = realtimeData;
	ctx.startIndex = 0;
	ctx.visibleCount = 0;
	ctx.klineData = &klineData;

	// Y轴范围基于集合竞价数据
	STOCK::Price visMax = callAuctionData.matchPrice;
	STOCK::Price visMin = callAuctionData.matchPrice;
	for (const auto& snap : callAuctionData.snapshots)
	{
		if (snap.matchPrice > 0)
		{
			visMax = (std::max)(visMax, snap.matchPrice);
			visMin = (std::min)(visMin, snap.matchPrice);
		}
	}
	STOCK::Price refPrice = callAuctionData.prevClosePrice > 0 ? callAuctionData.prevClosePrice : realtimeData.prevClosePrice;
	if (refPrice > 0)
	{
		if (visMax <= 0) visMax = refPrice;
		if (visMin <= 0 || visMin == visMax) visMin = refPrice;
	}
	if (visMax <= visMin)
	{
		if (refPrice > 0)
		{
			visMax = refPrice * 1.02;
			visMin = refPrice * 0.98;
		}
		else
		{
			visMax = 10.0;
			visMin = 9.8;
		}
	}

	const double DIV_COUNT = 6.0;
	const double MIN_STEP = 0.001;
	double axisMin, axisMax, niceStep;
	CStockIndicator::CalcNiceAxisRange(visMin, visMax, DIV_COUNT, MIN_STEP, axisMin, axisMax, niceStep);
	ctx.maxPrice = axisMax;
	ctx.minPrice = axisMin;
	ctx.niceStep = niceStep;
	ctx.unitY = ctx.priceChartHeight / (ctx.maxPrice - ctx.minPrice);

	std::vector<STOCK::TimelinePoint> emptyTimeline;
	ctx.timelinePoint = &emptyTimeline;
	ctx.fullTimeline = &emptyTimeline;

	memDC.SaveDC();
	memDC.OffsetViewportOrg(stockListWidth + yAxisWidth, 0);

	CTimelineChart::HoverState tlHover;
	tlHover.viewMode = m_viewMode;
	tlHover.isHoveringVolume = m_isHoveringVolume;
	tlHover.hoveredBarIndex = m_hoveredBarIndex;
	tlHover.hoveredData = m_hoveredData;
	tlHover.hoverMa1 = m_hoverMa1; tlHover.hoverMa5 = m_hoverMa5;
	tlHover.hoverMa10 = m_hoverMa10; tlHover.hoverMa20 = m_hoverMa20;
	tlHover.hoverPrevMa1 = m_hoverPrevMa1; tlHover.hoverPrevMa5 = m_hoverPrevMa5;
	tlHover.hoverPrevMa10 = m_hoverPrevMa10; tlHover.hoverPrevMa20 = m_hoverPrevMa20;
	tlHover.hoverTip = m_hoverTip;
	tlHover.timelinePriceTitleTip = m_timelinePriceTitleTip;
	tlHover.timelineVolumeTitleTip = m_timelineVolumeTitleTip;
	tlHover.timelineMacdTitleTip = m_timelineMacdTitleTip;
	tlHover.timelineKdjTitleTip = m_timelineKdjTitleTip;
	tlHover.timelineWrTitleTip = m_timelineWrTitleTip;
	tlHover.timelineRsiTitleTip = m_timelineRsiTitleTip;
	tlHover.showMA = m_showMA;
	tlHover.showBollBands = m_showBollBands;
	tlHover.showTrendView = m_showTrendView;
	tlHover.showChipPeak = m_showChipPeak;
	tlHover.expandedMode = m_expandedMode;
	tlHover.timelineScrollOffset = m_timelineScrollOffset;
	tlHover.timelineVisibleCount = m_timelineVisibleCount;
	tlHover.timelineLastTotalPoints = m_timelineLastTotalPoints;
	tlHover.stockId = m_stock_id;
	tlHover.mousePos = m_mousePos;

	m_timelineChart.DrawTimelineHeader(memDC, ctx, tlHover);
	m_callAuctionChart.Draw(memDC, ctx, callAuctionData);

	m_timelineChart.DrawPriceChartArea(memDC, ctx, origPriceTop, halfChartHeight, tlHover);
	{
		CIndicatorChart::HoverState volHover;
		volHover.isHoveringVolume = m_isHoveringVolume;
		volHover.hoveredBarIndex = m_hoveredBarIndex;
		volHover.viewMode = m_viewMode;
		volHover.timelineVolumeTitleTip = m_timelineVolumeTitleTip;
		m_indicatorChart.DrawVolumeChartArea(memDC, ctx, origVolTop, halfChartHeight, false, volHover);
	}

	memDC.RestoreDC(-1);

	// 按钮定位
	{
		int closeBtnW = g_data.RDPI(20);
		int closeBtnH = g_data.RDPI(18);
		int top = g_data.RDPI(2);
		SafeSetWindowPos(m_btnClose, w - closeBtnW, top, closeBtnW, closeBtnH);
		SafeSetWindowPos(m_btnKLine, w - closeBtnW * 2 - g_data.RDPI(40), top, g_data.RDPI(40), g_data.RDPI(22));
		SafeSetWindowPos(m_btnMin30KLine, w - closeBtnW * 2 - g_data.RDPI(40) * 2, top, g_data.RDPI(40), g_data.RDPI(22));
		SafeSetWindowPos(m_btnMin5KLine, w - closeBtnW * 2 - g_data.RDPI(40) * 3, top, g_data.RDPI(40), g_data.RDPI(22));
		SafeSetWindowPos(m_btnTimeLine, w - closeBtnW * 2 - g_data.RDPI(40) * 4, top, g_data.RDPI(40), g_data.RDPI(22));
	}
	{
		int obTitleH = g_data.RDPI(16);
		int obBtnW = g_data.RDPI(34);
		int obBtnH = min(obTitleH, g_data.RDPI(16));
		int obBtnTop = headerHeight + g.singleBarHeight + (obTitleH - obBtnH) / 2;   // 与盘口标题栏对齐（均幅区下方）
		bool showObBtns = !isIndexKLine;
		SafeSetWindowPos(m_btnChipPeak, w - obBtnW, obBtnTop, obBtnW, obBtnH);
		SafeShowWindow(m_btnChipPeak, showObBtns);
		SafeSetWindowPos(m_btnTickDetail, w - obBtnW * 2, obBtnTop, obBtnW, obBtnH);
		SafeShowWindow(m_btnTickDetail, showObBtns);
		SafeSetWindowPos(m_btnOrderBook, w - obBtnW * 3, obBtnTop, obBtnW, obBtnH);
		SafeShowWindow(m_btnOrderBook, showObBtns);
	}
	SafeShowWindow(m_btnMA, false);
	SafeShowWindow(m_btnBoll, false);
	SafeShowWindow(m_btnIndicatorMACD, false);
	SafeShowWindow(m_btnIndicatorCJL, false);
	SafeShowWindow(m_btnIndicatorKDJ, false);
	SafeShowWindow(m_btnIndicatorWR, false);
	SafeShowWindow(m_btnIndicatorRSI, false);

	if (!isIndexKLine)
	{
		// 盘口标题栏紧贴均幅区下方，内容区高度按单行栏高计算
		m_orderBookPanel.Draw(memDC, chartWidth, w, h - headerHeight - indexBarHeight - g.singleBarHeight, m_orderBook, klineData, m_viewMode);
	}
}

void CFloatingWnd::DrawSplitTimeline(CDC& memDC, const PaintGeom& g, const PaintData& d)
{
	// 局部别名
	int w = g.w, h = g.h;
	int headerHeight = g.headerHeight;
	int relatedBarHeight = g.relatedBarHeight;
	int indexBarHeight = g.indexBarHeight;
	int xAxisLabelHeight = g.xAxisLabelHeight;
	int yAxisWidth = g.yAxisWidth;
	int chartWidth = g.chartWidth;
	const auto& realtimeData = d.realtimeData;
	const auto& klineData = d.klineData;
	auto timelinePoint = d.timelinePoint;

	CStockIndicator::CalcAllRollingAvgPrices(timelinePoint);

	std::vector<STOCK::TimelinePoint> min30Points;
	std::vector<STOCK::KLinePoint> min30KLine;
	std::vector<STOCK::TimelinePoint> min5Points;
	std::vector<STOCK::KLinePoint> min5KLine;
	{
		std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
		auto stockData = g_data.GetStockData(m_stock_id);
		if (stockData)
		{
			auto min30Obj = stockData->getMin30KLineData();
			if (min30Obj)
			{
				min30KLine = min30Obj->data;
				min30Points = ConvertKLineToTimelinePoints(min30KLine);
			}
			auto min5Obj = stockData->getMin5KLineData();
			if (min5Obj)
			{
				min5KLine = min5Obj->data;
				min5Points = ConvertKLineToTimelinePoints(min5KLine);
			}
		}
	}
	CStockIndicator::CalcAllRollingAvgPrices(min30Points);
	CStockIndicator::CalcAllRollingAvgPrices(min5Points);

	const SplitTimelineColumns cols = CalcSplitTimelineColumns(chartWidth);

	int splitTotalPoints = static_cast<int>(timelinePoint.size());
	int splitVisibleCount = min(s_timeLineCount, splitTotalPoints);
	m_timelineLastTotalPoints = splitTotalPoints;
	// 分时列使用独立滚动偏移（-1=自动跟随末尾）
	{
		int maxOffset2 = max(0, splitTotalPoints - splitVisibleCount);
		int prevMax2 = max(0, m_splitLastTotalPoints[2] - splitVisibleCount);
		bool wasAtLatest2 = (m_splitScrollOffset[2] < 0 || m_splitScrollOffset[2] >= prevMax2);
		if (wasAtLatest2) m_splitScrollOffset[2] = maxOffset2;
		m_splitLastTotalPoints[2] = splitTotalPoints;
	}
	int splitStartIndex = max(0, min(m_splitScrollOffset[2], max(0, splitTotalPoints - splitVisibleCount)));

	int total5 = static_cast<int>(min5Points.size());
	int visible5 = min(s_5minCount, total5);
	// 5分钟列使用独立滚动偏移
	{
		int maxOffset5 = max(0, total5 - visible5);
		int prevMax5 = max(0, m_splitLastTotalPoints[1] - visible5);
		bool wasAtLatest5 = (m_splitScrollOffset[1] < 0 || m_splitScrollOffset[1] >= prevMax5);
		if (wasAtLatest5) m_splitScrollOffset[1] = maxOffset5;
		m_splitLastTotalPoints[1] = total5;
	}
	int startIndex5 = max(0, min(m_splitScrollOffset[1], max(0, total5 - visible5)));

	int total30 = static_cast<int>(min30Points.size());
	int visible30 = min(s_30minCount, total30);
	// 30分钟列使用独立滚动偏移
	{
		int maxOffset30 = max(0, total30 - visible30);
		int prevMax30 = max(0, m_splitLastTotalPoints[0] - visible30);
		bool wasAtLatest30 = (m_splitScrollOffset[0] < 0 || m_splitScrollOffset[0] >= prevMax30);
		if (wasAtLatest30) m_splitScrollOffset[0] = maxOffset30;
		m_splitLastTotalPoints[0] = total30;
	}
	int startIndex30 = max(0, min(m_splitScrollOffset[0], max(0, total30 - visible30)));

	{
		TimelineDrawContext headerCtx;
		headerCtx.windowWidth = w;
		headerCtx.realtimeData = realtimeData;
		CTimelineChart::HoverState headerHover;
		headerHover.viewMode = m_viewMode;
		headerHover.stockId = m_stock_id;
		m_timelineChart.DrawTimelineHeader(memDC, headerCtx, headerHover);
	}

	CTimelineChart::HoverState left30Hover, mid5Hover, rightHover;
	auto initHover = [&](CTimelineChart::HoverState& hs, UIViewMode mode, bool withData)
		{
			hs.viewMode = mode;
			hs.showMA = m_showMA;
			hs.showBollBands = m_showBollBands;
			hs.showTrendView = m_showTrendView;
			hs.showChipPeak = m_showChipPeak;
			hs.expandedMode = m_expandedMode;
			hs.timelineScrollOffset = m_timelineScrollOffset;
			hs.timelineVisibleCount = m_timelineVisibleCount;
			hs.timelineLastTotalPoints = m_timelineLastTotalPoints;
			hs.stockId = m_stock_id;
			hs.mousePos = m_mousePos;
			if (!withData)
				return;
			hs.isHoveringVolume = m_isHoveringVolume;
			hs.hoveredBarIndex = m_hoveredBarIndex;
			hs.hoveredData = m_hoveredData;
			hs.hoverMa1 = m_hoverMa1; hs.hoverMa5 = m_hoverMa5;
			hs.hoverMa10 = m_hoverMa10; hs.hoverMa20 = m_hoverMa20;
			hs.hoverPrevMa1 = m_hoverPrevMa1; hs.hoverPrevMa5 = m_hoverPrevMa5;
			hs.hoverPrevMa10 = m_hoverPrevMa10; hs.hoverPrevMa20 = m_hoverPrevMa20;
			hs.hoverTip = m_hoverTip;
			hs.timelinePriceTitleTip = m_timelinePriceTitleTip;
			hs.timelineVolumeTitleTip = m_timelineVolumeTitleTip;
			hs.timelineMacdTitleTip = m_timelineMacdTitleTip;
			hs.timelineKdjTitleTip = m_timelineKdjTitleTip;
			hs.timelineWrTitleTip = m_timelineWrTitleTip;
			hs.timelineRsiTitleTip = m_timelineRsiTitleTip;
		};
	initHover(left30Hover, UI_VIEW_MIN30_KLINE, m_hoveredHalf == 0);
	initHover(mid5Hover, UI_VIEW_MIN5_KLINE, m_hoveredHalf == 1);
	initHover(rightHover, UI_VIEW_TIMELINE, m_hoveredHalf == 2);

	if (visible30 > 0)
	{
		DrawTimelineColumn(memDC, realtimeData, min30Points, &min30KLine,
			m_min30SplitModel, m_min30SplitModelLoaded, m_min30SplitModelDataSize, m_min30SplitModelViewMode,
			UI_VIEW_MIN30_KLINE, cols.x[0], cols.w[0], yAxisWidth, startIndex30, visible30,
			left30Hover, headerHeight, relatedBarHeight, xAxisLabelHeight, indexBarHeight, h,
			PriceTitleMode::CurrentOnly);
	}

	if (visible5 > 0)
	{
		DrawTimelineColumn(memDC, realtimeData, min5Points, &min5KLine,
			m_min5SplitModel, m_min5SplitModelLoaded, m_min5SplitModelDataSize, m_min5SplitModelViewMode,
			UI_VIEW_MIN5_KLINE, cols.x[1], cols.w[1], yAxisWidth, startIndex5, visible5,
			mid5Hover, headerHeight, relatedBarHeight, xAxisLabelHeight, indexBarHeight, h,
			PriceTitleMode::AverageOnly);
	}

	DrawTimelineColumn(memDC, realtimeData, timelinePoint, &klineData,
		m_indicatorModel, m_indicatorLoaded, m_lastIndicatorDataSize, m_lastIndicatorViewMode,
		UI_VIEW_TIMELINE, cols.x[2], cols.w[2], yAxisWidth, splitStartIndex, splitVisibleCount,
		rightHover, headerHeight, relatedBarHeight, xAxisLabelHeight, indexBarHeight, h,
		PriceTitleMode::IopvPremium);

	// 信号颜色跟随当前悬停列，未悬停时以分时列为准
	const CTimelineChart::HoverState& signalHover =
		(m_hoveredHalf == 0) ? left30Hover : (m_hoveredHalf == 1) ? mid5Hover : rightHover;
	ApplySignalColors(signalHover.bollSignalColor, signalHover.macdSignalColor, signalHover.kdjSignalColor,
		signalHover.wrSignalColor, signalHover.rsiSignalColor, signalHover.maSignalColor);

	SafeShowWindow(m_btnMA, false);
	SafeShowWindow(m_btnBoll, false);
	SafeShowWindow(m_btnIndicatorMACD, false);
	SafeShowWindow(m_btnIndicatorKDJ, false);
	SafeShowWindow(m_btnIndicatorWR, false);
	SafeShowWindow(m_btnIndicatorRSI, false);
	SafeShowWindow(m_btnIndicatorCJL, false);
	m_btnIndicatorMACD.Invalidate();
	m_btnIndicatorKDJ.Invalidate();
	m_btnIndicatorWR.Invalidate();
	m_btnIndicatorRSI.Invalidate();

	if (m_showTickDetail)
	{
		m_orderBookPanel.DrawTickDetail(memDC, chartWidth, w,
			h - headerHeight - indexBarHeight - g.singleBarHeight, m_orderBook);
	}
	else if (m_showChipPeak)
		m_chipPeakPanel.Draw(memDC, chartWidth, w, h - headerHeight - indexBarHeight - g.singleBarHeight, realtimeData, d.chipData, timelinePoint, m_viewMode);
	else
		m_orderBookPanel.Draw(memDC, chartWidth, w, h - headerHeight - indexBarHeight - g.singleBarHeight, m_orderBook, klineData, m_viewMode);
}

// 绘制分屏中的一列图表（走势图 + 成交量 + MACD + 可选的KDJ/W&R/RSI）
// columnX/columnWidth 为该列在窗口中的横向范围（含左侧Y轴留白），列内图形从 columnX + yAxisWidth 开始
void CFloatingWnd::DrawTimelineColumn(CDC& memDC, const STOCK::StockInfo& realtimeData,
	std::vector<STOCK::TimelinePoint>& fullPoints,
	const std::vector<STOCK::KLinePoint>* klineData,
	TechnicalIndicatorModel& indicatorModel,
	bool& modelLoaded, int& modelDataSize, UIViewMode& modelViewMode,
	UIViewMode viewMode,
	int columnX, int columnWidth, int yAxisWidth,
	int startIndex, int visibleCount,
	CTimelineChart::HoverState& hover,
	int headerHeight, int relatedBarHeight, int xAxisLabelHeight, int indexBarHeight,
	int windowHeight, PriceTitleMode titleMode)
{
	const int totalPoints = static_cast<int>(fullPoints.size());
	if (totalPoints <= 0)
		return;

	visibleCount = max(1, min(visibleCount, totalPoints));
	startIndex = max(0, min(startIndex, totalPoints - visibleCount));

	std::vector<STOCK::TimelinePoint> subTimeline(
		fullPoints.begin() + startIndex,
		fullPoints.begin() + startIndex + visibleCount);

	const int titleH = g_data.RDPI(16);
	int chartArea = windowHeight - headerHeight - relatedBarHeight - xAxisLabelHeight - indexBarHeight;
	int priceChartHeight, macdChartHeight, kdjChartHeight, volumeChartHeight;
	if (m_expandedMode)
	{
		priceChartHeight = chartArea * 3 / 5;
		macdChartHeight = chartArea / 5;
		kdjChartHeight = chartArea / 5;
		volumeChartHeight = 0;  // 放大模式不显示独立成交量图
	}
	else
	{
		priceChartHeight = chartArea * 2 / 5;
		macdChartHeight = chartArea / 5;
		kdjChartHeight = chartArea / 5;
		// KDJ隐藏时下方只剩净流入和MACD两幅图，各占下方区域的一半（3/10）
		volumeChartHeight = m_showKdjChart ? chartArea / 5 : chartArea * 3 / 10;
	}

	int origPriceTop = headerHeight + relatedBarHeight;
	int origVolTop = origPriceTop + priceChartHeight;
	int origIndicatorTop = origVolTop + volumeChartHeight;
	// KDJ/W&R/RSI图形区域隐藏时，MACD向下占满剩余区域，与净流入图各占下方一半
	int kdjChartHeightEff = m_showKdjChart ? kdjChartHeight : 0;
	int macdChartHeightEff = m_showKdjChart ? macdChartHeight
		: (windowHeight - indexBarHeight - xAxisLabelHeight - origIndicatorTop);
	int origKdjTop = origIndicatorTop + macdChartHeightEff;

	TimelineDrawContext ctx;
	ctx.chartLeft = columnX + yAxisWidth;
	ctx.chartWidth = max(1, columnWidth - yAxisWidth);
	ctx.windowWidth = columnX;  // 列内绘制不使用
	ctx.chartHeight = windowHeight;
	ctx.priceChartTop = origPriceTop + titleH;
	ctx.priceChartHeight = priceChartHeight - titleH;
	ctx.volumeChartTop = origVolTop + titleH;
	ctx.volumeChartHeight = volumeChartHeight - titleH;
	ctx.macdChartTop = origIndicatorTop + titleH;
	ctx.macdChartHeight = macdChartHeightEff - titleH;
	ctx.positionY = origKdjTop + kdjChartHeightEff + g_data.RDPI(2);
	ctx.realtimeData = realtimeData;
	ctx.timelinePoint = &subTimeline;
	ctx.fullTimeline = &fullPoints;
	ctx.startIndex = startIndex;
	ctx.visibleCount = visibleCount;
	// 分屏分时列固定15个槽位，数据不足时右侧留空；窄列只显示2个时间标签，避免挤在一起
	ctx.xAxisPoints = (titleMode == PriceTitleMode::IopvPremium) ? s_timeLineCount : ((viewMode >= UI_VIEW_MIN5_KLINE) ? 0 : visibleCount);
	ctx.xAxisLabelCount = (titleMode == PriceTitleMode::Default) ? 7 : 2;
	ctx.klineData = klineData;
	ctx.overlayKDJInMacd = m_overlayKDJInMacd;
	ctx.priceTitleMode = titleMode;

	// 技术指标模型缓存：序列长度/视图模式变化时才重算
	{
		bool sizeChanged = (totalPoints != modelDataSize);
		bool modeChanged = (viewMode != modelViewMode);
		static const std::vector<STOCK::KLinePoint> emptyKLine;
		if (!modelLoaded || sizeChanged || modeChanged || !indicatorModel.IsValid())
		{
			indicatorModel.UpdateAll(fullPoints, klineData ? *klineData : emptyKLine, viewMode);
			modelLoaded = true;
			modelDataSize = totalPoints;
			modelViewMode = viewMode;
		}
		ctx.indicatorModel = &indicatorModel;
	}

	// 使用完整数据中已计算好的MA值
	{
		const auto& lastPt = subTimeline.back();
		ctx.ma1 = lastPt.price;
		ctx.ma5 = lastPt.ma5;
		ctx.ma10 = lastPt.ma10;
		ctx.ma20 = lastPt.ma20;
		if (subTimeline.size() >= 2)
		{
			const auto& prevPt = subTimeline[subTimeline.size() - 2];
			ctx.prevMa1 = prevPt.price;
			ctx.prevMa5 = prevPt.ma5;
			ctx.prevMa10 = prevPt.ma10;
			ctx.prevMa20 = prevPt.ma20;
		}
	}

	// 计算整齐Y轴范围（与单列绘制保持一致）
	{
		STOCK::Price visMax = 0;
		STOCK::Price visMin = (std::numeric_limits<STOCK::Price>::max)();
		for (const auto& tp : subTimeline)
		{
			if (tp.price > 0)
			{
				visMax = (std::max)(visMax, tp.price);
				visMin = (std::min)(visMin, tp.price);
			}
			if (viewMode < UI_VIEW_MIN5_KLINE && tp.averagePrice > 0)
			{
				visMax = (std::max)(visMax, tp.averagePrice);
				visMin = (std::min)(visMin, tp.averagePrice);
			}
		}
		// K线模式：Y轴范围需要包含K线柱的high/low
		if (viewMode >= UI_VIEW_MIN5_KLINE && klineData)
		{
			for (int i = 0; i < visibleCount && (startIndex + i) < static_cast<int>(klineData->size()); i++)
			{
				const auto& kp = klineData->at(startIndex + i);
				if (kp.high > 0)
					visMax = (std::max)(visMax, kp.high);
				if (kp.low > 0)
					visMin = (std::min)(visMin, kp.low);
			}
		}
		// 开启BOLL时把可见区间的布林上下轨纳入Y轴范围
		if (m_showBollBands && ctx.indicatorModel)
		{
			const auto& upperSeq = ctx.indicatorModel->GetBollUpper();
			const auto& lowerSeq = ctx.indicatorModel->GetBollLower();
			for (int i = 0; i < visibleCount && (startIndex + i) < totalPoints; i++)
			{
				int globalIdx = startIndex + i;
				if (globalIdx >= static_cast<int>(upperSeq.size()))
					continue;
				if (upperSeq[globalIdx] > 0)
					visMax = (std::max)(visMax, upperSeq[globalIdx]);
				if (lowerSeq[globalIdx] > 0)
					visMin = (std::min)(visMin, lowerSeq[globalIdx]);
			}
		}
		// 开启基金净值曲线时把IOPV纳入Y轴范围
		if (m_showJZCurve && viewMode < UI_VIEW_MIN5_KLINE)
		{
			// 遍历 subTimeline 中已有的 iopv 值
			for (const auto& tp : subTimeline)
			{
				if (tp.iopv > 0)
				{
					visMax = (std::max)(visMax, tp.iopv);
					visMin = (std::min)(visMin, tp.iopv);
				}
			}
			// 额外纳入 realtimeData.iopv（当前实时净值），避免 FetchTimeline 刷新后
			// 数据库缓存合并尚未来得及恢复 iopv 时，Y 轴范围不包含净值导致来回跳动
			if (ctx.realtimeData.iopv > 0)
			{
				visMax = (std::max)(visMax, ctx.realtimeData.iopv);
				visMin = (std::min)(visMin, ctx.realtimeData.iopv);
			}
		}
		if (visMin == (std::numeric_limits<STOCK::Price>::max)() || visMax <= visMin)
		{
			STOCK::Price priceLimit = ctx.realtimeData.priceLimit;
			visMax = ctx.realtimeData.prevClosePrice + priceLimit;
			visMin = ctx.realtimeData.prevClosePrice - priceLimit;
		}

		const double DIV_COUNT = (viewMode >= UI_VIEW_MIN5_KLINE) ? 4.0 : 6.0;
		const double MIN_STEP = 0.001;
		double axisMin, axisMax, niceStep;
		CStockIndicator::CalcNiceAxisRange(visMin, visMax, DIV_COUNT, MIN_STEP, axisMin, axisMax, niceStep);

		ctx.maxPrice = axisMax;
		ctx.minPrice = axisMin;
		ctx.niceStep = niceStep;
		ctx.unitY = ctx.priceChartHeight / (ctx.maxPrice - ctx.minPrice);
	}

	memDC.SaveDC();
	memDC.OffsetViewportOrg(ctx.chartLeft, 0);
	hover.viewMode = viewMode;

	m_timelineChart.DrawTradingDayBands(memDC, ctx, hover);
	m_timelineChart.DrawTimelineGridAndLines(memDC, ctx, hover);
	m_timelineChart.DrawPriceChartArea(memDC, ctx, origPriceTop, priceChartHeight, hover);
	if (volumeChartHeight > 0)
	{
		CIndicatorChart::HoverState volHover;
		volHover.isHoveringVolume = hover.isHoveringVolume;
		volHover.hoveredBarIndex = hover.hoveredBarIndex;
		volHover.viewMode = viewMode;
		volHover.timelineVolumeTitleTip = hover.timelineVolumeTitleTip;
		// 日K界面仍显示成交量图；分时/5分/30分显示实时净流入图
		if (viewMode == UI_VIEW_DAY_KLINE)
			m_indicatorChart.DrawVolumeChartArea(memDC, ctx, origVolTop, volumeChartHeight, false, volHover);
		else
			m_indicatorChart.DrawNetInflowChartArea(memDC, ctx, origVolTop, volumeChartHeight, false, volHover);
	}
	{
		CIndicatorChart::HoverState macdHover;
		macdHover.viewMode = viewMode;
		macdHover.timelineMacdTitleTip = hover.timelineMacdTitleTip;
		macdHover.hoveredBarIndex = hover.hoveredBarIndex;
		m_indicatorChart.DrawMacdChartArea(memDC, ctx, origIndicatorTop, macdChartHeightEff, hover.timelineMacdTitleTip, macdHover);
	}
	if (m_showKdjChart)
	{
		CIndicatorChart::HoverState indicatorHover;
		indicatorHover.isHoveringVolume = hover.isHoveringVolume;
		indicatorHover.hoveredBarIndex = hover.hoveredBarIndex;
		indicatorHover.viewMode = viewMode;
		indicatorHover.timelineKdjTitleTip = hover.timelineKdjTitleTip;
		indicatorHover.timelineWrTitleTip = hover.timelineWrTitleTip;
		indicatorHover.timelineRsiTitleTip = hover.timelineRsiTitleTip;
		indicatorHover.timelineVolumeTitleTip = hover.timelineVolumeTitleTip;
		auto indicatorType = static_cast<CIndicatorChart::TimelineIndicator>(m_timelineIndicator);
		m_indicatorChart.DrawIndicatorChartArea(memDC, ctx, origKdjTop, kdjChartHeight, true, indicatorType, indicatorHover);
	}
	m_indicatorChart.DrawTimeLabels(memDC, ctx);
	m_timelineChart.DrawTimelineHoverOverlay(memDC, ctx, hover);

	memDC.RestoreDC(-1);
}

BOOL CFloatingWnd::OnEraseBkgnd(CDC* pDC)
{
	return TRUE; // 不擦除背景
}

void CFloatingWnd::OnLButtonDown(UINT nFlags, CPoint point)
{
	// 检测双击
	DWORD currentTime = GetTickCount();
	int dx = point.x - m_lastClickPos.x;
	int dy = point.y - m_lastClickPos.y;
	bool isDoubleClick = (currentTime - m_lastClickTime < GetDoubleClickTime()) &&
		(abs(dx) < 4) && (abs(dy) < 4);
	m_lastClickTime = currentTime;
	m_lastClickPos = point;

	// 单击：点击在按钮区域不处理（让按钮自己处理）
	const int btnBarHeight = g_data.RDPI(2) + g_data.RDPI(22);  // 按钮y起始 + 按钮高度
	if (point.y < btnBarHeight)
	{
		// 在按钮区域，不处理，让子控件处理
		return;
	}

	// 股票列表区域的单击切换（分时界面分屏时不显示股票列表）
	if (m_viewMode != UI_VIEW_OVERVIEW && m_showStockList && m_viewMode != UI_VIEW_TIMELINE)
	{
		const int stockListWidth = g_data.RDPI(65);
		const int headerHeight = g_data.RDPI(26);
		const int relatedBarHeight = g_data.RDPI(40);  // 关联股票栏高度（2行高，位于标题栏下方）
		const int titleH = g_data.RDPI(16);
		const int rowHeight = g_data.RDPI(35);
		const int listTop = headerHeight + relatedBarHeight + titleH + g_data.RDPI(2);
		const int listX = 0;

		if (point.x >= listX && point.x < listX + stockListWidth && point.y >= listTop)
		{
			int rowIndex = (point.y - listTop) / rowHeight;
			std::vector<std::wstring> stockCodes;
			{
				std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
				for (const auto& code : g_data.m_setting_data.m_stock_codes)
				{
					if (GetStockPriority(code) >= 200 && code.find(kHK) != 0)  // 与绘制一致，过滤指数和港股
						stockCodes.push_back(code);
				}
			}
			if (rowIndex >= 0 && rowIndex < (int)stockCodes.size())
			{
				const std::wstring& clickedCode = stockCodes[rowIndex];
				if (clickedCode != m_stock_id)
				{
					SetStockId(clickedCode);
					UpdateModeButtons();
				}
				return;
			}
		}
	}

	// 总览模式下的鼠标点击处理
	if (m_viewMode == UI_VIEW_OVERVIEW)
	{
		// 双击表头：弹出增加股票对话框
		const int tableHeaderHeight = g_data.RDPI(26);
		if (isDoubleClick && point.y >= tableHeaderHeight && point.y < 2 * tableHeaderHeight)
		{
			PostMessage(FWND_MSG_SHOW_ADD_DLG);
			return;
		}

		if (m_overviewRows.empty())
			return;

		for (const auto& rowInfo : m_overviewRows)
		{
			if (rowInfo.code.empty())
				continue;

			if (point.y >= rowInfo.rowY && point.y < rowInfo.rowY + rowInfo.rowH)
			{
				if (point.x >= 0 && point.x < rowInfo.nameColWidth)
				{
					// 单击名称列：切换到走势图
					m_viewMode = defualt_view_mode;
					g_data.SetCurrentViewMode(defualt_view_mode);
					m_showChipPeak = false;
					SetStockId(rowInfo.code);
					UpdateModeButtons();
					UpdatePeriodComboVisibility();
					return;
				}
				else if (rowInfo.deleteBtnStartX > 0 && point.x >= rowInfo.deleteBtnStartX && point.x <= rowInfo.deleteBtnEndX)
				{
					// 点击删除按钮：删除该股票
					auto& stockCodes = g_data.m_setting_data.m_stock_codes;
					auto it = std::find(stockCodes.begin(), stockCodes.end(), rowInfo.code);
					if (it != stockCodes.end())
					{
						stockCodes.erase(it);
						g_data.SaveConfig();

						m_vScrollOffset = 0;
						Invalidate();
						return;
					}
				}
				else if (isDoubleClick)
				{
					// 双击非名称列、非删除按钮列：延迟弹出股票编辑对话框
					m_pendingEditStockCode = rowInfo.code;
					PostMessage(FWND_MSG_SHOW_EDIT_DLG);
					return;
				}
			}
		}
	}

	// 非总览模式下的分时图双击（所有模式都支持）
	if (m_viewMode != UI_VIEW_OVERVIEW && isDoubleClick)
	{
		// 双击MACD指标标题栏（MACD图区顶部标题条，Y轴区域右侧整行）：切换放大/普通模式
		{
			const int yAxisWidth = g_data.RDPI(priceWidth);
			const int stockListWidth = (m_showStockList && m_viewMode != UI_VIEW_TIMELINE) ? g_data.RDPI(65) : 0;
			const int headerHeight = g_data.RDPI(26);
			const int relatedBarHeight = g_data.RDPI(40);
			const int xAxisLabelHeight = g_data.RDPI(20);
			const int indexBarHeight = g_data.RDPI(20);
			const int titleH = g_data.RDPI(16);
			CRect clientRect;
			GetClientRect(&clientRect);
			const int chartArea = clientRect.Height() - headerHeight - relatedBarHeight - xAxisLabelHeight - indexBarHeight;
			const int priceChartHeight = m_expandedMode ? chartArea * 3 / 5 : chartArea * 2 / 5;
			const int volumeChartHeight = m_expandedMode ? 0 : (m_showKdjChart ? chartArea / 5 : chartArea * 3 / 10);
			const int macdTitleTop = headerHeight + relatedBarHeight + priceChartHeight + volumeChartHeight;

			// 图表区右边界（分时界面分屏时排除右侧盘口）
			const bool isIdxKLineTitle = (GetStockPriority(m_stock_id) < 200) && m_viewMode >= UI_VIEW_MIN5_KLINE;
			const int obWidthTitle = isIdxKLineTitle ? 0 : ORDER_BOOK_WIDTH;
			if (point.x >= stockListWidth + yAxisWidth && point.x < clientRect.Width() - obWidthTitle &&
				point.y >= macdTitleTop && point.y < macdTitleTop + titleH)
			{
				OnBnClickedExpandBtn();
				return;
			}
		}

		// 双击Y轴价格区域（MA/BL/MACD等指标按钮上方的左侧Y轴预留区）：切换股票列表显示/隐藏
		{
			// 按钮_X和区域右边界都与OnPaint一致：股票列表显示时Y轴区域整体右移一个列表宽度
			const int yAxisWidth = g_data.RDPI(priceWidth);
			const int stockListWidth = (m_showStockList && m_viewMode != UI_VIEW_TIMELINE) ? g_data.RDPI(65) : 0;
			// 与OnPaint布局一致：标题栏+关联股票栏下方是价格图区起点，MA按钮顶 = 指标区起点+标题栏
			const int headerHeight = g_data.RDPI(26);
			const int relatedBarHeight = g_data.RDPI(40);
			const int xAxisLabelHeight = g_data.RDPI(20);
			const int indexBarHeight = g_data.RDPI(20);
			const int titleH = g_data.RDPI(16);
			CRect clientRect;
			GetClientRect(&clientRect);
			const int chartArea = clientRect.Height() - headerHeight - relatedBarHeight - xAxisLabelHeight - indexBarHeight;
			const int priceChartHeight = m_expandedMode ? chartArea * 3 / 5 : chartArea * 2 / 5;
			const int volumeChartHeight = m_expandedMode ? 0 : (m_showKdjChart ? chartArea / 5 : chartArea * 3 / 10);
			const int yAxisTop = headerHeight + relatedBarHeight;
			const int maBtnTop = yAxisTop + priceChartHeight + volumeChartHeight + titleH;

			// 分时界面分屏时股票列表列固定作为中间分隔列，不再响应此切换
			if (m_viewMode != UI_VIEW_TIMELINE &&
				point.x >= stockListWidth && point.x < stockListWidth + yAxisWidth &&
				point.y >= yAxisTop && point.y < maBtnTop)
			{
				OnBnClickedToggleStockListBtn();
				return;
			}
		}

		// 双击位置过滤：仅响应右侧盘口的首行（最高/最低行）和买卖十档区域
		// 行号: 0=最高/最低行, 1~5=卖五~卖一, 6~10=买一~买五
		// 盘口未绘制时（MX明细/筹码峰模式/大盘K线模式）不处理
		bool isIndex = (GetStockPriority(m_stock_id) < 200);
		bool isIndexKLine = isIndex && m_viewMode >= UI_VIEW_MIN5_KLINE;
		if (!isIndexKLine && !m_showTickDetail && !m_showChipPeak)
		{
			int orderBookRow = -1;
			if (m_orderBookPanel.HitTestOrderBook(point, orderBookRow))
			{
				bool isOrderRow = (orderBookRow >= 1 && orderBookRow <= 10);
				bool isAskRow = (orderBookRow >= 1 && orderBookRow <= 5);

				AFX_MANAGE_STATE(AfxGetStaticModuleState());
				CEstVolumeDialog dlg(this);
				dlg.SetStockInfo(m_stock_id, isAskRow);
				// 双击时刻 HH:MM（库中无记录时显示/保存该时间）
				{
					time_t nowTime;
					time(&nowTime);
					tm localTm = {};
					localtime_s(&localTm, &nowTime);
					CString nowText;
					nowText.Format(_T("%02d:%02d"), localTm.tm_hour, localTm.tm_min);
					dlg.SetNowTime(nowText);
				}
				if (isOrderRow)
				{
					// 十档买卖行：带入该档信息，口径与盘口 BuildAskRow/BuildBidRow 完全一致：
					// 挂单量 = level.volume/100；累计成交量 ask行取主动买(cumVol.first)、bid行取主动卖(cumVol.second)
					int levelIdx = isAskRow ? (5 - orderBookRow) : (orderBookRow - 6);
					const auto& lv = isAskRow ? m_orderBook.GetAsk(levelIdx) : m_orderBook.GetBid(levelIdx);
					double price = lv.price;
					auto cumVol = m_orderBook.GetCumVol(price);
					long long orderVolume = lv.volume / 100;
					long long cumVolume = isAskRow ? cumVol.first : cumVol.second;
					dlg.SetIsOrderRow(true);
					dlg.SetPrice(price);
					dlg.SetOrderVolume(orderVolume);
					dlg.SetCumVolume(cumVolume);
					dlg.SetEstVolume(orderVolume + cumVolume);
					// 实时列初始值与买入时列相同
					dlg.SetCurOrderVolume(orderVolume);
					dlg.SetCurCumVolume(cumVolume);
					dlg.SetCurEstVolume(orderVolume + cumVolume);
					// 重置按钮数据源：双击时的当前盘口值
					dlg.SetResetInfo(orderVolume, cumVolume);
				}
				else
				{
					// 首行：实时列显示全部十档对侧累计求和（与盘口同单位）
					long long cumBuy = 0, cumSell = 0;
					for (int i = 0; i < 5; i++)
					{
						auto askVol = m_orderBook.GetCumVol(m_orderBook.GetAsk(i).price);
						auto bidVol = m_orderBook.GetCumVol(m_orderBook.GetBid(i).price);
						cumBuy += askVol.first + bidVol.first;
						cumSell += askVol.second + bidVol.second;
					}
					long long curCum = isAskRow ? cumSell : cumBuy;
					dlg.SetCurCumVolume(curCum);
					dlg.SetCurEstVolume(curCum);
				}

				// 查询当天同价格+同方向的历史预估记录：有则回显（总数量/挂单量/累计成交量），无则上方带入的当前值
				{
					CStockDbManager::OrderBookEstimate savedEst;
					int tradeType = isAskRow ? 1 : 0;   // 双击卖盘=卖出, 买盘=买入
					double queryPrice = 0.0;
					if (isOrderRow)
					{
						int levelIdx = isAskRow ? (5 - orderBookRow) : (orderBookRow - 6);
						queryPrice = isAskRow ? m_orderBook.GetAsk(levelIdx).price
							: m_orderBook.GetBid(levelIdx).price;
					}
					else
					{
						queryPrice = m_orderBook.GetCurrentPrice();   // 首行以现价为查询键
					}
					if (queryPrice > 0 &&
						g_data.GetDbManager().LoadLatestOrderBookEstimate(m_stock_id,
							CCommon::get_stock_trade_date(), queryPrice, tradeType, savedEst))
					{
						dlg.SetSavedEstimate(savedEst);
					}
				}

				dlg.DoModal();
				return;
			}
		}
		// 盘口区域外的双击：按顺序切到左侧界面（对称右键；已在最左侧总览界面时不再切换）
		OnLButtonDblClkModeSwitch();
		return;
	}

	// 拖动启动：在图表区域内按下左键开始拖动滚动
	{
		CRect dragRect;
		GetClientRect(&dragRect);
		bool isIdx = (GetStockPriority(m_stock_id) < 200);
		bool isIdxKLine = isIdx && m_viewMode >= UI_VIEW_MIN5_KLINE;
		const int dragOrderBookWidth = isIdxKLine ? 0 : ORDER_BOOK_WIDTH;
		const int dragChartWidth = dragRect.Width() - dragOrderBookWidth;
		const int dragYAxisWidth = g_data.RDPI(priceWidth);
		const int dragStockListWidth = (m_showStockList && m_viewMode != UI_VIEW_TIMELINE) ? g_data.RDPI(65) : 0;
		const int dragChartLeft = dragStockListWidth + dragYAxisWidth;
		const int dragHeaderHeight = g_data.RDPI(26) + g_data.RDPI(40);  // 标题栏+关联股票栏（2行高）
		// 分时界面分屏：三列图表均可开始拖动（30分钟/5分钟/分时）
		int dragCol = -1;
		if (m_viewMode == UI_VIEW_TIMELINE)
			dragCol = HitTestSplitTimelineColumn(CalcSplitTimelineColumns(dragChartWidth), point.x, dragYAxisWidth);
		const bool dragInChart = (m_viewMode == UI_VIEW_TIMELINE)
			? (dragCol >= 0)
			: (point.x >= dragChartLeft && point.x < dragChartWidth);
		if (m_viewMode != UI_VIEW_OVERVIEW && dragInChart && point.y >= dragHeaderHeight)
		{
			// 记录拖动起始列：0=30分钟列 1=5分钟列 2=分时列
			m_dragHalf = (m_viewMode == UI_VIEW_TIMELINE && dragCol >= 0) ? dragCol : 2;
			// 分时图拖动（5分钟K线模式和日K线模式也使用分时拖动逻辑）
			{
				m_isTimelineDragging = true;
				m_timelineDragStartPos = point;
				// 分屏模式下记录对应列的滚动偏移，非分屏模式使用全局偏移
				if (m_viewMode == UI_VIEW_TIMELINE)
					m_timelineDragStartOffset = m_splitScrollOffset[m_dragHalf];
				else
					m_timelineDragStartOffset = m_timelineScrollOffset;
			}
			SetCapture();
			m_hPrevCursor = SetCursor(LoadCursor(NULL, IDC_SIZEALL));
		}
	}

	// 点击在窗口外部则关闭
	CPoint ptScreen = point;
	ClientToScreen(&ptScreen);
	CRect rcWindow;
	GetWindowRect(rcWindow);
	if (!rcWindow.PtInRect(ptScreen))
	{
		DestroyWindow();
		Stock::Instance().DestroyFloatingWnd();
	}

	CWnd::OnLButtonDown(nFlags, point);
}

void CFloatingWnd::OnLButtonUp(UINT nFlags, CPoint point)
{
	bool wasDragging = m_isTimelineDragging;
	m_isTimelineDragging = false;
	if (wasDragging)
	{
		ReleaseCapture();
		if (m_hPrevCursor)
		{
			SetCursor(m_hPrevCursor);
			m_hPrevCursor = NULL;
		}
		Invalidate();
	}
	CWnd::OnLButtonUp(nFlags, point);
}

// 分屏所用5分钟/30分钟K线是否已有数据（用于分时数据缺失时仍绘制这两列）
bool CFloatingWnd::HasSplitKLineData()
{
	std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
	auto stockData = g_data.GetStockData(m_stock_id);
	if (!stockData)
		return false;
	auto min5Obj = stockData->getMin5KLineData();
	auto min30Obj = stockData->getMin30KLineData();
	return (min5Obj && !min5Obj->data.empty()) || (min30Obj && !min30Obj->data.empty());
}

// 分屏联动：以源列最后一根可见K线的时间为锚点，让其余两列的最后一根与之对齐
// anchorText：源列最后一根的时间（K线列为 "YYYY-MM-DD HH:MM"，分时列为 "HH:MM"）
void CFloatingWnd::SyncSplitScrollByAnchor(int srcCol, const std::string& anchorText)
{
	const int anchorMinute = ParseTimeToMinutes(anchorText);
	if (anchorMinute < 0)
		return;
	const long long anchorDate = ParseDateOrdinal(anchorText);

	const int colVisible[3] = { s_30minCount, s_5minCount, s_timeLineCount };
	std::vector<long long> keys[3];
	long long sessionDate = 0;  // K线数据中的最新交易日
	{
		std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
		auto stockData = g_data.GetStockData(m_stock_id);
		if (!stockData)
			return;
		auto loadKLineKeys = [&](int col, const STOCK::KLineData* obj)
			{
				if (!obj)
					return;
				keys[col].reserve(obj->data.size());
				for (const auto& kp : obj->data)
				{
					long long date = ParseDateOrdinal(kp.day);
					int minute = ParseTimeToMinutes(kp.day);
					if (date > 0)
						sessionDate = max(sessionDate, date);
					keys[col].push_back((date > 0 && minute >= 0) ? date * 1440 + minute : -1);
				}
			};
		loadKLineKeys(0, stockData->getMin30KLineData());
		loadKLineKeys(1, stockData->getMin5KLineData());
		// 分时列时间不带日期，统一归属最新交易日
		if (auto timelineData = stockData->getTimelineData())
		{
			keys[2].reserve(timelineData->data.size());
			for (const auto& tp : timelineData->data)
			{
				int minute = ParseTimeToMinutes(tp.time);
				keys[2].push_back((minute >= 0) ? sessionDate * 1440 + minute : -1);
			}
		}
	}

	// 锚点无日期（拖动分时列）时归属最新交易日
	const long long anchorKey = (anchorDate > 0 ? anchorDate : sessionDate) * 1440 + anchorMinute;

	for (int col = 0; col < 3; col++)
	{
		if (col == srcCol || keys[col].empty())
			continue;
		const int n = static_cast<int>(keys[col].size());
		const int visible = min(colVisible[col], n);
		const int maxOffset = max(0, n - visible);
		// 从末尾向前找最后一个时间早于锚点的K线，其下一根即包含锚点时间的K线
		int anchorIdx = -1;
		for (int i = n - 1; i >= 0; i--)
		{
			if (keys[col][i] >= 0 && keys[col][i] < anchorKey)
			{
				anchorIdx = min(i + 1, n - 1);
				break;
			}
		}
		if (anchorIdx < 0)
			anchorIdx = 0;  // 锚点早于所有数据：显示最早一段
		m_splitScrollOffset[col] = max(0, min(anchorIdx - (visible - 1), maxOffset));
		// 同步数据点数，避免绘制时按旧值误判为"跟随末尾"而覆盖联动结果
		m_splitLastTotalPoints[col] = n;
	}
}

// ========== KDJ 指标绘制 ==========
// 注：CalculateKDJ/CalculateTimelineKDJ 已移至 CStockIndicator 类。

// 已移至 CIndicatorChart

// 已移至 CTimelineChart

// 已移至 CIndicatorChart

void CFloatingWnd::SwitchViewMode(UIViewMode viewMode)
{
	// 按目标模式恢复对应默认参数
	switch (viewMode)
	{
	case UI_VIEW_OVERVIEW:
		g_data.SetCurrentViewMode(UI_VIEW_OVERVIEW);
		m_viewMode = UI_VIEW_OVERVIEW;
		m_showChipPeak = false;
		UpdateModeButtons();
		UpdatePeriodComboVisibility();
		Invalidate();
		break;
	case UI_VIEW_TIMELINE:
		g_data.SetCurrentViewMode(UI_VIEW_TIMELINE);
		SetTimelineModeDefaults();
		UpdateModeButtons();
		UpdatePeriodComboVisibility();
		EnsureChipPeakData();
		Invalidate();
		break;
	case UI_VIEW_MIN5_KLINE:
		g_data.SetCurrentViewMode(UI_VIEW_MIN5_KLINE);
		SetMin5KLineModeDefaults();
		UpdateModeButtons();
		UpdatePeriodComboVisibility();
		EnsureChipPeakData();
		Invalidate();
		break;
	case UI_VIEW_MIN30_KLINE:
		g_data.SetCurrentViewMode(UI_VIEW_MIN30_KLINE);
		SetMin30KLineModeDefaults();
		UpdateModeButtons();
		UpdatePeriodComboVisibility();
		EnsureChipPeakData();
		Invalidate();
		break;
	default:
		g_data.SetCurrentViewMode(UI_VIEW_DAY_KLINE);
		SetDayKLineModeDefaults();
		UpdateModeButtons();
		UpdatePeriodComboVisibility();
		EnsureChipPeakData();
		Invalidate();
		break;
	}
	m_prevKLineViewMode = UI_VIEW_OVERVIEW;  // 顺序切换模式下来源记录不再使用
}

void CFloatingWnd::OnRButtonDown(UINT nFlags, CPoint point)
{
	// 右键按界定顺序切到右侧下一个界面：总览 -> 分时 -> 5分 -> 30分 -> 日K；
	// 已在最右侧（日K界面）时不再切换。
	// 注意：枚举中总览与分时之间夹着竞价界面(UI_VIEW_AUCTION)，用显式数组跳过
	static const UIViewMode kModeSeq[] = { UI_VIEW_OVERVIEW, UI_VIEW_TIMELINE,
		UI_VIEW_MIN5_KLINE, UI_VIEW_MIN30_KLINE, UI_VIEW_DAY_KLINE };
	for (size_t i = 0; i < _countof(kModeSeq) - 1; i++)
	{
		if (m_viewMode == kModeSeq[i])
		{
			SwitchViewMode(kModeSeq[i + 1]);
			return;
		}
	}
}

void CFloatingWnd::OnLButtonDblClkModeSwitch()
{
	// 左键双击按界定顺序切到左侧上一个界面，逻辑与右键对称；
	// 已在最左侧（总览界面）时不再切换
	static const UIViewMode kModeSeq[] = { UI_VIEW_OVERVIEW, UI_VIEW_TIMELINE,
		UI_VIEW_MIN5_KLINE, UI_VIEW_MIN30_KLINE, UI_VIEW_DAY_KLINE };
	for (size_t i = 1; i < _countof(kModeSeq); i++)
	{
		if (m_viewMode == kModeSeq[i])
		{
			SwitchViewMode(kModeSeq[i - 1]);
			return;
		}
	}
}

void CFloatingWnd::OnMouseMove(UINT nFlags, CPoint point)
{
	m_mousePos = point;

	// 拖动滚动处理
	if (m_isTimelineDragging)
	{
		int dx = 0;
		if (m_isTimelineDragging)
		{
			dx = point.x - m_timelineDragStartPos.x;
			// 计算可见范围
			std::vector<STOCK::TimelinePoint> timelinePoint;
			{
				std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
				auto stockData = g_data.GetStockData(m_stock_id);
				if (stockData)
				{
					if (m_viewMode == UI_VIEW_TIMELINE && m_dragHalf == 0)
					{
						// 分时界面分屏拖动第1列：使用30分钟K线数据计算可见范围
						auto min30KLineObj = stockData->getMin30KLineData();
						if (min30KLineObj)
							timelinePoint = ConvertKLineToTimelinePoints(min30KLineObj->data);
					}
					else if (m_viewMode == UI_VIEW_TIMELINE && m_dragHalf == 1)
					{
						// 分时界面分屏拖动第2列：使用5分钟K线数据计算可见范围
						auto min5KLineObj = stockData->getMin5KLineData();
						if (min5KLineObj)
							timelinePoint = ConvertKLineToTimelinePoints(min5KLineObj->data);
					}
					else if (m_viewMode == UI_VIEW_DAY_KLINE)
					{
						// 日K线模式：使用日K线数据计算可见范围
						auto klineObj = stockData->getKLineData();
						if (klineObj)
						{
							for (const auto& kp : klineObj->data)
							{
								STOCK::TimelinePoint tp;
								if (kp.day.length() >= 10)
									tp.time = kp.day.substr(5, 5);  // "MM-DD"
								else
									tp.time = kp.day;
								tp.price = kp.close;
								tp.openPrice = kp.open;
								tp.volume = kp.volume;
								timelinePoint.push_back(tp);
							}
						}
					}
					else if (m_viewMode == UI_VIEW_MIN5_KLINE)
					{
						// 5分钟K线模式：使用5分钟K线数据计算可见范围
						auto min5KLineObj = stockData->getMin5KLineData();
						if (min5KLineObj)
						{
							for (const auto& kp : min5KLineObj->data)
							{
								STOCK::TimelinePoint tp;
								auto spacePos = kp.day.find(' ');
								if (spacePos != std::string::npos && kp.day.length() > spacePos + 5)
									tp.time = kp.day.substr(spacePos + 1, 5);
								else if (kp.day.length() >= 5 && kp.day[2] == ':')
									tp.time = kp.day.substr(0, 5);
								else
									tp.time = kp.day;
								tp.fullTime = kp.day;
								tp.price = kp.close;
								tp.openPrice = kp.open;
								tp.volume = kp.volume;
								timelinePoint.push_back(tp);
							}
						}
					}
					else if (m_viewMode == UI_VIEW_MIN30_KLINE)
					{
						// 30分钟K线模式：使用30分钟K线数据计算可见范围
						auto min30KLineObj = stockData->getMin30KLineData();
						if (min30KLineObj)
						{
							for (const auto& kp : min30KLineObj->data)
							{
								STOCK::TimelinePoint tp;
								auto spacePos = kp.day.find(' ');
								if (spacePos != std::string::npos && kp.day.length() > spacePos + 5)
									tp.time = kp.day.substr(spacePos + 1, 5);
								else if (kp.day.length() >= 5 && kp.day[2] == ':')
									tp.time = kp.day.substr(0, 5);
								else
									tp.time = kp.day;
								tp.fullTime = kp.day;
								tp.price = kp.close;
								tp.openPrice = kp.open;
								tp.volume = kp.volume;
								timelinePoint.push_back(tp);
							}
						}
					}
					else
					{
						auto timelineData = stockData->getTimelineData();
						if (timelineData)
							timelinePoint = timelineData->data;
					}
				}
			}
			int totalPoints = static_cast<int>(timelinePoint.size());
			int visibleCount;
			if (m_viewMode == UI_VIEW_TIMELINE)
			{
				// 分屏模式：各列使用固定的可见根数
				if (m_dragHalf == 0) visibleCount = min(s_30minCount, totalPoints);
				else if (m_dragHalf == 1) visibleCount = min(s_5minCount, totalPoints);
				else visibleCount = min(s_timeLineCount, totalPoints);
			}
			else
			{
				visibleCount = min(m_timelineVisibleCount, totalPoints);
			}
			int maxOffset = max(0, totalPoints - visibleCount);
			// 像素偏移转换为数据点偏移
			CRect clientRect;
			GetClientRect(&clientRect);
			int yAxisW = g_data.RDPI(priceWidth);
			int effectiveWidth = clientRect.Width() - yAxisW;
			if (m_viewMode == UI_VIEW_TIMELINE)
			{
				// 分屏时按拖动起始列的实际图表宽度换算
				const int obWidth = ORDER_BOOK_WIDTH;
				const int splitChartWidth = clientRect.Width() - obWidth;
				const SplitTimelineColumns dragCols = CalcSplitTimelineColumns(splitChartWidth);
				const int dragCol = max(0, min(m_dragHalf, 2));
				effectiveWidth = dragCols.w[dragCol] - yAxisW;
			}
			effectiveWidth = max(1, effectiveWidth);
			int pointsDelta = static_cast<int>(dx * static_cast<float>(visibleCount) / effectiveWidth);
			int newOffset = m_timelineDragStartOffset - pointsDelta;
			newOffset = max(0, min(newOffset, maxOffset));
			if (m_viewMode == UI_VIEW_TIMELINE)
			{
				// 分屏模式：更新对应列的独立滚动偏移
				int dragCol = max(0, min(m_dragHalf, 2));
				if (newOffset != m_splitScrollOffset[dragCol])
					Invalidate();
				m_splitScrollOffset[dragCol] = newOffset;
				// 联动：以本列最后一根可见K线的时间为锚点，对齐其余两列
				int lastIdx = min(newOffset + visibleCount - 1, totalPoints - 1);
				if (lastIdx >= 0 && lastIdx < totalPoints)
				{
					const STOCK::TimelinePoint& anchor = timelinePoint[lastIdx];
					SyncSplitScrollByAnchor(dragCol,
						anchor.fullTime.empty() ? anchor.time : anchor.fullTime);
				}
			}
			else
			{
				if (newOffset != m_timelineScrollOffset)
				{
					m_timelineScrollOffset = newOffset;
					Invalidate();
				}
			}
		}
		// 拖动期间不进行 hover 检测，直接返回
		CWnd::OnMouseMove(nFlags, point);
		return;
	}

	CRect rect;
	GetClientRect(&rect);
	bool isIndex = (GetStockPriority(m_stock_id) < 200);
	bool isIndexKLine = isIndex && m_viewMode >= UI_VIEW_MIN5_KLINE;
	const int orderBookWidth = isIndexKLine ? 0 : ORDER_BOOK_WIDTH;
	const int chartWidth = rect.Width() - orderBookWidth;
	const int yAxisWidth = g_data.RDPI(priceWidth);
	const int stockListWidth = (m_showStockList && m_viewMode != UI_VIEW_TIMELINE) ? g_data.RDPI(65) : 0;
	const int chartLeft = stockListWidth + yAxisWidth;
	// 分时界面分屏几何：30分钟列、5分钟列、分时列（宽度比例3:4:5）
	const bool splitTimeline = (m_viewMode == UI_VIEW_TIMELINE);
	const SplitTimelineColumns splitCols = CalcSplitTimelineColumns(chartWidth);
	const int splitHoverCol = splitTimeline ? HitTestSplitTimelineColumn(splitCols, point.x, yAxisWidth) : -1;
	const int headerHeight = g_data.RDPI(26);
	const int xAxisLabelHeight = g_data.RDPI(20);
	const int singleBarHeight = g_data.RDPI(20);
	const int relatedBarHeight = singleBarHeight * 2;  // 关联股票栏高度（2行高，位于标题栏下方）
	const int indexBarHeight = singleBarHeight;    // 底部系统状态栏高度（1行）

	// 统一布局：标题栏 + 关联股票栏 + 走势图(2/5) + 成交量(1/5) + MACD(1/5) + KDJ(1/5) + 时间标签 + 底部系统状态栏
	int chartArea = rect.Height() - headerHeight - relatedBarHeight - xAxisLabelHeight - indexBarHeight;
	int priceChartHeight = chartArea * 2 / 5;
	int volumeChartHeight = chartArea / 5;
	int macdChartHeight = chartArea / 5;
	int kdjChartHeight = chartArea / 5;

	m_isHoveringVolume = false;
	int prevHoveredBarIndex = m_hoveredBarIndex;
	const int prevHoveredHalf = m_hoveredHalf;
	m_hoveredBarIndex = -1;

	std::vector<STOCK::TimelinePoint> timelinePoint;
	{
		std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
		auto stockData = g_data.GetStockData(m_stock_id);
		if (stockData)
		{
			if (m_viewMode == UI_VIEW_TIMELINE && splitHoverCol == 0)
			{
				// 分屏左列：使用30分钟数据
				auto min30KLineObj = stockData->getMin30KLineData();
				if (min30KLineObj)
					timelinePoint = ConvertKLineToTimelinePoints(min30KLineObj->data);
			}
			else if (m_viewMode == UI_VIEW_TIMELINE && splitHoverCol == 1)
			{
				// 分屏中列：使用5分钟数据
				auto min5KLineObj = stockData->getMin5KLineData();
				if (min5KLineObj)
					timelinePoint = ConvertKLineToTimelinePoints(min5KLineObj->data);
			}
			else if (m_viewMode == UI_VIEW_DAY_KLINE)
			{
				// 日K线模式：使用日K线数据
				auto klineObj = stockData->getKLineData();
				if (klineObj)
				{
					for (const auto& kp : klineObj->data)
					{
						STOCK::TimelinePoint tp;
						if (kp.day.length() >= 10)
							tp.time = kp.day.substr(5, 5);  // "MM-DD"
						else
							tp.time = kp.day;
						tp.price = kp.close;
						tp.openPrice = kp.open;
						tp.averagePrice = kp.close;
						tp.volume = kp.volume;
						tp.amount = static_cast<STOCK::Amount>(kp.volume) * kp.close;
						timelinePoint.push_back(tp);
					}
				}
			}
			else if (m_viewMode == UI_VIEW_MIN5_KLINE)
			{
				// 5分钟K线模式：使用5分钟K线数据
				auto min5KLineObj = stockData->getMin5KLineData();
				if (min5KLineObj)
				{
					for (const auto& kp : min5KLineObj->data)
					{
						STOCK::TimelinePoint tp;
						auto spacePos = kp.day.find(' ');
						if (spacePos != std::string::npos && kp.day.length() > spacePos + 5)
							tp.time = kp.day.substr(spacePos + 1, 5);
						else if (kp.day.length() >= 5 && kp.day[2] == ':')
							tp.time = kp.day.substr(0, 5);
						else
							tp.time = kp.day;
						tp.fullTime = kp.day;
						tp.price = kp.close;
						tp.openPrice = kp.open;
						tp.averagePrice = kp.close;
						tp.volume = kp.volume;
						tp.amount = static_cast<STOCK::Amount>(kp.volume) * kp.close;
						timelinePoint.push_back(tp);
					}
				}
			}
			else if (m_viewMode == UI_VIEW_MIN30_KLINE)
			{
				// 30分钟K线模式：使用30分钟K线数据
				auto min30KLineObj = stockData->getMin30KLineData();
				if (min30KLineObj)
				{
					for (const auto& kp : min30KLineObj->data)
					{
						STOCK::TimelinePoint tp;
						auto spacePos = kp.day.find(' ');
						if (spacePos != std::string::npos && kp.day.length() > spacePos + 5)
							tp.time = kp.day.substr(spacePos + 1, 5);
						else if (kp.day.length() >= 5 && kp.day[2] == ':')
							tp.time = kp.day.substr(0, 5);
						else
							tp.time = kp.day;
						tp.fullTime = kp.day;
						tp.price = kp.close;
						tp.openPrice = kp.open;
						tp.averagePrice = kp.close;
						tp.volume = kp.volume;
						tp.amount = static_cast<STOCK::Amount>(kp.volume) * kp.close;
						timelinePoint.push_back(tp);
					}
				}
			}
			else
			{
				auto timelineData = stockData->getTimelineData();
				if (timelineData)
				{
					timelinePoint = timelineData->data;
				}
			}
		}
	}

	const bool hoverInChart = splitTimeline ? (splitHoverCol >= 0)
		: (point.x >= chartLeft && point.x < chartWidth);
	if (!timelinePoint.empty() && hoverInChart)
	{
		if (splitTimeline)
			m_hoveredHalf = splitHoverCol;
		// 当前悬停列的有效图表左右边界
		int hoverChartLeft = splitTimeline ? (splitCols.x[splitHoverCol] + yAxisWidth) : chartLeft;
		int hoverChartRight = splitTimeline ? (splitCols.x[splitHoverCol] + splitCols.w[splitHoverCol]) : chartWidth;
		// 悬停列使用的指标参数模式（分屏三列依次为30分钟/5分钟/分时）
		const UIViewMode paramMode = (splitTimeline && splitHoverCol == 0) ? UI_VIEW_MIN30_KLINE
			: ((splitTimeline && splitHoverCol == 1) ? UI_VIEW_MIN5_KLINE : m_viewMode);
		// 计算可见范围（与OnPaint一致）
		int totalPoints = static_cast<int>(timelinePoint.size());
		int visibleCount;
		int startIndex;
		if (splitTimeline)
		{
			// 分屏：各列固定显示根数，使用对应列的独立滚动偏移
			if (splitHoverCol == 0)
				visibleCount = min(s_30minCount, totalPoints);
			else if (splitHoverCol == 1)
				visibleCount = min(s_5minCount, totalPoints);
			else
				visibleCount = min(s_timeLineCount, totalPoints);
			int maxOffsetHover = max(0, totalPoints - visibleCount);
			// 自动跟随：offset未设置时设为末尾
			int& hoverScrollOffset = m_splitScrollOffset[splitHoverCol];
			if (hoverScrollOffset < 0 || hoverScrollOffset >= maxOffsetHover)
				hoverScrollOffset = maxOffsetHover;
			startIndex = max(0, min(hoverScrollOffset, maxOffsetHover));
		}
		else
		{
			visibleCount = min(m_timelineVisibleCount, totalPoints);
			int maxOffset = max(0, totalPoints - visibleCount);
			// 自动跟随：如果当前在末尾或需要自动滚动
			if (m_timelineScrollOffset < 0 || m_timelineScrollOffset >= maxOffset)
				m_timelineScrollOffset = maxOffset;
			startIndex = max(0, min(m_timelineScrollOffset, maxOffset));
		}

		// 构建可见子向量并计算MA值（与OnPaint一致）
		CStockIndicator::CalcAllRollingAvgPrices(timelinePoint);
		auto subStart = timelinePoint.begin() + startIndex;
		auto subEnd = timelinePoint.begin() + startIndex + visibleCount;
		std::vector<STOCK::TimelinePoint> subTimeline(subStart, subEnd);

		// 鼠标坐标减去图表左边界，对应到分时图内部坐标
		int adjX = point.x - hoverChartLeft;
		int effectiveWidth = hoverChartRight - hoverChartLeft;
		// 分屏均按实际可见根数计算（分时列固定15个槽位），单列分时模式按固定格数
		int xSlotCount = (splitTimeline && splitHoverCol == 2) ? s_timeLineCount
			: ((splitTimeline || m_viewMode >= UI_VIEW_MIN5_KLINE) ? visibleCount : m_timelineVisibleCount);
		int relIndex = static_cast<int>(adjX * static_cast<float>(xSlotCount) / effectiveWidth);
		relIndex = max(0, min(relIndex, visibleCount - 1));

		if (relIndex >= 0 && relIndex < static_cast<int>(subTimeline.size()))
		{
			m_isHoveringVolume = true;
			m_hoveredBarIndex = relIndex;
			m_hoveredData = subTimeline[relIndex];

			// 保存hover点的MA值
			m_hoverMa1 = m_hoveredData.price;
			m_hoverMa5 = m_hoveredData.ma5;
			m_hoverMa10 = m_hoveredData.ma10;
			m_hoverMa20 = m_hoveredData.ma20;
			// 保存前一点MA值（用于箭头方向）
			m_hoverPrevMa1 = 0; m_hoverPrevMa5 = 0; m_hoverPrevMa10 = 0; m_hoverPrevMa20 = 0;
			if (relIndex > 0)
			{
				m_hoverPrevMa1 = subTimeline[relIndex - 1].price;
				m_hoverPrevMa5 = subTimeline[relIndex - 1].ma5;
				m_hoverPrevMa10 = subTimeline[relIndex - 1].ma10;
				m_hoverPrevMa20 = subTimeline[relIndex - 1].ma20;
			}

			CString timeStr(m_hoveredData.time.c_str());
			STOCK::Volume volumeLots = m_hoveredData.volume / 100;
			CString volumeStr = CCommon::FormatVolumeInt(volumeLots);

			double amount = static_cast<double>(m_hoveredData.volume) * m_hoveredData.price;
			CString amountStr = CCommon::FormatAmount(amount);

			m_hoverTip.Format(_T("%s %s %s"), timeStr, volumeStr, amountStr);
			// 设置量柱图标题栏悬停提示：显示鼠标指向位置的分量和分额
			m_timelineVolumeTitleTip.Format(_T("分量:%s 分额:%s"), volumeStr, amountStr);

			// 设置MACD/KDJ/W&R/RSI标题栏悬停提示
			// MACD固定显示，始终计算悬停提示（用完整数据确保EMA收敛）
			{
				int shortP = 12, longP = 26, signalP = 9;
				if (paramMode == UI_VIEW_MIN5_KLINE)
				{
					shortP = 7; longP = 15; signalP = 5;
				}
				else if (paramMode == UI_VIEW_TIMELINE)
				{
					shortP = 6; longP = 12; signalP = 4;
				}
				auto macdData = CStockIndicator::CalculateTimelineMACD(timelinePoint, shortP, longP, signalP);
				int globalIdx = startIndex + relIndex;
				if (globalIdx < static_cast<int>(macdData.size()) && macdData[globalIdx].valid)
				{
					auto formatMACDValue = [](double val) -> CString {
						CString s;
						double absVal = std::abs(val);
						if (absVal < 0.001 && absVal > 0)
							s.Format(_T("%.5f"), val);
						else if (absVal < 0.01)
							s.Format(_T("%.4f"), val);
						else
							s.Format(_T("%.3f"), val);
						return s;
						};
					m_timelineMacdTitleTip.Format(_T("DIF:%s DEA:%s"), formatMACDValue(macdData[globalIdx].dif), formatMACDValue(macdData[globalIdx].dea));
				}
			}
			if (m_timelineIndicator == TimelineIndicator::KDJ)
			{
				// 5分钟K线用8,3,3参数，分时(1分钟)用7,3,3参数，30分钟和日K用默认9,3,3
				int kdjN = 9, kdjM1 = 3, kdjM2 = 3;
				if (paramMode == UI_VIEW_MIN5_KLINE)
				{
					kdjN = 8; kdjM1 = 3; kdjM2 = 3;
				}
				else if (paramMode == UI_VIEW_TIMELINE)
				{
					kdjN = 7; kdjM1 = 3; kdjM2 = 3;
				}
				auto kdjData = CStockIndicator::CalculateTimelineKDJ(subTimeline, kdjN, kdjM1, kdjM2);
				if (relIndex < static_cast<int>(kdjData.size()) && kdjData[relIndex].valid)
				{
					m_timelineKdjTitleTip.Format(_T("K:%.1f D:%.1f J:%.1f"), kdjData[relIndex].k, kdjData[relIndex].d, kdjData[relIndex].j);
				}
				m_timelineWrTitleTip.Empty();
				m_timelineRsiTitleTip.Empty();
			}
			else if (m_timelineIndicator == TimelineIndicator::WR)
			{
				// WR悬停提示
				auto wrData = CStockIndicator::CalculateTimelineWR(subTimeline);
				if (relIndex < static_cast<int>(wrData.size()) && wrData[relIndex].valid)
				{
					m_timelineWrTitleTip.Format(_T("WR6:%.1f WR14:%.1f"), wrData[relIndex].wr1, wrData[relIndex].wr2);
				}
				m_timelineKdjTitleTip.Empty();
				m_timelineRsiTitleTip.Empty();
			}
			else if (m_timelineIndicator == TimelineIndicator::RSI)
			{
				auto rsiData = CStockIndicator::CalculateTimelineRSI(subTimeline);
				if (relIndex < static_cast<int>(rsiData.size()) && rsiData[relIndex].valid)
				{
					m_timelineRsiTitleTip.Format(_T("RSI6:%.1f RSI14:%.1f"), rsiData[relIndex].rsi1, rsiData[relIndex].rsi2);
				}
				m_timelineKdjTitleTip.Empty();
				m_timelineWrTitleTip.Empty();
			}
			else
			{
				m_timelineKdjTitleTip.Empty();
				m_timelineWrTitleTip.Empty();
				m_timelineRsiTitleTip.Empty();
			}
		}
		else
		{
			m_isHoveringVolume = false;
			m_hoveredBarIndex = -1;
			m_hoverTip.Empty();
			m_timelineVolumeTitleTip.Empty();
			m_timelineMacdTitleTip.Empty();
			m_timelineKdjTitleTip.Empty();
			m_timelineWrTitleTip.Empty();
			m_timelineRsiTitleTip.Empty();
			m_hoverMa1 = 0; m_hoverMa5 = 0; m_hoverMa10 = 0; m_hoverMa20 = 0;
			m_hoverPrevMa1 = 0; m_hoverPrevMa5 = 0; m_hoverPrevMa10 = 0; m_hoverPrevMa20 = 0;
		}

		// 只在悬停状态变化时重绘图表区域，避免按钮闪烁（分屏时列切换也要重绘）
		bool hoverChanged = (m_isHoveringVolume != (prevHoveredBarIndex >= 0) ||
			m_hoveredBarIndex != prevHoveredBarIndex ||
			m_hoveredHalf != prevHoveredHalf);
		if (hoverChanged)
		{
			InvalidateRect(CRect(0, headerHeight, chartWidth, rect.Height()));
		}
	}
	else if (splitTimeline && m_isHoveringVolume)
	{
		// 分屏时鼠标移到中间股票列表列或图表外：清除悬停状态
		m_isHoveringVolume = false;
		m_hoveredBarIndex = -1;
		m_hoveredHalf = -1;
		m_hoverTip.Empty();
		m_timelineVolumeTitleTip.Empty();
		m_timelineMacdTitleTip.Empty();
		m_timelineKdjTitleTip.Empty();
		m_timelineWrTitleTip.Empty();
		m_timelineRsiTitleTip.Empty();
		InvalidateRect(CRect(0, headerHeight, chartWidth, rect.Height()));
	}
}

void CFloatingWnd::SetStockId(const std::wstring& stockId)
{
	if (m_stock_id == stockId)
		return;
	m_stock_id = stockId;
	// 通知获取线程切换关注股票，线程自动重置计时器并立即获取新股数据
	CStockFetchThread::Instance().SetFocusStockId(m_stock_id);
	m_timelineScrollOffset = -1;
	// 切换股票时重置分屏各列的滚动偏移和数据点数
	m_splitScrollOffset[0] = m_splitScrollOffset[1] = m_splitScrollOffset[2] = -1;
	m_splitLastTotalPoints[0] = m_splitLastTotalPoints[1] = m_splitLastTotalPoints[2] = 0;
	// 切换股票后强制重算技术指标模型缓存
	m_indicatorLoaded = false;
	m_lastIndicatorDataSize = -1;
	// 切换股票时重置可见点数为当前模式的默认值，避免旧值导致新股票数据显示异常
	if (m_viewMode == UI_VIEW_DAY_KLINE)
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_1DAY;
	else if (m_viewMode == UI_VIEW_MIN5_KLINE)
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_5MIN;
	else if (m_viewMode == UI_VIEW_MIN30_KLINE)
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_30MIN;
	else
	{
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_1MIN;
		// 分时模式下，根据新股票是否为基金自动切换净值曲线显示
		m_showJZCurve = CCommon::IsFundCode(m_stock_id);
	}
	Invalidate();
}

void CFloatingWnd::ToggleKLineMode()
{
	m_viewMode = (m_viewMode == UI_VIEW_DAY_KLINE) ? UI_VIEW_TIMELINE : UI_VIEW_DAY_KLINE;
	m_showBollBands = (m_viewMode != UI_VIEW_DAY_KLINE);
	m_btnBoll.SetWindowText(_T("BL"));
	m_timelineScrollOffset = -1;  // 自动滚动到末尾
	m_timelineVisibleCount = 30;  // 切回分时显示最新走势
	m_showTrendView = false;
	m_showChipPeak = (m_viewMode == UI_VIEW_DAY_KLINE);
	m_showMA = (m_viewMode == UI_VIEW_DAY_KLINE);
	m_showJZCurve = (m_viewMode == UI_VIEW_TIMELINE) && CCommon::IsFundCode(m_stock_id);  // 分时+基金默认显示净值
	ResetHoverState();
	UpdateModeButtons();
	UpdatePeriodComboVisibility();

	if (m_viewMode == UI_VIEW_DAY_KLINE)
	{
		EnsureChipPeakData();
	}
	Invalidate();
}

void CFloatingWnd::UpdateModeButtons()
{
	if (m_btnTimeLine.GetSafeHwnd() && m_btnKLine.GetSafeHwnd())
	{
		if (m_viewMode == UI_VIEW_DAY_KLINE)
		{
			m_btnTimeLine.SetWindowText(_T("分时"));
			m_btnKLine.SetWindowText(_T("日K"));
		}
		else if (m_viewMode == UI_VIEW_MIN5_KLINE)
		{
			m_btnTimeLine.SetWindowText(_T("分时"));
			m_btnKLine.SetWindowText(_T("日K"));
		}
		else if (m_viewMode == UI_VIEW_MIN30_KLINE)
		{
			m_btnTimeLine.SetWindowText(_T("分时"));
			m_btnKLine.SetWindowText(_T("日K"));
		}
		else
		{
			m_btnTimeLine.SetWindowText(_T("分时"));
			m_btnKLine.SetWindowText(_T("日K"));
		}
		// 分时/5分/30分/日K为自绘按钮，当前界面背景由OnDrawItem用浅蓝色高亮，
		// 不再设置pushbutton样式（会覆盖BS_OWNERDRAW导致按钮不显示）
		m_btnTimeLine.Invalidate();
		m_btnMin5KLine.Invalidate();
		m_btnMin30KLine.Invalidate();
		m_btnKLine.Invalidate();

		if (m_btnMA.GetSafeHwnd()) m_btnMA.Invalidate();
		if (m_btnBoll.GetSafeHwnd()) m_btnBoll.Invalidate();
		SafeSetButtonStyle(m_btnIndicatorMACD, m_showKdjChart ? BS_DEFPUSHBUTTON : BS_FLAT);
		if (m_btnIndicatorMACD.GetSafeHwnd()) m_btnIndicatorMACD.Invalidate();
		SafeSetButtonStyle(m_btnChipPeak, m_showChipPeak ? BS_DEFPUSHBUTTON : BS_FLAT);
		SafeSetButtonStyle(m_btnOrderBook, !m_showChipPeak ? BS_DEFPUSHBUTTON : BS_FLAT);
		SafeSetButtonStyle(m_btnTickDetail, m_showTickDetail ? BS_DEFPUSHBUTTON : BS_FLAT);

		/*SafeSetButtonStyle(m_btnExpand, m_expandedMode ? BS_FLAT : BS_DEFPUSHBUTTON);
		m_btnExpand.SetWindowText(m_expandedMode ? _T("△") : _T("▽"));*/

		// KDJ/WR/RSI/MACD/MA/BL按钮在所有模式下显示（除总览模式外）；
		// 放大模式只是隐藏副图，左侧按钮区域布局正确，不再隐藏按钮，CJL按钮已移除
		bool showIndicatorBtns = m_viewMode != UI_VIEW_OVERVIEW;
		SafeShowWindow(m_btnIndicatorCJL, false);
		SafeShowWindow(m_btnIndicatorMACD, showIndicatorBtns);
		SafeShowWindow(m_btnIndicatorKDJ, showIndicatorBtns);
		SafeShowWindow(m_btnIndicatorWR, showIndicatorBtns);
		SafeShowWindow(m_btnIndicatorRSI, showIndicatorBtns);
		// MA/BL按钮与指标按钮同区域
		SafeShowWindow(m_btnMA, showIndicatorBtns);
		SafeShowWindow(m_btnBoll, showIndicatorBtns);
	}
}

void CFloatingWnd::UpdatePeriodComboVisibility()
{
	// MA/BL按钮与指标按钮同区域，放大模式下保持显示
	bool showIndicatorBtns = m_viewMode != UI_VIEW_OVERVIEW;
	SafeShowWindow(m_btnMA, showIndicatorBtns);

	if (m_btnMin5KLine.GetSafeHwnd())
	{
		// 5分按钮作为主模式按钮之一，始终显示
		m_btnMin5KLine.ShowWindow(SW_SHOW);
	}

	if (m_btnMin30KLine.GetSafeHwnd())
	{
		// 30分按钮作为主模式按钮之一，始终显示
		m_btnMin30KLine.ShowWindow(SW_SHOW);
	}

	SafeShowWindow(m_btnBoll, showIndicatorBtns);
	SafeShowWindow(m_btnChipPeak, m_viewMode != UI_VIEW_OVERVIEW);
	SafeShowWindow(m_btnTickDetail, m_viewMode != UI_VIEW_OVERVIEW);
	SafeShowWindow(m_btnOrderBook, m_viewMode != UI_VIEW_OVERVIEW);
}

BOOL CFloatingWnd::OnMouseWheel(UINT nFlags, short zDelta, CPoint pt)
{
	// 分时界面分屏模式：滚轮用于平移对应列的滚动偏移（visibleCount固定，不做缩放）
	if (m_viewMode == UI_VIEW_TIMELINE)
	{
		CRect clientRect;
		GetClientRect(&clientRect);
		ScreenToClient(&pt);
		const int yAxisWidth = g_data.RDPI(priceWidth);
		const int obWidth = ORDER_BOOK_WIDTH;
		const int splitChartWidth = clientRect.Width() - obWidth;
		const SplitTimelineColumns wheelCols = CalcSplitTimelineColumns(splitChartWidth);
		int wheelCol = HitTestSplitTimelineColumn(wheelCols, pt.x, yAxisWidth);
		if (wheelCol < 0)
			wheelCol = 2;  // 默认分时列

		// 获取该列的数据点数、固定可见根数和时间文本
		int totalPoints = 0;
		int visibleCount = 0;
		std::vector<std::string> colTimeTexts;
		{
			std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
			auto stockData = g_data.GetStockData(m_stock_id);
			if (stockData)
			{
				if (wheelCol == 0)
				{
					auto min30Obj = stockData->getMin30KLineData();
					if (min30Obj)
					{
						totalPoints = static_cast<int>(min30Obj->data.size());
						colTimeTexts.reserve(min30Obj->data.size());
						for (const auto& kp : min30Obj->data)
							colTimeTexts.push_back(kp.day);
					}
					visibleCount = s_30minCount;
				}
				else if (wheelCol == 1)
				{
					auto min5Obj = stockData->getMin5KLineData();
					if (min5Obj)
					{
						totalPoints = static_cast<int>(min5Obj->data.size());
						colTimeTexts.reserve(min5Obj->data.size());
						for (const auto& kp : min5Obj->data)
							colTimeTexts.push_back(kp.day);
					}
					visibleCount = s_5minCount;
				}
				else
				{
					auto timelineData = stockData->getTimelineData();
					if (timelineData)
					{
						totalPoints = static_cast<int>(timelineData->data.size());
						colTimeTexts.reserve(timelineData->data.size());
						for (const auto& tp : timelineData->data)
							colTimeTexts.push_back(tp.time);
					}
					visibleCount = s_timeLineCount;
				}
			}
		}
		visibleCount = min(visibleCount, totalPoints);
		int maxOffset = max(0, totalPoints - visibleCount);
		int step = max(1, visibleCount / 4);  // 每次滚动平移约1/4可见区
		int& scrollOffset = m_splitScrollOffset[wheelCol];
		// 确保offset在有效范围内
		if (scrollOffset < 0) scrollOffset = maxOffset;
		int newOffset = scrollOffset;
		if (zDelta > 0)
			newOffset = max(0, scrollOffset - step);   // 向上滚：看更早的数据
		else
			newOffset = min(maxOffset, scrollOffset + step);  // 向下滚：看更新的数据
		if (newOffset != scrollOffset)
		{
			scrollOffset = newOffset;
			Invalidate();
		}
		// 联动：以本列最后一根可见K线的时间为锚点，对齐其余两列
		int lastIdx = min(newOffset + visibleCount - 1, totalPoints - 1);
		if (lastIdx >= 0 && lastIdx < static_cast<int>(colTimeTexts.size()))
			SyncSplitScrollByAnchor(wheelCol, colTimeTexts[lastIdx]);
		return TRUE;
	}

	// 分时图模式/5分钟K线模式/日K线模式：滚轮缩放可见数据点数
	if (m_viewMode != UI_VIEW_OVERVIEW)
	{
		int minVisible;              // 最大放大倍率：与"+"按钮一致
		int maxVisible;              // 最小缩放上限：根据模式不同
		if (m_viewMode == UI_VIEW_DAY_KLINE)
		{
			minVisible = TIME_LINE_VISIBLE_COUNT_1DAY;
			maxVisible = 750;        // 日K线：最多显示约3年
		}
		else if (m_viewMode == UI_VIEW_MIN5_KLINE)
		{
			minVisible = TIME_LINE_VISIBLE_COUNT_5MIN;
			maxVisible = 480;        // 5分K线
		}
		else if (m_viewMode == UI_VIEW_MIN30_KLINE)
		{
			minVisible = TIME_LINE_VISIBLE_COUNT_30MIN;
			maxVisible = 480;        // 30分K线
		}
		else
		{
			minVisible = TIME_LINE_VISIBLE_COUNT_1MIN;
			maxVisible = 240;        // 分时：1天240分钟
		}
		// 获取实际数据点数
		int totalPoints = 0;
		{
			std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
			auto stockData = g_data.GetStockData(m_stock_id);
			if (stockData)
			{
				if (m_viewMode == UI_VIEW_DAY_KLINE)
				{
					auto klineObj = stockData->getKLineData();
					if (klineObj)
						totalPoints = static_cast<int>(klineObj->data.size());
				}
				else if (m_viewMode == UI_VIEW_MIN5_KLINE)
				{
					auto min5KLineObj = stockData->getMin5KLineData();
					if (min5KLineObj)
						totalPoints = static_cast<int>(min5KLineObj->data.size());
				}
				else if (m_viewMode == UI_VIEW_MIN30_KLINE)
				{
					auto min30KLineObj = stockData->getMin30KLineData();
					if (min30KLineObj)
						totalPoints = static_cast<int>(min30KLineObj->data.size());
				}
				else
				{
					auto timelineData = stockData->getTimelineData();
					if (timelineData)
						totalPoints = static_cast<int>(timelineData->data.size());
				}
			}
		}
		int effectiveMax = min(maxVisible, max(totalPoints, minVisible));
		int newCount = m_timelineVisibleCount;
		if (zDelta > 0)
		{
			// 向上滚：放大（减少可见点数，逐步缩小，最终倍率与"+"按钮一致）
			newCount = max(minVisible, m_timelineVisibleCount - TIME_LINE_VISIBLE_COUNT_STEP);
		}
		else
		{
			// 向下滚：缩小（增加可见点数）
			newCount = min(effectiveMax, m_timelineVisibleCount + TIME_LINE_VISIBLE_COUNT_STEP);
		}
		if (newCount != m_timelineVisibleCount)
		{
			// 计算鼠标位置对应的全局数据索引（以鼠标为中心缩放）
			CRect clientRect;
			GetClientRect(&clientRect);
			ScreenToClient(&pt);
			const int yAxisWidth = g_data.RDPI(priceWidth);
			const int stockListWidth = (m_showStockList && m_viewMode != UI_VIEW_TIMELINE) ? g_data.RDPI(65) : 0;
			int chartLeft = stockListWidth + yAxisWidth;
			const int orderBookWidth = ORDER_BOOK_WIDTH;
			int chartWidth = clientRect.Width() - orderBookWidth;
			int effectiveWidth = chartWidth - chartLeft;
			if (m_viewMode == UI_VIEW_TIMELINE)
			{
				// 分屏：按鼠标所在列计算缩放中心
				const SplitTimelineColumns wheelCols = CalcSplitTimelineColumns(chartWidth);
				int wheelCol = HitTestSplitTimelineColumn(wheelCols, pt.x, yAxisWidth);
				if (wheelCol < 0)
					wheelCol = 2;
				chartLeft = wheelCols.x[wheelCol] + yAxisWidth;
				effectiveWidth = wheelCols.w[wheelCol] - yAxisWidth;
			}
			int adjX = pt.x - chartLeft;

			// 鼠标在可见区域中的比例位置
			float ratio = 0.5f;
			if (effectiveWidth > 0 && adjX >= 0 && adjX < effectiveWidth)
			{
				ratio = static_cast<float>(adjX) / effectiveWidth;
			}
			else if (adjX >= effectiveWidth)
			{
				ratio = 1.0f;
			}

			// 鼠标对应的全局数据索引
			int mouseGlobalIndex = m_timelineScrollOffset + static_cast<int>(ratio * m_timelineVisibleCount);

			// 新的 scrollOffset 应使鼠标位置对应的数据索引在缩放后仍处于相同比例位置
			int newOffset = mouseGlobalIndex - static_cast<int>(ratio * newCount);
			int maxOffset = max(0, totalPoints - newCount);
			newOffset = max(0, min(newOffset, maxOffset));

			m_timelineVisibleCount = newCount;
			m_timelineScrollOffset = newOffset;
			Invalidate();
		}
		return TRUE;
	}

	if (m_viewMode != UI_VIEW_OVERVIEW)
	{
		return CWnd::OnMouseWheel(nFlags, zDelta, pt);
	}

	const int headerHeight = g_data.RDPI(26);

	auto stockCodes = g_data.m_setting_data.m_stock_codes;
	int totalRows = (int)stockCodes.size();
	if (totalRows == 0)
	{
		return CWnd::OnMouseWheel(nFlags, zDelta, pt);
	}

	int totalTableH = headerHeight + totalRows * headerHeight;

	// 计算状态栏高度
	CDC* pDC = GetDC();
	if (!pDC)
	{
		return CWnd::OnMouseWheel(nFlags, zDelta, pt);
	}
	CSize textSize = pDC->GetTextExtent(_T("Ay"));
	ReleaseDC(pDC);

	const int statusBarHeight = textSize.cy + g_data.RDPI(6);

	// 可滚动区域 = 总高度 - 表头 - 状态栏
	CRect rect;
	GetClientRect(&rect);
	int availableHeight = rect.Height() - headerHeight - statusBarHeight;
	int maxScrollOffset = max(0, totalTableH - availableHeight);

	if (maxScrollOffset == 0)
	{
		return CWnd::OnMouseWheel(nFlags, zDelta, pt);
	}

	int newPos = m_vScrollOffset;

	if (zDelta > 0)
	{
		newPos -= headerHeight;
	}
	else
	{
		newPos += headerHeight;
	}

	newPos = max(0, min(newPos, maxScrollOffset));

	if (newPos != m_vScrollOffset)
	{
		m_vScrollOffset = newPos;
		Invalidate();
		return TRUE;
	}

	return CWnd::OnMouseWheel(nFlags, zDelta, pt);
}

void CFloatingWnd::OnBnClickedTimeLineBtn()
{
	g_data.SetCurrentViewMode(UI_VIEW_TIMELINE);
	if (m_viewMode != UI_VIEW_TIMELINE)
	{
		SetTimelineModeDefaults();
		UpdateModeButtons();
		UpdatePeriodComboVisibility();
		EnsureChipPeakData();
		Invalidate();
	}
}

void CFloatingWnd::OnBnClickedKLineBtn()
{
	g_data.SetCurrentViewMode(UI_VIEW_DAY_KLINE);
	if (m_viewMode != UI_VIEW_DAY_KLINE)
	{
		SetDayKLineModeDefaults();
		UpdateModeButtons();
		UpdatePeriodComboVisibility();
		EnsureChipPeakData();
		Invalidate();
	}
}

void CFloatingWnd::OnBnClickedIndicatorMACDSignalBtn()
{
	// 可见的MACD按钮（IDC_INDICATOR_MACD_SIGNAL_BTN）：点击切换下方KDJ/WR/RSI指标
	// 图形区域的显示/隐藏（默认隐藏，点击显示，再点隐藏；左侧KDJ/WR/RSI按钮始终显示，只隐藏图形区域）
	m_showKdjChart = !m_showKdjChart;
	SafeSetButtonStyle(m_btnIndicatorMACD, m_showKdjChart ? BS_DEFPUSHBUTTON : BS_FLAT);
	m_timelineMacdTitleTip.Empty();
	m_timelineKdjTitleTip.Empty();
	m_timelineWrTitleTip.Empty();
	m_timelineRsiTitleTip.Empty();
	if (!m_showKdjChart)
		ResetHoverState();
	Invalidate();
}

void CFloatingWnd::OnBnClickedChipPeakBtn()
{
	// 切到筹码峰模式：退出明细模式
	m_showTickDetail = false;
	m_showChipPeak = !m_showChipPeak;
	SafeSetButtonStyle(m_btnTickDetail, m_showTickDetail ? BS_DEFPUSHBUTTON : BS_FLAT);
	SafeSetButtonStyle(m_btnChipPeak, m_showChipPeak ? BS_DEFPUSHBUTTON : BS_FLAT);
	SafeSetButtonStyle(m_btnOrderBook, !m_showChipPeak ? BS_DEFPUSHBUTTON : BS_FLAT);

	EnsureChipPeakData();
	Invalidate();
}

void CFloatingWnd::OnBnClickedOrderBookBtn()
{
	// 切到盘口模式：退出明细模式
	m_showTickDetail = false;
	m_showChipPeak = !m_showChipPeak;
	SafeSetButtonStyle(m_btnTickDetail, m_showTickDetail ? BS_DEFPUSHBUTTON : BS_FLAT);
	SafeSetButtonStyle(m_btnChipPeak, m_showChipPeak ? BS_DEFPUSHBUTTON : BS_FLAT);
	SafeSetButtonStyle(m_btnOrderBook, !m_showChipPeak ? BS_DEFPUSHBUTTON : BS_FLAT);

	EnsureChipPeakData();
	Invalidate();
}

void CFloatingWnd::OnBnClickedTickDetailBtn()
{
	// 明细(MX)模式：切走时保留原PK/CM状态，进入时显示成交明细
	m_showTickDetail = !m_showTickDetail;
	SafeSetButtonStyle(m_btnTickDetail, m_showTickDetail ? BS_DEFPUSHBUTTON : BS_FLAT);
	SafeSetButtonStyle(m_btnChipPeak, (!m_showTickDetail && m_showChipPeak) ? BS_DEFPUSHBUTTON : BS_FLAT);
	SafeSetButtonStyle(m_btnOrderBook, (!m_showTickDetail && !m_showChipPeak) ? BS_DEFPUSHBUTTON : BS_FLAT);
	Invalidate();
}

void CFloatingWnd::OnBnClickedExpandBtn()
{
	m_expandedMode = !m_expandedMode;
	/*m_btnExpand.SetWindowText(m_expandedMode ? _T("△") : _T("▽"));
	SafeSetButtonStyle(m_btnExpand, m_expandedMode ? BS_FLAT : BS_DEFPUSHBUTTON);*/
	Invalidate();
}

void CFloatingWnd::OnBnClickedToggleStockListBtn()
{
	m_showStockList = !m_showStockList;
	UpdateModeButtons();
	Invalidate();
	// 强制重绘指标按钮，避免位置变化后按钮不显示
	if (!m_expandedMode)
	{
		m_btnIndicatorKDJ.Invalidate();
		m_btnIndicatorWR.Invalidate();
		m_btnIndicatorRSI.Invalidate();
	}
}

void CFloatingWnd::SafeSetWindowPos(CWnd& wnd, int x, int y, int cx, int cy)
{
	if (!wnd.GetSafeHwnd()) return;
	CRect curRect;
	wnd.GetWindowRect(&curRect);
	wnd.ScreenToClient(&curRect);
	// GetWindowRect返回屏幕坐标，需要转换
	CRect parentRect;
	CWnd* parent = wnd.GetParent();
	if (parent)
	{
		parent->ScreenToClient(&curRect);
	}
	if (curRect.left != x || curRect.top != y || curRect.Width() != cx || curRect.Height() != cy)
	{
		// 不用SWP_NOREDRAW：按钮位置变化后需要立即重绘，
		// 否则旧位置残留、新位置空白（尤其按钮移出主标题栏区域后，
		// 局部重绘不会覆盖按钮区域，残影更明显）
		wnd.SetWindowPos(nullptr, x, y, cx, cy, SWP_NOZORDER);
		wnd.Invalidate();
	}
}

void CFloatingWnd::SafeShowWindow(CWnd& wnd, bool show)
{
	if (!wnd.GetSafeHwnd()) return;
	bool curVisible = wnd.IsWindowVisible() != FALSE;
	if (curVisible != show)
	{
		wnd.ShowWindow(show ? SW_SHOW : SW_HIDE);
	}
}

void CFloatingWnd::SafeSetButtonStyle(CButton& btn, UINT style)
{
	if (!btn.GetSafeHwnd()) return;
	// GetButtonStyle返回的低8位是按钮样式
	UINT curStyle = btn.GetButtonStyle() & 0xFF;
	if (curStyle != (style & 0xFF))
	{
		btn.SetButtonStyle(style, TRUE);
	}
}

HBRUSH CFloatingWnd::OnCtlColor(CDC* pDC, CWnd* pWnd, UINT nCtlColor)
{
	return CWnd::OnCtlColor(pDC, pWnd, nCtlColor);
}

void CFloatingWnd::OnDrawItem(int nIDCtl, LPDRAWITEMSTRUCT lpDrawItemStruct)
{
	if (lpDrawItemStruct->CtlType != ODT_BUTTON) return;
	UINT nID = lpDrawItemStruct->CtlID;

	// 获取信号颜色
	COLORREF signalColor = CLR_INVALID;
	bool isActive = false;  // 按钮是否为当前选中状态
	bool isModeBtn = false; // 主模式按钮（分时/5分/30分/日K），当前界面时用浅蓝高亮
	if (nID == IDC_BOLL_BTN) { signalColor = m_bollSignalColor; isActive = m_showBollBands; }
	else if (nID == IDC_MA_BTN) { signalColor = m_maSignalColor; isActive = m_showMA; }
	else if (nID == IDC_INDICATOR_MACD_SIGNAL_BTN) { signalColor = m_macdSignalColor; isActive = (m_timelineIndicator == TimelineIndicator::MACD); }
	else if (nID == IDC_INDICATOR_KDJ_BTN) { signalColor = m_kdjSignalColor; isActive = (m_timelineIndicator == TimelineIndicator::KDJ); }
	else if (nID == IDC_INDICATOR_WR_BTN) { signalColor = m_wrSignalColor; isActive = (m_timelineIndicator == TimelineIndicator::WR); }
	else if (nID == IDC_INDICATOR_RSI_BTN) { signalColor = m_rsiSignalColor; isActive = (m_timelineIndicator == TimelineIndicator::RSI); }
	// 主模式按钮：当前界面用浅蓝色背景高亮，帮助快速识别所处界面
	else if (nID == IDC_TIMELINE_BTN) { isModeBtn = true; isActive = (m_viewMode == UI_VIEW_TIMELINE || m_viewMode == UI_VIEW_AUCTION); }
	else if (nID == IDC_MIN5_KLINE_BTN) { isModeBtn = true; isActive = (m_viewMode == UI_VIEW_MIN5_KLINE); }
	else if (nID == IDC_MIN30_KLINE_BTN) { isModeBtn = true; isActive = (m_viewMode == UI_VIEW_MIN30_KLINE); }
	else if (nID == IDC_KLINE_BTN) { isModeBtn = true; isActive = (m_viewMode == UI_VIEW_DAY_KLINE); }

	CDC dc;
	dc.Attach(lpDrawItemStruct->hDC);
	CRect rect = lpDrawItemStruct->rcItem;

	// 判断按钮状态
	bool isSelected = (lpDrawItemStruct->itemState & ODS_SELECTED) != 0;

	// 背景色：有信号时用信号颜色；主模式按钮当前界面用浅蓝色高亮；
	// 其他按钮选中用浅灰，未选中用更浅灰
	COLORREF bgColor;
	if (signalColor != CLR_INVALID)
		bgColor = signalColor;
	else if (isModeBtn && isActive)
		bgColor = RGB(200, 225, 255);   // 当前界面主模式按钮：浅蓝
	else if (isActive)
		bgColor = RGB(225, 225, 225);
	else
		bgColor = RGB(245, 245, 245);

	// 按下时稍微变暗
	if (isSelected)
	{
		int r = max(0, GetRValue(bgColor) - 30);
		int g = max(0, GetGValue(bgColor) - 30);
		int b = max(0, GetBValue(bgColor) - 30);
		bgColor = RGB(r, g, b);
	}

	// 填充背景
	dc.FillSolidRect(rect, bgColor);

	// 绘制边框：选中状态用深色边框
	COLORREF borderColor = isActive ? RGB(0, 0, 128) : RGB(180, 180, 180);
	CPen pen(PS_SOLID, 1, borderColor);
	CPen* pOldPen = dc.SelectObject(&pen);
	dc.MoveTo(rect.left, rect.bottom - 1);
	dc.LineTo(rect.left, rect.top);
	dc.LineTo(rect.right - 1, rect.top);
	dc.LineTo(rect.right - 1, rect.bottom - 1);
	dc.LineTo(rect.left, rect.bottom - 1);
	dc.SelectObject(pOldPen);

	// 绘制文字
	CString text;
	GetDlgItemText(nID, text);
	dc.SetBkMode(TRANSPARENT);
	// 有信号颜色时文字用白色，否则用黑色
	dc.SetTextColor(signalColor != CLR_INVALID ? RGB(255, 255, 255) : RGB(0, 0, 0));
	dc.DrawText(text, rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

	dc.Detach();
}

void CFloatingWnd::ApplySignalColors(COLORREF bollColor, COLORREF macdColor, COLORREF kdjColor, COLORREF wrColor, COLORREF rsiColor, COLORREF maColor)
{
	auto updateColor = [](COLORREF& storedColor, COLORREF newColor, CButton& btn) {
		if (storedColor == newColor) return;
		storedColor = newColor;
		if (btn.GetSafeHwnd())
			btn.Invalidate();
		};
	updateColor(m_bollSignalColor, bollColor, m_btnBoll);
	updateColor(m_macdSignalColor, macdColor, m_btnIndicatorMACD);
	updateColor(m_kdjSignalColor, kdjColor, m_btnIndicatorKDJ);
	updateColor(m_wrSignalColor, wrColor, m_btnIndicatorWR);
	updateColor(m_rsiSignalColor, rsiColor, m_btnIndicatorRSI);
	updateColor(m_maSignalColor, maColor, m_btnMA);
}

void CFloatingWnd::EnsureChipPeakData()
{
	if (m_showChipPeak)
	{
		bool needRequest = true;
		{
			std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
			auto stockData = g_data.GetStockData(m_stock_id);
			needRequest = !stockData || !stockData->chipDistribution.IsValid() || stockData->info.circulatingAShares <= 0;
		}

		if (needRequest)
		{
			// 通过 StockFetchThread 后台任务队列执行，避免创建临时线程
			std::wstring stockId = m_stock_id;
			CStockFetchThread::Instance().PostBackgroundTask([stockId]() {
				CStockFetchThread::Instance().FetchStockBasic(stockId);
				CStockFetchThread::Instance().FetchChipDistribution(stockId);
				// UI刷新由1秒定时器检查dirty标识驱动，此处仅更新数据
				});
		}
	}
}

void CFloatingWnd::ResetHoverState()
{
	m_isHoveringVolume = false;
	m_hoveredBarIndex = -1;
	m_hoverTip.Empty();
	m_timelineVolumeTitleTip.Empty();
	m_timelineMacdTitleTip.Empty();
	m_timelineKdjTitleTip.Empty();
}

void CFloatingWnd::SetTimelineModeDefaults()
{
	m_viewMode = UI_VIEW_TIMELINE;
	m_showBollBands = true;
	m_btnBoll.SetWindowText(_T("BL"));
	m_showMA = false;
	m_showTrendView = false;
	m_showChipPeak = false;
	m_showJZCurve = CCommon::IsFundCode(m_stock_id);  // 基金默认显示净值曲线
	m_timelineScrollOffset = -1;  // 自动滚动到末尾
	m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_1MIN;  // 显示最新走势
	// 重置分屏各列滚动偏移
	m_splitScrollOffset[0] = m_splitScrollOffset[1] = m_splitScrollOffset[2] = -1;
	m_splitLastTotalPoints[0] = m_splitLastTotalPoints[1] = m_splitLastTotalPoints[2] = 0;
	ResetHoverState();
}

void CFloatingWnd::SetDayKLineModeDefaults()
{
	m_viewMode = UI_VIEW_DAY_KLINE;
	m_showBollBands = true;
	m_btnBoll.SetWindowText(_T("BL"));
	m_showTrendView = false;  // 日K默认显示K线图
	m_showChipPeak = false;
	m_showJZCurve = false;
	m_showMA = false;
	m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_1DAY;  // 日K线初始缩放到最大，显示最新40根
	m_timelineScrollOffset = -1;  // 自动滚动到末尾
	ResetHoverState();
}

void CFloatingWnd::SetMin5KLineModeDefaults()
{
	m_viewMode = UI_VIEW_MIN5_KLINE;
	m_showBollBands = true;
	m_btnBoll.SetWindowText(_T("BL"));
	m_showMA = false;
	m_showJZCurve = false;
	m_showChipPeak = false;
	m_timelineScrollOffset = -1;  // 自动滚动到末尾
	m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_5MIN;  // 初始化缩放，显示最新40个数据点
	ResetHoverState();
}

void CFloatingWnd::SetMin30KLineModeDefaults()
{
	m_viewMode = UI_VIEW_MIN30_KLINE;
	m_showBollBands = true;
	m_btnBoll.SetWindowText(_T("BL"));
	m_showMA = false;
	m_showJZCurve = false;
	m_showChipPeak = false;  // 默认展示盘口，与5分钟视图保持一致
	m_timelineScrollOffset = -1;  // 自动滚动到末尾
	m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_30MIN;  // 初始化缩放，显示最新16个数据点
	ResetHoverState();
}

void CFloatingWnd::OnBnClickedMABtn()
{
	m_showMA = !m_showMA;
	if (m_showMA)
	{
		m_showBollBands = false;
		m_btnBoll.SetWindowText(_T("BL"));
	}
	if (m_btnMA.GetSafeHwnd()) m_btnMA.Invalidate();
	if (m_btnBoll.GetSafeHwnd()) m_btnBoll.Invalidate();
	Invalidate();
}

void CFloatingWnd::OnBnClickedMin5KLineBtn()
{
	g_data.SetCurrentViewMode(UI_VIEW_MIN5_KLINE);

	if (m_viewMode != UI_VIEW_MIN5_KLINE)
	{
		// 切换到5分钟K线模式
		SetMin5KLineModeDefaults();
		UpdateModeButtons();
		UpdatePeriodComboVisibility();
		EnsureChipPeakData();
		Invalidate();
	}
}

void CFloatingWnd::OnBnClickedMin30KLineBtn()
{
	g_data.SetCurrentViewMode(UI_VIEW_MIN30_KLINE);
	if (m_viewMode != UI_VIEW_MIN30_KLINE)
	{
		// 切换到30分钟K线模式
		SetMin30KLineModeDefaults();
		UpdateModeButtons();
		UpdatePeriodComboVisibility();
		EnsureChipPeakData();
		Invalidate();
	}
}

void CFloatingWnd::OnBnClickedBollBtn()
{
	// 布林带模式：点击切换显示/隐藏
	m_showBollBands = !m_showBollBands;
	if (m_showBollBands)
		m_showMA = false;
	m_btnBoll.SetWindowText(_T("BL"));
	if (m_btnBoll.GetSafeHwnd()) m_btnBoll.Invalidate();
	if (m_btnMA.GetSafeHwnd()) m_btnMA.Invalidate();
	Invalidate();
}

void CFloatingWnd::OnBnClickedZoomOutBtn()
{
	// 缩小：先放大到最大（与"+"按钮一致），然后移动到今天最开的位置（左边第一根线为9:30）
	if (m_viewMode == UI_VIEW_TIMELINE)
	{
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_1MIN;
		m_timelineScrollOffset = 0;  // 分时模式从9:30开始
	}
	else if (m_viewMode == UI_VIEW_DAY_KLINE)
	{
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_1DAY;
		m_timelineScrollOffset = 0;
	}
	else if (m_viewMode == UI_VIEW_MIN30_KLINE)
	{
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_30MIN;
		m_timelineScrollOffset = 0;
	}
	else
	{
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_5MIN;
		// 5分钟K线模式：找到当天第一根K线的索引作为scrollOffset
		m_timelineScrollOffset = 0;
		std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
		auto stockData = g_data.GetStockData(m_stock_id);
		if (stockData)
		{
			auto min5KLineObj = stockData->getMin5KLineData();
			if (min5KLineObj && !min5KLineObj->data.empty())
			{
				// 5分钟K线day格式为"YYYY-MM-DD HH:MM"，取最后一根的日期作为当天
				const auto& klineData = min5KLineObj->data;
				std::string todayDate = klineData.back().day.substr(0, 10);  // "YYYY-MM-DD"
				for (size_t i = 0; i < klineData.size(); i++)
				{
					if (klineData[i].day.compare(0, 10, todayDate) == 0)
					{
						m_timelineScrollOffset = static_cast<int>(i);
						break;
					}
				}
			}
		}
	}
	Invalidate();
}

void CFloatingWnd::OnBnClickedZoomInBtn()
{
	// 放大：显示最新40个数据点
	if (m_viewMode == UI_VIEW_TIMELINE)
	{
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_1MIN;
	}
	else if (m_viewMode == UI_VIEW_DAY_KLINE)
	{
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_1DAY;
	}
	else if (m_viewMode == UI_VIEW_MIN30_KLINE)
	{
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_30MIN;
	}
	else
	{
		m_timelineVisibleCount = TIME_LINE_VISIBLE_COUNT_5MIN;
	}

	m_timelineScrollOffset = -1;  // 自动滚动到末尾
	Invalidate();
}

void CFloatingWnd::OnBnClickedIndicatorMACDBtn()
{
	// CJL隐藏按钮（IDC_INDICATOR_MACD_BTN），不再使用
}

void CFloatingWnd::OnBnClickedIndicatorKDJBtn()
{
	// KDJ按钮两态切换：
	// 1) 当前MACD图:   切换J线叠加开/关
	// 2) 当前KDJ图:    切回MACD图并直接带上J线叠加
	if (m_timelineIndicator == TimelineIndicator::KDJ)
	{
		m_timelineIndicator = TimelineIndicator::MACD;
		m_overlayKDJInMacd = true;   // 从KDJ图切回MACD时直接带上J线叠加
	}
	else
	{
		m_timelineIndicator = TimelineIndicator::MACD;
		m_overlayKDJInMacd = !m_overlayKDJInMacd;   // 开/关切换
	}
	m_timelineMacdTitleTip.Empty();
	m_timelineKdjTitleTip.Empty();
	m_timelineWrTitleTip.Empty();
	m_timelineRsiTitleTip.Empty();
	Invalidate();
}

void CFloatingWnd::OnBnClickedIndicatorWRBtn()
{
	m_timelineIndicator = TimelineIndicator::WR;
	m_timelineMacdTitleTip.Empty();
	m_timelineKdjTitleTip.Empty();
	m_timelineWrTitleTip.Empty();
	m_timelineRsiTitleTip.Empty();
	Invalidate();
}

void CFloatingWnd::OnBnClickedIndicatorRSIBtn()
{
	m_timelineIndicator = TimelineIndicator::RSI;
	m_timelineMacdTitleTip.Empty();
	m_timelineKdjTitleTip.Empty();
	m_timelineWrTitleTip.Empty();
	m_timelineRsiTitleTip.Empty();
	Invalidate();
}

void CFloatingWnd::OnBnClickedCloseBtn()
{
	ReleaseCapture();
	PostMessage(IDM_CLOSE_WINDOW, 0, 0);
}

LRESULT CFloatingWnd::OnCloseWindow(WPARAM wParam, LPARAM lParam)
{
	if (GetSafeHwnd())
	{
		SetForegroundWindow();
		DestroyWindow();
	}

	g_data.SetCurrentViewMode(defualt_view_mode);
	return 0;
}

LRESULT CFloatingWnd::OnShowEditDialog(WPARAM wParam, LPARAM lParam)
{
	if (m_pendingEditStockCode.empty())
		return 0;

	std::wstring editCode = m_pendingEditStockCode;
	m_pendingEditStockCode.clear();

	AFX_MANAGE_STATE(AfxGetStaticModuleState());
	COptionsDlg dlg(editCode, AfxGetMainWnd());
	GetWindowRect(&dlg.m_refWndRect);
	if (dlg.DoModal() == IDOK && !dlg.m_stock_code.IsEmpty())
	{
		auto& codes = g_data.m_setting_data.m_stock_codes;
		for (auto& code : codes)
		{
			if (code == editCode)
			{
				code = dlg.m_stock_code.GetString();
				break;
			}
		}
		Invalidate();
	}
	return 0;
}

LRESULT CFloatingWnd::OnShowAddDialog(WPARAM wParam, LPARAM lParam)
{
	AFX_MANAGE_STATE(AfxGetStaticModuleState());
	COptionsDlg dlg(std::wstring(), AfxGetMainWnd());
	GetWindowRect(&dlg.m_refWndRect);
	if (dlg.DoModal() == IDOK && !dlg.m_stock_code.IsEmpty())
	{
		auto& codes = g_data.m_setting_data.m_stock_codes;
		codes.push_back(dlg.m_stock_code.GetString());
		g_data.SaveConfig();

		m_vScrollOffset = 0;
		Invalidate();
	}
	return 0;
}

LRESULT CFloatingWnd::OnShowTradeDialog(WPARAM wParam, LPARAM lParam)
{
	AFX_MANAGE_STATE(AfxGetStaticModuleState());
	//测试买卖点检测时暂时屏蔽交易记录弹窗
	CTradeRecordDialog dlg(this);
	dlg.SetTradeInfo(m_pendingTradeTime, m_pendingTradePrice, CString(m_stock_id.c_str()));
	dlg.DoModal();

	return 0;
}

void CFloatingWnd::OnDestroy()
{
	KillTimer(IDC_REFRESH_TIMER);
	KillTimer(IDC_BOLL_BLINK_TIMER);

	CWnd::OnDestroy();

	if (m_CTransparentWnd.GetSafeHwnd())
	{
		m_CTransparentWnd.DestroyWindow();
	}

	g_data.SetCurrentViewMode(defualt_view_mode);
}

void CFloatingWnd::OnTimer(UINT_PTR nIDEvent)
{
	if (nIDEvent == IDC_BOLL_BLINK_TIMER)
	{
		// 翻转布林带闪烁相位；仅当存在触轨时重绘图表区域，避免无意义刷新
		m_timelineChart.m_bollBlinkOn = !m_timelineChart.m_bollBlinkOn;
		if (m_timelineChart.m_bollAlertActive)
		{
			CRect rect;
			GetClientRect(&rect);
			PaintGeom g = CalcPaintGeom(rect.Width(), rect.Height());
			InvalidateRect(CRect(0, g.headerHeight, g.chartWidth, rect.Height()));
		}
	}
	else if (nIDEvent == IDC_REFRESH_TIMER)
	{
		// 1秒定时检查：图表和盘口分别判断，任一有变化才重绘
		bool needRedraw = false;
		if (m_chartDirty)
		{
			m_chartDirty = false;
			needRedraw = true;
		}
		if (m_orderBookDirty)
		{
			m_orderBookDirty = false;
			needRedraw = true;
		}
		// 分时模式：未闭合分时点的价格实时变化不会改变序列长度，但最后一根
		// MACD/KDJ/BOLL 柱需要跟随tick刷新。按3秒节流（与行情推送周期一致），
		// 且仅在已经在重绘时顺带刷新，不额外触发重绘 —— CPU 负担可忽略
		if (m_viewMode == UI_VIEW_TIMELINE && m_indicatorLoaded && needRedraw
			&& GetTickCount() - m_lastIndicatorRefreshTick >= 3000)
		{
			m_lastIndicatorRefreshTick = GetTickCount();
			m_lastIndicatorDataSize = -1;   // 本次重绘顺带重算指标模型
		}
		if (needRedraw)
			Invalidate();
	}
	CWnd::OnTimer(nIDEvent);
}