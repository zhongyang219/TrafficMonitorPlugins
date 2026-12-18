#pragma once

#include "ChartContext.h"
#include <StockDef.h>

// 状态栏/标题栏/持仓信息面板绘制
// 职责：绘制主标题栏、分时持仓信息栏、K线持仓信息栏、K线信息面板
// DrawRelatedStatusBar 使用的中间数据结构
struct RelatedBarContext
{
	std::wstring primaryCode;     // 主股票 code（配置了关联股票的那只）
	CString      primaryName;     // 主股票名称（用于告警消息）
	std::map<std::wstring, float> relatedCodes;
	bool isRelatedMode = false;
	bool showAvgDiff = false;
	double minAvgDiff = 0.0;
	double avgDiffPercent = 0.0;
	double maxAvgDiff = 0.0;
	double openAvgDiff = 0.0;     // 开盘时的平均涨跌幅（各关联股票开盘涨跌幅的均值）
	CString minAvgValueStr;
	CString avgValueStr;
	CString openAvgValueStr;
	CString maxAvgValueStr;
	CString trendArrowStr;
};

class CStatusBarPanel
{
public:
	// 绘制主标题栏（股票名称+现价+涨跌幅+MACD信号）
	// leftStart：文字绘制起始左侧（避开顶部按钮区），textMaxWidth：文字可用最大宽度
	static void DrawMainHeader(CDC& memDC, const STOCK::StockInfo& realtimeData, int windowWidth, int headerHeight,
		int leftStart = 0, int textMaxWidth = 0);

	// 绘制管理股票栏（关联股票状态栏，位于标题栏下方）
	void DrawRelatedStatusBar(CDC& memDC, int w, int topBarY, int singleBarHeight, const std::wstring& stockId, int viewMode);

	// 绘制系统状态栏（底部单行）
	void DrawSystemStatusBar(CDC& memDC, int w, int bottomBarY, int singleBarHeight);

	// 关联股票方向一致性告警的公共入口（FloatingWnd 在 OnPaint 末尾调用，避开绘制状态里弹窗）
	static void CheckRelatedConsensusAlertForStock(const std::wstring& stockId);

	static void ComputeAvgDiffStats(RelatedBarContext& ctx);
private:
	// 从 g_data 取关联股票/均幅数据，产出绘制上下文
	static RelatedBarContext BuildRelatedBarContext(const std::wstring& stockId, int viewMode);

	// 测量并创建字体：返回 dynFont / avgFont，pOldFont 由调用方保存
	// 非关联模式直接使用最大字号；关联模式测量压缩到 fit 宽度
	static void ComputeBarFont(CDC& memDC, int w, const RelatedBarContext& ctx,
		CFont& dynFont, CFont& avgFont, CFont*& pOldFont);

	// 关联模式：左侧每列绘制关联股票的涨跌幅+背景色+趋势箭头
	static void DrawRelatedModeColumns(CDC& memDC, int w, int topBarY, int singleBarHeight,
		const RelatedBarContext& ctx);

	// 右侧均幅区域：红绿渐变背景 + min/avg/max 数值 + 左侧趋势箭头
	static void DrawAvgDiffArea(CDC& memDC, int w, int topBarY, int singleBarHeight,
		const RelatedBarContext& ctx, CFont& avgFont);

	// 非关联（默认指数）模式：等分列宽，每列画名称+价格+涨跌幅
	static void DrawDefaultModeColumns(CDC& memDC, int w, int topBarY, int singleBarHeight,
		const RelatedBarContext& ctx);

	// 检查关联股票方向一致性：有效关联股票中>=80%同涨或同跌时弹窗告警（带冷却防抖）
	static void CheckRelatedConsensusAlert(const RelatedBarContext& ctx);
};