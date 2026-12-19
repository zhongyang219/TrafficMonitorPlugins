#include "pch.h"
#include "StatusBarPanel.h"
#include "ChartColors.h"
#include "Common.h"
#include "DataManager.h"
#include <Stock.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <ctime>
#include <limits>

/// 绘制标题栏
/// 标题格式：股票名称:现价 (+涨跌额) 涨跌幅% [MACD信号] [关联指数:现价 涨跌幅%]
/// ETF 附加大盘指数：513060/520880(恒生科技ETF) → HSHCI恒生科技指数
void CStatusBarPanel::DrawMainHeader(CDC& memDC, const STOCK::StockInfo& realtimeData, int windowWidth, int headerHeight,
	int leftStart, int textMaxWidth)
{
	double diff = realtimeData.GetChangeAmount();
	double diffPercent = realtimeData.GetChangePercent();
	COLORREF diffColor = diff >= 0 ? COLOR_RED_UP : COLOR_GREEN_DOWN;

	// 标题格式：(股票代码)股票名称：
	CString prefixTxt;
	prefixTxt.Format(_T("%s:"), realtimeData.displayName.c_str());

	CString currentTxt = realtimeData.IsETF() ?
		CCommon::FormatETFPrice(realtimeData.currentPrice) :
		CCommon::FormatFloat(realtimeData.currentPrice);

	CString diffTxt;
	if (diff >= 0)
		diffTxt.Format(_T(" (+%.3f) +%.2f%% "), diff, diffPercent);
	else
		diffTxt.Format(_T(" (%.3f) %.2f%% "), diff, diffPercent);

	// 关联大盘指数文本（ETF附带对应指数实时行情）
	// 513060 恒生医疗ETF / 520880 恒生科技ETF → rt_hkHSTECH(恒生科技指数)
	CString relatedIndexTxt;
	COLORREF relatedIndexColor = COLOR_GRAY_TEXT;
	if (realtimeData.code == L"sh513060")
	{
		std::wstring idxCode = L"rt_hkHSHCI";
		auto indexData = g_data.GetStockData(idxCode);
		if (indexData && indexData->info.is_ok)
		{
			const auto& idx = indexData->info;
			double idxDiff = idx.GetChangeAmount();
			double idxPct = idx.GetChangePercent();
			COLORREF idxColor = idxDiff >= 0 ? COLOR_RED_UP : COLOR_GREEN_DOWN;
			CString idxPrice = CCommon::FormatFloat(idx.currentPrice);
			CString idxPctTxt = CCommon::prefixFormat(idxPct);
			relatedIndexTxt.Format(_T("    HSHCI:%s %s%%"), idxPrice, idxPctTxt);
			relatedIndexColor = idxColor;
		}
	}
	else if (realtimeData.code == L"sh513770")
	{
		std::wstring idxCode = L"rt_hkHSTECH";
		auto indexData = g_data.GetStockData(idxCode);
		if (indexData && indexData->info.is_ok)
		{
			const auto& idx = indexData->info;
			double idxDiff = idx.GetChangeAmount();
			double idxPct = idx.GetChangePercent();
			COLORREF idxColor = idxDiff >= 0 ? COLOR_RED_UP : COLOR_GREEN_DOWN;
			CString idxPrice = CCommon::FormatFloat(idx.currentPrice);
			CString idxPctTxt = CCommon::prefixFormat(idxPct);
			relatedIndexTxt.Format(_T("    HSTECH:%s %s%%"), idxPrice, idxPctTxt);
			relatedIndexColor = idxColor;
		}
	}

	// 文字可用区域：左侧从按钮区之后开始，右侧留出关闭按钮宽度
	const int rightMargin = g_data.RDPI(24);
	if (textMaxWidth <= 0)
		textMaxWidth = max(0, windowWidth - leftStart - rightMargin);

	// 统一使用 TrueType 字体并缩小 1/15，宽度不足时继续自适应缩小（保证不超过标题栏）
	CSize prefixSize(0, 0), currentSize(0, 0), diffSize(0, 0), macdSize(0, 0), relatedIdxSize(0, 0);
	CFont* pOldFont = nullptr;
	CFont shrinkFont;
	CString sampleText = prefixTxt + currentTxt + diffTxt + relatedIndexTxt;
	if (CreateFittedTitleFont(memDC, sampleText, textMaxWidth, headerHeight, shrinkFont, 8, MAIN_HEADER_FONT_SCALE))
		pOldFont = memDC.SelectObject(&shrinkFont);
	prefixSize = memDC.GetTextExtent(prefixTxt);
	currentSize = memDC.GetTextExtent(currentTxt);
	diffSize = memDC.GetTextExtent(diffTxt);
	//macdSize = memDC.GetTextExtent(macdTxt);
	if (!relatedIndexTxt.IsEmpty())
		relatedIdxSize = memDC.GetTextExtent(relatedIndexTxt);

	// 裁剪到标题可用区域，保证极端情况下文字也不越界
	int textSavedDC = memDC.SaveDC();
	memDC.IntersectClipRect(leftStart, 0, leftStart + textMaxWidth, headerHeight);

	// 标题文字从最左侧（leftStart）开始显示，过长时通过缩小字体容纳
	int startX = leftStart;
	int centerY = headerHeight / 2;

	memDC.SetTextColor(COLOR_GRAY_TEXT);
	memDC.TextOut(startX, centerY - prefixSize.cy / 2, prefixTxt);

	int curX = startX + prefixSize.cx;
	memDC.SetTextColor(diffColor);
	memDC.TextOut(curX, centerY - currentSize.cy / 2, currentTxt);

	curX += currentSize.cx;
	memDC.TextOut(curX, centerY - diffSize.cy / 2, diffTxt);

	// 绘制关联大盘指数
	if (!relatedIndexTxt.IsEmpty())
	{
		curX += diffSize.cx;
		memDC.SetTextColor(relatedIndexColor);
		memDC.TextOut(curX, centerY - relatedIdxSize.cy / 2, relatedIndexTxt);
	}

	// 恢复原字体并结束裁剪，避免缩放字体/裁剪区域泄漏到后续绘制
	if (pOldFont)
		memDC.SelectObject(pOldFont);
	memDC.RestoreDC(textSavedDC);
}

namespace
{
	// 老库（无开盘均幅字段）或异常值兜底：开盘均幅是当日第一个采样值，必然落在当日最低/最高之间
	double ClampOpenAvgDiff(double openAvgDiff, double minAvgDiff, double maxAvgDiff)
	{
		if (maxAvgDiff < minAvgDiff) return minAvgDiff;
		if (openAvgDiff < minAvgDiff) return minAvgDiff;
		if (openAvgDiff > maxAvgDiff) return maxAvgDiff;
		return openAvgDiff;
	}
}

RelatedBarContext CStatusBarPanel::BuildRelatedBarContext(const std::wstring& stockId, int viewMode)
{
	const int GAP = 2;
	RelatedBarContext ctx;
	ctx.primaryCode = stockId;

	// 主股票名称（用于告警消息）
	if (auto mainData = g_data.GetStockData(stockId))
		ctx.primaryName = mainData->info.GetStockListName();

	auto relatedStocks = g_data.GetRelatedStocks(stockId);
	if (!relatedStocks.empty())
	{
		for (auto& stock : relatedStocks)
		{
			ctx.relatedCodes.emplace(stock.code, stock.ratio);
		}
		ctx.isRelatedMode = true;
		ctx.showAvgDiff = true;
		ComputeAvgDiffStats(ctx);

		ctx.minAvgValueStr = CCommon::FormatFloat(ctx.minAvgDiff);
		ctx.avgValueStr = CCommon::FormatFloat(ctx.avgDiffPercent);
		ctx.maxAvgValueStr = CCommon::FormatFloat(ctx.maxAvgDiff);
		ctx.openAvgValueStr = CCommon::FormatFloat(ctx.openAvgDiff);
		RegResult trend = (viewMode < UI_VIEW_MIN5_KLINE)
			? g_data.Get1MinAvgTrend(stockId)
			: g_data.Get5MinAvgTrend(stockId);
		ctx.trendArrowStr = _T("|");
		if (trend.valid)
		{
			if (trend.r2 >= 0.1 || std::abs(trend.slope) >= 0.001)
			{
				int arrowCount = trend.getArrawCount();
				if (trend.slope > 0)
					ctx.trendArrowStr = CString(_T('↑'), arrowCount);
				else
					ctx.trendArrowStr = CString(_T('↓'), arrowCount);
			}
		}
	}

	return ctx;
}

void CStatusBarPanel::ComputeBarFont(CDC& memDC, int w, const RelatedBarContext& ctx,
	CFont& dynFont, CFont& avgFont, CFont*& pOldFont)
{
	const int GAP = 2;
	const int minFont = 8;
	const int maxFont = 14;
	// 均幅区域一行要放下 最低/开盘/当前/最高 四个数字，字号缩到原来的 3/4 才能装下
	const int avgFontSize = maxFont * 3 / 4;

	if (ctx.showAvgDiff)
	{
		avgFont.CreateFont(-g_data.RDPI(avgFontSize), 0, 0, 0, FW_NORMAL, 0, 0, 0,
			DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
			DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, _T("微软雅黑"));
	}

	if (!ctx.isRelatedMode)
	{
		dynFont.CreateFont(-g_data.RDPI(maxFont), 0, 0, 0, FW_NORMAL, 0, 0, 0,
			DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
			DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, _T("微软雅黑"));
		pOldFont = memDC.SelectObject(&dynFont);
	}
	else
	{
		const int orderBookWidthMeasure = g_data.RDPI(168);
		int trendArrowWidth = 0;
		if (ctx.showAvgDiff && !ctx.trendArrowStr.IsEmpty())
		{
			CFont tmpAvgFont;
			tmpAvgFont.CreateFont(-g_data.RDPI(avgFontSize), 0, 0, 0, FW_NORMAL, 0, 0, 0,
				DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
				DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, _T("微软雅黑"));
			CFont* pOldTmpFont = memDC.SelectObject(&tmpAvgFont);
			trendArrowWidth = memDC.GetTextExtent(ctx.trendArrowStr).cx + GAP;
			memDC.SelectObject(pOldTmpFont);
			tmpAvgFont.DeleteObject();
		}
		int availableWidth = w - orderBookWidthMeasure - trendArrowWidth;

		std::lock_guard<std::mutex> lockMeasure(Stock::Instance().m_stockDataMutex);

		const int relatedCount = static_cast<int>(ctx.relatedCodes.size());
		struct StockText { CString nameStr; CString changeStr; bool valid; };
		std::vector<StockText> stockTexts;
		for (auto& relateStock : ctx.relatedCodes)
		{
			StockText text;
			auto stockData = g_data.GetStockData(relateStock.first);
			if (stockData && stockData->info.is_ok)
			{
				const auto& info = stockData->info;
				double diffPercent = info.GetChangePercent();
				text.nameStr = info.GetStockListName() + _T(": ");
				text.changeStr = CCommon::FormatFloat(diffPercent);
				text.valid = true;
			}
			else
			{
				text.nameStr = CString(relateStock.first.c_str()) + _T(" --");
				text.valid = false;
			}
			stockTexts.emplace_back(text);
		}

		int fontSize = maxFont;
		while (fontSize >= minFont)
		{
			CFont tmpFont;
			tmpFont.CreateFont(-g_data.RDPI(fontSize), 0, 0, 0, FW_NORMAL, 0, 0, 0,
				DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
				DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, _T("微软雅黑"));
			CFont* pOldTmp = memDC.SelectObject(&tmpFont);

			int totalWidth = GAP;
			CString trendArrowTxt = _T("↑");
			for (int i = 0; i < relatedCount; i++)
			{
				if (stockTexts[i].valid)
				{
					int nameW = memDC.GetTextExtent(stockTexts[i].nameStr).cx + GAP
						+ memDC.GetTextExtent(trendArrowTxt).cx;
					int changeW = memDC.GetTextExtent(stockTexts[i].changeStr).cx;
					totalWidth += max(nameW, changeW) + GAP;
				}
				else
				{
					totalWidth += memDC.GetTextExtent(stockTexts[i].nameStr).cx + GAP;
				}
			}

			memDC.SelectObject(pOldTmp);
			tmpFont.DeleteObject();

			if (totalWidth <= availableWidth)
				break;

			fontSize--;
		}
		if (fontSize < minFont) fontSize = minFont;

		dynFont.CreateFont(-g_data.RDPI(fontSize), 0, 0, 0, FW_NORMAL, 0, 0, 0,
			DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
			DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, _T("微软雅黑"));
		pOldFont = memDC.SelectObject(&dynFont);
	}
}

void CStatusBarPanel::DrawRelatedModeColumns(CDC& memDC, int w, int topBarY, int singleBarHeight,
	const RelatedBarContext& ctx)
{
	const int GAP = 2;
	std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);

	int availW = w - g_data.RDPI(180);

	const int relatedCount = static_cast<int>(ctx.relatedCodes.size());
	const int COL_GAP = 9;   // 相邻关联股票背景之间的空隙(px)

	// 关联股票背景列：按可用宽度均分铺满整个关联标题栏（右侧不留大片空白），列间固定空 3px
	int bgColWidth = 0;
	if (relatedCount > 0)
	{
		bgColWidth = availW / relatedCount - COL_GAP + 1;
		if (bgColWidth < g_data.RDPI(20))
			bgColWidth = g_data.RDPI(20);
	}

	int upCount = 0, downCount = 0, i = 0;   // 直接统计本帧绘制的箭头，保证与屏幕上的箭头数一致
	for (auto& relateStock : ctx.relatedCodes)
	{
		auto stockData = g_data.GetStockData(relateStock.first);
		int colX = i * (bgColWidth + COL_GAP);
		// K线图形（实体+上下影线）固定占列左侧 9px，文字排在其右侧，避免图形盖住文字
		const int kLineZoneW = max(1, g_data.RDPI(9));
		int textX = colX + kLineZoneW + GAP;

		if (stockData && stockData->info.is_ok)
		{
			const auto& info = stockData->info;
			double diffPercent = info.GetChangePercent();

			auto trend = stockData->CalTimeLineTrend();
			bool hasTrend = trend.valid && trend.slope != 0.0;
			CString strTrend;
			if (hasTrend)
			{
				strTrend = trend.slope > 0 ? _T("↑") : _T("↓");
				if (trend.slope > 0.0) ++upCount;
				else                   ++downCount;
			}

			CString changeStr = CCommon::FormatFloat(diffPercent);
			int changeW = memDC.GetTextExtent(changeStr).cx;
			int trendW = hasTrend ? (memDC.GetTextExtent(strTrend).cx + GAP) : 0;
			int textH = memDC.GetTextExtent(changeStr).cy;

			// 背景绘制：关联栏高度翻倍，以垂直中心为0轴，正涨幅绘制在0轴上方，负涨幅绘制在0轴下方
			// 柱长按 |当前涨跌幅| 相对当日区间最大幅度的比例缩放；深浅仍按差值(3/6)阈值分档
			int bgX = colX;
			int bgW = bgColWidth;
			const int halfH = singleBarHeight / 2;
			const int axisY = topBarY + halfH;   // 0轴

			// 开盘涨跌幅（与当前涨跌幅同口径），开盘价缺失时按 0 处理
			double openPct = info.OpenPriceChange();
			double highPct = info.HighPriceChange();
			double lowPct = info.LowPriceChange();

			// 文字颜色：深浅阈值(3/6)按当前涨跌幅与当日区间的差值分档（红用 当前-最低，绿用 最高-当前），
			// 红/绿由当前涨跌幅正负决定（涨为红、跌为绿），与实体颜色（开收比较）无关
			COLORREF bgColor = GetChangeColor(diffPercent);
			// 实体：与K线一致，从开盘涨跌幅绘制到当前涨跌幅；10% 为满刻度（半高），超出按边界裁剪
			// 实体高度 = 8px 基础高度 + 按 |当前涨跌幅-开盘涨跌幅| 换算的比例高度（如 +0.1% 为 8px + 比例高度）
			constexpr double BAR_FULL_SCALE_PCT = 10.0;
			const int minBodyH = max(1, g_data.RDPI(1));
			const double pxPerPct = static_cast<double>(halfH) / BAR_FULL_SCALE_PCT;
			auto valToY = [&](double v) -> int {
				int y = axisY - static_cast<int>(v * pxPerPct + (v >= 0.0 ? 0.5 : -0.5));
				return max(topBarY, min(topBarY + singleBarHeight, y));
				};

			int curY = valToY(diffPercent);
			int openY = valToY(openPct);
			// 比例高度按开收差值换算，再叠加基础高度
			int rawH = static_cast<int>(std::abs(diffPercent - openPct) * pxPerPct + 0.5);
			int bodyH = minBodyH + rawH;
			if (bodyH > singleBarHeight) bodyH = singleBarHeight;
			// 以开盘/当前值的中点为实体中心，并裁剪在关联栏内
			int centerY = (curY + openY) / 2;
			int bodyTop = max(topBarY, min(topBarY + singleBarHeight - bodyH, centerY - bodyH / 2));
			int bodyBottom = bodyTop + bodyH;

			// 当前涨跌幅固定显示在0轴上方，文字颜色取 3/6 阈值分档色
			int textY = topBarY + (halfH - textH) / 2;
			COLORREF textColor = bgColor;

			// 0轴下方显示 当前涨跌幅与开盘涨跌幅的差值
			CString deltaStr = CCommon::FormatFloat(diffPercent - openPct);
			int deltaH = memDC.GetTextExtent(deltaStr).cy;
			int deltaY = topBarY + halfH + (halfH - deltaH) / 2;

			// 实体只用红绿两种颜色：当前涨跌幅 >= 开盘涨跌幅为红，反之为绿
			COLORREF bodyColor = GetChangeColor(diffPercent - openPct);

			if (bgW > 0)
			{
				// 实体宽度占满左侧 K 线区（8px），贴列左边缘绘制
				const int bodyW = min(bgW, kLineZoneW);
				const int bodyX = bgX;

				// 实体（开盘涨跌幅 → 当前涨跌幅）
				memDC.FillSolidRect(bodyX, bodyTop, bodyW, bodyH, bodyColor);

				// 上下影线（在 K 线区内居中）：上影线 = 当日最高价 → 实体上端（红），下影线 = 实体下端 → 当日最低价（绿）
				// 两端都按数值映射到坐标，影线端点即真实价位，长度不再叠加实体基础高度
				if (highPct > lowPct)
				{
					const int wickW = min(bodyW, max(1, g_data.RDPI(1)));
					const int wickX = bodyX + (bodyW - wickW) / 2;

					const int upY = valToY(highPct);
					if (bodyTop > upY)
						memDC.FillSolidRect(wickX, upY, wickW, bodyTop - upY, bodyColor);

					const int loY = valToY(lowPct);
					if (loY > bodyBottom)
						memDC.FillSolidRect(wickX, bodyBottom, wickW, loY - bodyBottom, bodyColor);
				}
			}

			// 当前涨跌幅（0轴上方，3/6阈值文字色），趋势箭头跟在后面
			memDC.SetTextColor(textColor);
			memDC.TextOut(textX, textY, changeStr);

			// 当前涨跌幅与开盘涨跌幅的差值（0轴下方，红涨绿跌）
			memDC.SetTextColor(bodyColor);
			memDC.TextOut(textX, deltaY, deltaStr);
		}
		else
		{
			CString nameStr = CString(relateStock.first.c_str()) + _T(" --");
			memDC.SetTextColor(COLOR_GRAY_PURPLE);
			int nameTextY = topBarY + (singleBarHeight - memDC.GetTextExtent(nameStr).cy) / 2;
			memDC.TextOut(textX, nameTextY, nameStr);
		}
		i++;
	}

	// 关联股票整体统计：↑xx yy↓，右对齐到均幅区域左侧（无均幅时贴窗口右侧）
	CString upStr, downStr;
	upStr.Format(_T("%d↑"), upCount);
	downStr.Format(_T("%d↓"), downCount);
	int upW = memDC.GetTextExtent(upStr).cx;
	int downW = memDC.GetTextExtent(downStr).cx;
	int summaryW = upW + GAP + downW;
	int colsEnd = relatedCount * (bgColWidth + COL_GAP);

	// 0轴横线：1像素黑色，横穿所有关联股票列
	memDC.FillSolidRect(0, topBarY + singleBarHeight / 2, colsEnd - COL_GAP, 1, RGB(0, 0, 0));

	int summaryRight;
	if (ctx.showAvgDiff)
	{
		int avgAreaX = w - g_data.RDPI(128) - GAP;
		int arrowW = !ctx.trendArrowStr.IsEmpty() ? memDC.GetTextExtent(ctx.trendArrowStr).cx : 0;
		summaryRight = avgAreaX - GAP - arrowW - GAP;
	}
	else
	{
		summaryRight = w - GAP;
	}
	if (summaryRight - colsEnd >= summaryW + GAP)
	{
		int summaryX = summaryRight - summaryW;
		int sumY = topBarY + (singleBarHeight - memDC.GetTextExtent(upStr).cy) / 2;
		memDC.SetTextColor(COLOR_RED_UP);
		memDC.TextOut(summaryX, sumY, upStr);
		memDC.SetTextColor(COLOR_GREEN_DOWN);
		memDC.TextOut(summaryX + upW + GAP, sumY, downStr);
	}
}

void CStatusBarPanel::DrawAvgDiffArea(CDC& memDC, int w, int topBarY, int singleBarHeight,
	const RelatedBarContext& ctx, CFont& avgFont)
{
	const int GAP = 2;
	int avgAreaWidth = g_data.RDPI(128);
	int avgAreaX = w - avgAreaWidth - GAP;
	int avgAreaH = singleBarHeight;
	int avgAreaY = topBarY;

	// 数值 → 横向像素：以区域中心为 0 轴，左右边缘各对应 ±2%，按真实数值定位（超出部分裁剪到边缘）
	const double AVG_DIFF_LIMIT = 2.0;
	auto valToX = [&](double v) -> int {
		double ratio = (v + AVG_DIFF_LIMIT) / (AVG_DIFF_LIMIT * 2.0);
		ratio = max(0.0, min(1.0, ratio));
		return avgAreaX + static_cast<int>(ratio * avgAreaWidth + 0.5);
		};

	const int xMin = valToX(ctx.minAvgDiff);
	const int xMax = valToX(ctx.maxAvgDiff);
	const int xOpen = valToX(ctx.openAvgDiff);
	const int xCur = valToX(ctx.avgDiffPercent);
	const int bodyLeft = min(xOpen, xCur);
	const int bodyRight = max(xOpen, xCur);
	const int midY = avgAreaY + avgAreaH / 2;

	// 实体：开盘时的平均涨跌幅 → 当前平均涨跌幅，红/绿由方向决定；开盘与当前一致时退化为一条竖线
	COLORREF bodyColor = GetChangeColor(ctx.avgDiffPercent - ctx.openAvgDiff);
	if (bodyRight > bodyLeft)
	{
		memDC.FillSolidRect(bodyLeft, avgAreaY, bodyRight - bodyLeft, avgAreaH, bodyColor);
	}
	else
	{
		const int dojiWidth = max(1, g_data.RDPI(2));
		const int dojiX = min(xCur, avgAreaX + avgAreaWidth - dojiWidth);
		memDC.FillSolidRect(dojiX, avgAreaY, dojiWidth, avgAreaH, bodyColor);
	}

	// 影线（1像素水平线）：绿色下影=当日最低均幅→实体左端；红色上影=实体右端→当日最高均幅
	if (bodyLeft > xMin)
		memDC.FillSolidRect(xMin, midY, bodyLeft - xMin, 2, bodyColor);
	if (xMax > bodyRight)
		memDC.FillSolidRect(bodyRight, midY, xMax - bodyRight, 2, bodyColor);

	// 均幅区域黑色边框（1像素，绘制在实体/影线之上）
	CBrush borderBrush(COLOR_BLACK);
	memDC.FrameRect(CRect(avgAreaX, avgAreaY, avgAreaX + avgAreaWidth, avgAreaY + avgAreaH), &borderBrush);

	CFont* pPrevFont = memDC.SelectObject(&avgFont);

	int avgItemWidth = avgAreaWidth / 4;

	// 关联栏高度翻倍后，文字在均幅区域内垂直居中
	int avgTextY = avgAreaY + (avgAreaH - memDC.GetTextExtent(ctx.avgValueStr).cy) / 2;

	if (!ctx.trendArrowStr.IsEmpty())
	{
		TCHAR firstChar = ctx.trendArrowStr.GetAt(0);
		if (firstChar == _T('↑'))
			memDC.SetTextColor(COLOR_RED_UP);
		else if (firstChar == _T('↓'))
			memDC.SetTextColor(COLOR_GREEN_DOWN);
		else
			memDC.SetTextColor(RGB(0, 0, 0));
		CSize trendSize = memDC.GetTextExtent(ctx.trendArrowStr);
		int trendX = avgAreaX - GAP - trendSize.cx;
		memDC.TextOut(trendX, avgAreaY + (avgAreaH - trendSize.cy) / 2, ctx.trendArrowStr);
	}

	// 均幅区域不再是整块红绿底色，数值文字改用黑色保证可读性
	memDC.SetTextColor(ctx.minAvgDiff < 0 ? COLOR_GREEN_DOWN : COLOR_RED_UP);
	int minX = avgAreaX + (avgItemWidth - memDC.GetTextExtent(ctx.minAvgValueStr).cx) / 2;
	memDC.TextOut(minX, avgTextY, ctx.minAvgValueStr);
	if (ctx.avgDiffPercent >= ctx.openAvgDiff)
	{
		memDC.SetTextColor(ctx.openAvgDiff < 0 ? COLOR_GREEN_DOWN : COLOR_RED_UP);
		int openX = avgAreaX + avgItemWidth + (avgItemWidth - memDC.GetTextExtent(ctx.openAvgValueStr).cx) / 2;
		memDC.TextOut(openX, avgTextY, ctx.openAvgValueStr);

		memDC.SetTextColor(ctx.avgDiffPercent < 0 ? COLOR_GREEN_DOWN : COLOR_RED_UP);
		int avgX = avgAreaX + avgItemWidth * 2 + (avgItemWidth - memDC.GetTextExtent(ctx.avgValueStr).cx) / 2;
		memDC.TextOut(avgX, avgTextY, ctx.avgValueStr);
	}
	else
	{
		memDC.SetTextColor(ctx.avgDiffPercent < 0 ? COLOR_GREEN_DOWN : COLOR_RED_UP);
		int avgX = avgAreaX + avgItemWidth + (avgItemWidth - memDC.GetTextExtent(ctx.avgValueStr).cx) / 2;
		memDC.TextOut(avgX, avgTextY, ctx.avgValueStr);

		memDC.SetTextColor(ctx.openAvgDiff < 0 ? COLOR_GREEN_DOWN : COLOR_RED_UP);
		int openX = avgAreaX + avgItemWidth * 2 + (avgItemWidth - memDC.GetTextExtent(ctx.openAvgValueStr).cx) / 2;
		memDC.TextOut(openX, avgTextY, ctx.openAvgValueStr);
	}

	memDC.SetTextColor(ctx.maxAvgDiff < 0 ? COLOR_GREEN_DOWN : COLOR_RED_UP);
	int maxX = avgAreaX + avgItemWidth * 3 + (avgItemWidth - memDC.GetTextExtent(ctx.maxAvgValueStr).cx) / 2;
	memDC.TextOut(maxX, avgTextY, ctx.maxAvgValueStr);

	memDC.SelectObject(pPrevFont);
}

void CStatusBarPanel::DrawDefaultModeColumns(CDC& memDC, int w, int topBarY, int singleBarHeight,
	const RelatedBarContext& ctx)
{
	const int GAP = 2;
	std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);

	const int relatedCount = static_cast<int>(ctx.relatedCodes.size());
	const int colWidth = w / max(relatedCount, 1);
	int i = 0;
	for (auto& relateStock : ctx.relatedCodes)
	{
		auto stockData = g_data.GetStockData(relateStock.first);
		int colX = i * colWidth;
		int textX = colX + GAP;

		if (stockData && stockData->info.is_ok)
		{
			const auto& info = stockData->info;
			double diffPercent = info.GetPriceChange();

			CString nameStr = info.GetStockListName();
			CString priceStr;
			priceStr.Format(_T("%.2f"), info.currentPrice);
			CString changeStr = CCommon::prefixFormat(diffPercent, _T("%"));
			// 关联栏高度翻倍后，文字在行内垂直居中
			int textY = topBarY + (singleBarHeight - memDC.GetTextExtent(changeStr).cy) / 2;

			memDC.SetTextColor(COLOR_BLACK);
			memDC.TextOut(textX, textY, nameStr);
			textX += memDC.GetTextExtent(nameStr).cx + GAP;

			memDC.SetTextColor(CCommon::GetProfitLossColor(diffPercent));
			memDC.TextOut(textX, textY, priceStr);
			textX += memDC.GetTextExtent(priceStr).cx + GAP;

			memDC.SetTextColor(CCommon::GetProfitLossColor(diffPercent));
			memDC.TextOut(textX, textY, changeStr);
		}
		else
		{
			CString nameStr = CString(relateStock.first.c_str());
			memDC.SetTextColor(COLOR_GRAY_PURPLE);
			int textY = topBarY + (singleBarHeight - memDC.GetTextExtent(nameStr).cy) / 2;
			memDC.TextOut(textX, textY, nameStr + _T(" --"));
		}
		i++;
	}
}

// ---- 关联股票方向一致性告警（双轨）----
namespace
{
	// 防抖状态（两轨各自独立）
	time_t g_lastConsensusAlertTime = 0;   // 常规轨
	time_t g_lastFastAlertTime = 0;        // 急涨轨
	// 常规轨连续性：主股票代码 -> {当前方向, 连续同向次数}
	std::map<std::wstring, std::pair<int, int>> g_consensusStreak;

	constexpr int CONSENSUS_COOLDOWN_SECONDS = 30;   // 常规轨冷却
	constexpr int FAST_COOLDOWN_SECONDS = 60;        // 急涨轨冷却
	constexpr int CONSENSUS_STREAK_REQUIRED = 3;     // 连续3次检查（约15秒）同向才告警，抑制12秒窗口抖动
	constexpr double CONSENSUS_THRESHOLD = 0.6;      // 常规轨：60% 同向
	constexpr double FAST_THRESHOLD = 0.8;           // 急涨轨：80% 同向急动
}

void CStatusBarPanel::CheckRelatedConsensusAlert(const RelatedBarContext& ctx)
{
	if (!ctx.isRelatedMode)
		return;

	// 与状态栏末尾统计共用同一份快照缓存（每个行情 tick 在 UpdateRelatedStocksAvgDiff 中刷新），
	// 保证弹窗与状态栏显示的是同一次统计结果。
	RelatedConsensusSnapshot snap = g_data.GetRelatedConsensusSnapshot(ctx.primaryCode);
	const int totalCount = snap.totalCount;
	if (totalCount < 3)
		return;

	// 主标识：优先用股票代码；有名称就名称+代码
	CString primaryLabel;
	if (!ctx.primaryName.IsEmpty())
		primaryLabel.Format(_T("%s (%ls)"), ctx.primaryName, ctx.primaryCode.c_str());
	else
		primaryLabel = ctx.primaryCode.c_str();

	time_t now = time(nullptr);

	// ---- 快轨：12 秒内 >=80% 股票单向急动，立即告警 ----
	int fastDirection = 0;
	int fastCount = 0;
	if (snap.fastUpCount >= totalCount * FAST_THRESHOLD)
	{
		fastDirection = 1;
		fastCount = snap.fastUpCount;
	}
	else if (snap.fastDownCount >= totalCount * FAST_THRESHOLD)
	{
		fastDirection = -1;
		fastCount = snap.fastDownCount;
	}

	if (fastDirection != 0 && (now - g_lastFastAlertTime) >= FAST_COOLDOWN_SECONDS)
	{
		CString fastMsg;
		fastMsg.Format(
			_T("【%s %s】\r\n%d/%d 关联股票12秒内%s"),
			primaryLabel, fastDirection > 0 ? _T("急涨") : _T("急跌"),
			fastCount, totalCount,
			fastDirection > 0 ? _T("急涨") : _T("急跌"));
		Stock::Instance().ShowNotifyMessage(fastMsg);
		g_lastFastAlertTime = now;
		return;   // 急涨已提示，本轮不再弹常规轨
	}

	// ---- 常规轨：12 秒方向（与状态栏箭头同口径）>=60% 同向，且连续 3 次检查保持同向 ----
	int direction = 0;
	int dominantCount = 0;
	if (snap.upCount >= totalCount * CONSENSUS_THRESHOLD)
	{
		direction = 1;
		dominantCount = snap.upCount;
	}
	else if (snap.downCount >= totalCount * CONSENSUS_THRESHOLD)
	{
		direction = -1;
		dominantCount = snap.downCount;
	}

	// 连续性计数：方向消失立即清零，避免噪声累积出"假持续"
	auto& streak = g_consensusStreak[ctx.primaryCode];
	if (direction == 0)
	{
		streak = { 0, 0 };
		return;
	}
	if (streak.first != direction)
		streak = { direction, 1 };
	else
		++streak.second;

	if (streak.second < CONSENSUS_STREAK_REQUIRED)
		return;

	if ((now - g_lastConsensusAlertTime) < CONSENSUS_COOLDOWN_SECONDS)
		return;

	CString directionLabel = (direction > 0) ? _T("上涨") : _T("下跌");
	CString alert_msg;
	alert_msg.Format(
		_T("【%s %s】\r\n%d/%d 关联股票持续%s"),
		primaryLabel, directionLabel, dominantCount, totalCount, directionLabel);
	Stock::Instance().ShowNotifyMessage(alert_msg);
	g_lastConsensusAlertTime = now;
}

void CStatusBarPanel::CheckRelatedConsensusAlertForStock(const std::wstring& stockId)
{
	auto codes = g_data.GetRelatedStocks(stockId);
	if (codes.empty())
		return;

	RelatedBarContext ctx;
	ctx.primaryCode = stockId;
	if (auto mainData = g_data.GetStockData(stockId))
		ctx.primaryName = mainData->info.GetStockListName();
	ctx.isRelatedMode = true;
	for (auto& item : codes)
	{
		ctx.relatedCodes.emplace(item.code, item.ratio);
	}
	CheckRelatedConsensusAlert(ctx);
}

void CStatusBarPanel::ComputeAvgDiffStats(RelatedBarContext& ctx)
{
	// 遍历所有配置了关联股票的股票，计算并更新均幅统计
	for (const auto& relateStock : ctx.relatedCodes)
	{
		auto stockData = g_data.GetStockData(relateStock.first);
		double curPct = stockData->info.CurrentPriceChange();
		ctx.avgDiffPercent += curPct * relateStock.second;
		double openPct = stockData->info.OpenPriceChange();
		ctx.openAvgDiff += openPct * relateStock.second;
		double lowPct = stockData->info.LowPriceChange();
		ctx.minAvgDiff += lowPct * relateStock.second;
		double highPct = stockData->info.HighPriceChange();
		ctx.maxAvgDiff += highPct * relateStock.second;
	}
}

void CStatusBarPanel::DrawRelatedStatusBar(CDC& memDC, int w, int topBarY, int singleBarHeight,
	const std::wstring& stockId, int viewMode)
{
	auto ctx = BuildRelatedBarContext(stockId, viewMode);

	CFont dynFont, avgFont;
	CFont* pOldFont = nullptr;
	ComputeBarFont(memDC, w, ctx, dynFont, avgFont, pOldFont);

	if (ctx.isRelatedMode)
	{
		DrawRelatedModeColumns(memDC, w, topBarY, singleBarHeight, ctx);
		if (ctx.showAvgDiff)
			DrawAvgDiffArea(memDC, w, topBarY, singleBarHeight / 2, ctx, avgFont);   // 均幅区域维持原来单行高度
	}
	else
	{
		DrawDefaultModeColumns(memDC, w, topBarY, singleBarHeight, ctx);
	}

	if (pOldFont != nullptr)
	{
		memDC.SelectObject(pOldFont);
		dynFont.DeleteObject();
	}
}

void CStatusBarPanel::DrawSystemStatusBar(CDC& memDC, int w, int bottomBarY, int singleBarHeight)
{
	const int GAP = 2;

	std::vector<std::wstring> statusBarCodes = g_data.GetStatusBarStockCodes();
	if (statusBarCodes.empty())
	{
		// 没有配置时使用默认指数：上证指数、中证银行、恒生科技
		statusBarCodes = { L"sh000001", L"sz399986", L"rt_hkHSTECH" };
	}
	const int sbCount = static_cast<int>(statusBarCodes.size());
	// 下行状态栏使用等分列宽布局
	const int colWidth = w / max(sbCount, 1);

	std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
	for (int i = 0; i < sbCount; i++)
	{
		auto stockData = g_data.GetStockData(statusBarCodes[i]);
		int colX = i * colWidth;
		int textX = colX + GAP;

		if (stockData && stockData->info.is_ok)
		{
			const auto& info = stockData->info;
			double diffPercent = info.GetPriceChange();
			CString nameStr = info.GetStockShortName();
			CString priceStr = info.GetPriceStr();
			CString changeStr = CCommon::prefixFormat(diffPercent, _T("%"));

			memDC.SetTextColor(COLOR_BLACK);
			memDC.TextOut(textX, bottomBarY + g_data.RDPI(2), nameStr);
			textX += memDC.GetTextExtent(nameStr).cx + GAP;

			memDC.SetTextColor(CCommon::GetProfitLossColor(diffPercent));
			memDC.TextOut(textX, bottomBarY + g_data.RDPI(2), priceStr);
			textX += memDC.GetTextExtent(priceStr).cx + GAP;

			memDC.SetTextColor(CCommon::GetProfitLossColor(diffPercent));
			memDC.TextOut(textX, bottomBarY + g_data.RDPI(2), changeStr);
		}
		else
		{
			CString nameStr = CString(statusBarCodes[i].c_str());
			memDC.SetTextColor(COLOR_GRAY_PURPLE);
			memDC.TextOut(textX, bottomBarY + g_data.RDPI(2), nameStr + _T(" --"));
		}
	}
}