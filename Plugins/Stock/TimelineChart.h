#pragma once

#include "ChartContext.h"
#include "Common.h"
#include <StockDef.h>
#include <map>

// 走势图绘制模块
// 职责：绘制分时走势图、5分钟/30分钟/日K价格图、悬停覆盖层、价格区域标题栏等
class CTimelineChart
{
public:
	// 走势图悬停/交互状态
	struct HoverState {
		UIViewMode viewMode{ defualt_view_mode };
		bool isHoveringVolume{ false };
		int hoveredBarIndex{ -1 };
		STOCK::TimelinePoint hoveredData;
		STOCK::Price hoverMa1{ 0 }, hoverMa5{ 0 }, hoverMa10{ 0 }, hoverMa20{ 0 };
		STOCK::Price hoverPrevMa1{ 0 }, hoverPrevMa5{ 0 }, hoverPrevMa10{ 0 }, hoverPrevMa20{ 0 };
		CString hoverTip;
		CString timelinePriceTitleTip;
		CString timelineVolumeTitleTip;
		CString timelineMacdTitleTip;
		CString timelineKdjTitleTip;
		CString timelineWrTitleTip;
		CString timelineRsiTitleTip;
		bool showMA{ false };
		bool showBollBands{ true };
		bool showTrendView{ false };
		bool showChipPeak{ false };
		bool expandedMode{ false };
		int timelineScrollOffset{ -1 };
		int timelineVisibleCount{ 40 };
		int timelineLastTotalPoints{ 0 };
		std::wstring stockId;
		CPoint mousePos;
		// 信号颜色（由DrawPriceChartArea设置，供CFloatingWnd更新按钮文字颜色）
		COLORREF bollSignalColor{ CLR_INVALID };   // BL按钮信号颜色：超买=绿色，超卖=红色
		COLORREF macdSignalColor{ CLR_INVALID };   // MACD按钮信号颜色：金叉=红色，死叉=绿色
		COLORREF kdjSignalColor{ CLR_INVALID };     // KDJ按钮信号颜色
		COLORREF wrSignalColor{ CLR_INVALID };      // W&R按钮信号颜色
		COLORREF rsiSignalColor{ CLR_INVALID };     // RSI按钮信号颜色
		COLORREF maSignalColor{ CLR_INVALID };      // MA按钮信号颜色：金叉=红色，死叉=绿色
	};

	// 布林带触轨闪烁（由 CFloatingWnd 的闪烁定时器驱动）
	bool m_bollBlinkOn{ true };      // 闪烁相位：true=正常绘制，false=触轨的轨道隐藏一帧
	bool m_bollAlertActive{ false }; // 最近一次绘制是否存在处于闪烁窗口内的触轨（定时器据此决定是否重绘）

	// 单条轨道的闪烁跟踪：触轨上升沿开启 1 分钟闪烁窗口，离开轨道即复位，等待下次触轨重新计时
	struct BollBandBlinkTrack {
		bool touching{ false }; // 上一帧是否触轨（边沿检测缓存）
		bool active{ false };   // 闪烁窗口是否开启
		DWORD startTick{ 0 };   // 窗口开启时刻（GetTickCount）
	};
	// 一张图（分时/5分/30分）的上轨+下轨跟踪状态
	struct BollChartBlinkState {
		BollBandBlinkTrack upper;
		BollBandBlinkTrack lower;
	};
	// key = (股票代码, 视图模式)：分屏5分钟列与单独5分钟界面共享同一只股票的同一周期闪烁状态，
	// 避免切换视图时重新计时导致"分屏不闪、单独界面却闪"的不一致；不同周期/不同股票互不串扰
	std::map<std::pair<std::wstring, int>, BollChartBlinkState> m_bollBlinkTracks;

	// 分时图绘制
	void DrawTimelineHeader(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover);
	void DrawTimelineBackgroundHighlights(CDC& memDC, const TimelineDrawContext& ctx);
	// 分时/5分钟/30分钟背景涨跌色：较昨收 ±2% 浅色（上浅红/下浅绿）、±3% 浓色（上红/下绿），中间不变色
	void DrawTimelinePrevCloseBackground(CDC& memDC, const TimelineDrawContext& ctx);
	// 在指定区域绘制分时背景高亮（5分钟交替），供价格区/成交量/MACD/KDJ等区域复用
	static void DrawTimelineBackgroundHighlightsForArea(CDC& memDC, const TimelineDrawContext& ctx, int chartTop, int chartHeight);
	void DrawTimelineGridLines(CDC& memDC, const TimelineDrawContext& ctx);
	void DrawTimelinePriceLabels(CDC& memDC, const TimelineDrawContext& ctx);
	void DrawTimelineCostAndProfitLines(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover);
	void DrawTimelineGridAndLines(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover);
	void DrawTimelinePriceCurve(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover);
	void DrawTimelineHoverOverlay(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover);

	// K线模式价格图
	void DrawMin5KLinePriceChart(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover);
	void DrawDayKLinePriceChart(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover);
	// 5/30分钟K线交易日交替底色：主图上不同交易日以 #f8f8f8 / 白色 交替，方便分辨同一天的区间
	void DrawTradingDayBands(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover);

	// 价格区域（标题栏+走势图一体化）
	void DrawPriceChartArea(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int areaHeight, HoverState& hover);

private:
	// 绘制布林带上/中/下轨；enableBlink=true 时当前价触轨的轨道按 m_bollBlinkOn 闪烁
	void DrawBollBands(CDC& memDC, const TimelineDrawContext& ctx,
		int totalPoints, int xStep, double minPrice, double unitY,
		bool clampY, bool enableBlink, UIViewMode viewMode, const std::wstring& stockId);
};
