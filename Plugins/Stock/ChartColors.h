#pragma once

#include <afxwin.h>
#include <algorithm>
#include <cmath>

// 图表绘制共享颜色常量
// 注：这些颜色宏在各图表模块（CStockListPanel/COrderBookPanel/CChartPrice 等）间共享

#define COLOR_WHITE               RGB(255, 255, 255)
#define COLOR_BLACK               RGB(0, 0, 0)

#define COLOR_RED_UP			  RGB(179, 64, 65)    // 红色-上涨/盈利
#define COLOR_GREEN_DOWN          RGB(44, 144, 51)    // 绿色-下跌/亏损
#define COLOR_GRAY_TEXT           RGB(102, 102, 102)  // 灰色文字
#define COLOR_GRAY_GRID           RGB(200, 200, 200)  // 浅灰网格线
#define COLOR_GRAY_MIDDLE         RGB(140, 140, 140)  // 中灰虚线
#define COLOR_DARK_GRAY_BORDER    RGB(80, 80, 80)     // 深灰边框
#define COLOR_GRAY_PURPLE         RGB(154, 151, 157)  // 灰紫色
#define COLOR_BLUE_COST           RGB(0, 43, 204)     // 深蓝色成本线

#define COLOR_BLUE_AVG1           RGB(0, 0, 230)      // 蓝色-1年均线
#define COLOR_GREEN_AVG2          RGB(0, 166, 235)    // 2年均线
#define COLOR_GREEN_AVG3          RGB(169, 102, 186)  // 3年均线
#define COLOR_LIGHT_BLUE          RGB(210, 235, 255)  // 淡蓝色背景
#define COLOR_LIGHT_GREEN         RGB(102, 255, 146)  // 淡绿色背景//RGB(210, 245, 210)  // 淡绿色背景
#define COLOR_LIGHT_RED_BG        RGB(254, 219, 205)  // MACD图DIF上行区间浅红背景
#define COLOR_LIGHT_GREEN_BG      RGB(208, 254, 218)  // 分时图昨收下方浅绿背景
#define COLOR_GOLDEN              RGB(200, 150, 0)    // 黄金色
#define COLOR_DARK_ORANGE         RGB(199, 110, 0)    // 暗橙色
#define COLOR_MACD_SUB            RGB(180, 180, 180)  // MACD辅助线浅灰色

// MACD柱分段配色：以每段连续柱的最高峰/最低峰为界，峰前（上升/下降段）深色，峰后（回落段）浅色
#define COLOR_MACD_BAR_UP_DARK    RGB(255, 13, 0)    // 水上红柱 0轴→最高峰（深红）
#define COLOR_MACD_BAR_UP_LIGHT   RGB(166,127,69)  // 水上红柱 最高峰→0轴（浅红）
#define COLOR_MACD_BAR_DOWN_DARK  RGB(6, 50, 8)     // 水下绿柱 0轴→最低峰（深绿）
#define COLOR_MACD_BAR_DOWN_LIGHT RGB(6,255,71)  // 水下绿柱 最低峰→0轴（浅绿）

// 涨幅/盈亏背景颜色
#define COLOR_BG_LIGHT_RED        RGB(255, 159, 159)    // 0- 3% 红色背景
#define COLOR_BG_RED              RGB(220, 80, 80)    // >= 6% 红色背景
#define COLOR_BG_DEEP_RED         RGB(160, 20, 20)    // >= 3-6% 深红色背景
#define COLOR_BG_PURPLE           RGB(160, 50, 160)   // >= 6% 紫色背景
#define COLOR_BG_LIGHT_GREEN      RGB(0, 205, 3)    // <= 0~-3% 绿色背景
#define COLOR_BG_GREEN            RGB(0, 128, 0)    // <= -3~-6% 绿色背景
#define COLOR_BG_DARK_GREEN       RGB(0, 30, 0)    // <= -6% 墨绿色背景
#define COLOR_BG_DEEP_GREEN       RGB(0, 136, 153)    // <= -10% 墨绿色背景
// 三列布林轨道对比高亮：上轨最大者用暗红，下轨最小者用墨绿
#define COLOR_BG_DARK_RED         RGB(139, 0, 0)      // 暗红色（布林上轨最大值）

// 标题栏字体自适应：按可用宽高按比例缩小当前字体，避免文字超出标题栏范围。
// sampleText 为将要绘制的完整文本，用于测量所需宽高；success 返回是否已创建缩放字体。
// scalePercent 为基准缩放比例（如分屏标题固定缩小为75）；调用方负责 SelectObject 与恢复原字体。
inline bool CreateFittedTitleFont(CDC& dc, const CString& sampleText, int availableWidth, int availableHeight,
	CFont& outFont, int minFontHeight = 8, int scalePercent = 100)
{
	if (availableWidth <= 0 || availableHeight <= 0)
		return false;

	CSize textSize = dc.GetTextExtent(sampleText);
	int textWidth = static_cast<int>(textSize.cx);
	int textHeight = static_cast<int>(textSize.cy);
	if (textWidth <= 0 || textHeight <= 0)
		return false;

	// 允许 >100（放大），同时受可用宽度/高度限制
	int ratio = (std::max)(10, scalePercent);
	if (textWidth > availableWidth)
		ratio = (std::min)(ratio, (std::max)(10, availableWidth * 100 / textWidth));
	if (textHeight > availableHeight)
		ratio = (std::min)(ratio, (std::max)(10, availableHeight * 100 / textHeight));
	if (ratio == 100)
		return false;   // 与当前字体一致，无需缩放

	// 注意：内存DC默认的 System 是光栅字体，只能固定字号，改了 lfHeight 也不会生效，
	// 因此统一改用 TrueType 字体（微软雅黑）按目标像素高度创建，并实测校准。
	auto createFont = [&outFont](int pixelHeight) {
		LOGFONT lf;
		memset(&lf, 0, sizeof(lf));
		lf.lfHeight = -pixelHeight;
		lf.lfWeight = FW_NORMAL;
		lf.lfCharSet = DEFAULT_CHARSET;
		lf.lfQuality = CLEARTYPE_QUALITY;
		lf.lfPitchAndFamily = DEFAULT_PITCH | FF_SWISS;
		wcscpy_s(lf.lfFaceName, L"Microsoft YaHei");
		return outFont.CreateFontIndirect(&lf) != FALSE;
		};

	// 目标渲染高度：按比例缩小，但保证不低于 floorPx，避免字体过小看不到
	int floorPx = (std::max)(9, minFontHeight);
	int desiredCy = (std::max)(floorPx, textHeight * ratio / 100);

	// 迭代创建并实测渲染高度，直到不超过目标高度（最多3次，尺寸不会无限缩小）
	int pixelHeight = desiredCy;
	for (int attempt = 0; attempt < 3; attempt++)
	{
		if (!createFont(pixelHeight))
			return false;
		CFont* oldFont = dc.SelectObject(&outFont);
		CSize fittedSize = dc.GetTextExtent(sampleText);
		dc.SelectObject(oldFont);
		int fittedCy = static_cast<int>(fittedSize.cy);
		if (fittedCy <= desiredCy || fittedCy <= 0)
			break;
		int nextHeight = (std::max)(floorPx, pixelHeight * desiredCy / fittedCy);
		if (nextHeight >= pixelHeight)
			break;
		outFont.DeleteObject();
		pixelHeight = nextHeight;
	}
	return true;
}

// 字体缩放百分比（相对内存DC默认字体，100=不缩放，>100 放大）；两者相互独立，可分别调整
constexpr int MAIN_HEADER_FONT_SCALE = 95;   // 主标题栏
constexpr int AXIS_LABEL_FONT_SCALE = 92;    // 坐标轴刻度标签（左侧价格/成交量）
// 图表标题栏统一字体：走势图、成交量、净流入、MACD 使用同一基准比例与最小字号，
// 空间不足时再按可用宽高等比缩小，保证宽列下四者字号一致
constexpr int TITLE_BAR_FONT_SCALE = 128;
constexpr int TITLE_BAR_MIN_FONT_HEIGHT = 9;

// 创建按比例缩小后的界面字体（用于价格/成交量刻度标签等），scalePercent 为百分比
// 说明：内存DC默认的 System 是光栅字体，无法缩放到任意字号，因此统一改用 TrueType 字体
inline bool CreateScaledUiFont(CDC& dc, CFont& outFont, int scalePercent = AXIS_LABEL_FONT_SCALE)
{
	return CreateFittedTitleFont(dc, _T("0123456789"), 100000, 100000, outFont, 9, scalePercent);
}

inline COLORREF GetChangeColor(double diffPercent)
{
	COLORREF bgColor = COLOR_LIGHT_RED_BG;
	if (diffPercent >= 0.0)
	{
		// 红：>=6 紫/深红，>=3 红，其余浅红
		if (diffPercent >= 6.0) { bgColor = COLOR_BG_PURPLE; }
		else if (diffPercent >= 3.0) { bgColor = COLOR_BG_DEEP_RED; }
		else { bgColor = COLOR_BG_RED; }
	}
	else
	{
		// 绿：>=6 墨绿，>=3 绿，其余浅绿
		if (diffPercent <= -6.0) { bgColor = COLOR_BG_DARK_GREEN; }
		else if (diffPercent <= -3.0) { bgColor = COLOR_BG_GREEN; }
		else { bgColor = COLOR_BG_LIGHT_GREEN; }
	}

	return bgColor;
}