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
	if (realtimeData.code == L"sh513060" || realtimeData.code == L"sh520880")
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

CStatusBarPanel::RelatedBarContext CStatusBarPanel::BuildRelatedBarContext(const std::wstring& stockId, int viewMode)
{
	const int GAP = 2;
	RelatedBarContext ctx;
	ctx.primaryCode = stockId;

	// 主股票名称（用于告警消息）
	if (auto mainData = g_data.GetStockData(stockId))
		ctx.primaryName = mainData->info.GetStockListName();

	std::vector<std::wstring> relatedCodes = g_data.GetRelatedStockCodes(stockId);
	ctx.isRelatedMode = !relatedCodes.empty();
	if (relatedCodes.empty())
	{
		relatedCodes = { L"sh000001", L"sz399986", L"rt_hkHSTECH" };
	}
	ctx.relatedCodes = std::move(relatedCodes);
	const int relatedCount = static_cast<int>(ctx.relatedCodes.size());

	bool showAvgDiff = ctx.isRelatedMode && relatedCount >= 1;
	double avgDiffPercent = 0.0;
	double minAvgDiff = 0.0;
	double maxAvgDiff = 0.0;
	if (showAvgDiff)
	{
		auto avgData = g_data.GetAvgDiffData(stockId);
		minAvgDiff = avgData.minVal;
		maxAvgDiff = avgData.maxVal;
		avgDiffPercent = avgData.currentVal;
		if (minAvgDiff == 0.0 && maxAvgDiff == 0.0 && avgDiffPercent == 0.0)
			showAvgDiff = false;
	}
	ctx.showAvgDiff = showAvgDiff;
	ctx.minAvgDiff = minAvgDiff;
	ctx.avgDiffPercent = avgDiffPercent;
	ctx.maxAvgDiff = maxAvgDiff;

	if (showAvgDiff)
	{
		ctx.minAvgValueStr = CCommon::prefixFormat(minAvgDiff);
		ctx.avgValueStr = CCommon::prefixFormat(avgDiffPercent);
		ctx.maxAvgValueStr = CCommon::prefixFormat(maxAvgDiff);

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

	if (ctx.showAvgDiff)
	{
		avgFont.CreateFont(-g_data.RDPI(maxFont), 0, 0, 0, FW_NORMAL, 0, 0, 0,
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
			tmpAvgFont.CreateFont(-g_data.RDPI(maxFont), 0, 0, 0, FW_NORMAL, 0, 0, 0,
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
		std::vector<StockText> stockTexts(relatedCount);
		for (int i = 0; i < relatedCount; i++)
		{
			auto stockData = g_data.GetStockData(ctx.relatedCodes[i]);
			if (stockData && stockData->info.is_ok)
			{
				const auto& info = stockData->info;
				double diffPercent = info.GetChangePercent();
				stockTexts[i].nameStr = info.GetStockListName() + _T(": ");
				stockTexts[i].changeStr = CCommon::prefixFormat(diffPercent);
				stockTexts[i].valid = true;
			}
			else
			{
				stockTexts[i].nameStr = CString(ctx.relatedCodes[i].c_str()) + _T(" --");
				stockTexts[i].valid = false;
			}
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

	/*const int orderBookW = g_data.RDPI(168);
	int arrowZoneW = 0;
	if (ctx.showAvgDiff && !ctx.trendArrowStr.IsEmpty())
		arrowZoneW = GAP + memDC.GetTextExtent(ctx.trendArrowStr).cx;*/
	int availW = w - g_data.RDPI(180);

	const int relatedCount = static_cast<int>(ctx.relatedCodes.size());
	const int COL_GAP = 3;   // 相邻关联股票背景之间的空隙(px)

	// 关联股票背景列：按可用宽度均分铺满整个关联标题栏（右侧不留大片空白），列间固定空 3px
	int bgColWidth = 0;
	if (relatedCount > 0)
	{
		bgColWidth = availW / relatedCount - COL_GAP;
		if (bgColWidth < g_data.RDPI(20))
			bgColWidth = g_data.RDPI(20);
	}

	int upCount = 0, downCount = 0;   // 直接统计本帧绘制的箭头，保证与屏幕上的箭头数一致
	for (int i = 0; i < relatedCount; i++)
	{
		auto stockData = g_data.GetStockData(ctx.relatedCodes[i]);
		int colX = i * (bgColWidth + COL_GAP);
		int textX = colX + GAP;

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

			int textY = topBarY + g_data.RDPI(2);
			CString changeStr = CCommon::prefixFormat(diffPercent);
			int changeW = memDC.GetTextExtent(changeStr).cx;
			int trendW = hasTrend ? (memDC.GetTextExtent(strTrend).cx + GAP) : 0;

			// 背景绘制：固定宽度铺满本列（列间已留 2px 空隙），按当日最低/最高/当前涨跌幅分两段
			// 最低→当前 画红色，当前→最高 画绿色；深浅沿用原有 3/5/10 阈值
			// 不再有"3%以内无背景"的区间：任何涨跌幅都有背景色
			// 数字仍只显示当前涨跌幅，不显示最低/最高
			int bgX = colX;
			int bgW = bgColWidth;

			RelatedDiffRange range = g_data.GetRelatedDiffRange(ctx.relatedCodes[i]);

			// 颜色深浅由当前涨跌幅与当日最低/最高的差值决定：
			// rise = 当前 - 最低（红段），fall = 最高 - 当前（绿段）
			double rise = diffPercent - range.minVal;
			double fall = range.maxVal - diffPercent;
			if (rise < 0.0) rise = 0.0;
			if (fall < 0.0) fall = 0.0;

			// 文字与箭头颜色：取 rise/fall 中较大的差值，<=3% 黑色，>3% 白色
			COLORREF textColor = (max(rise, fall) <= 3.0) ? RGB(0, 0, 0) : RGB(255, 255, 255);

			if (bgW > 0 && range.maxVal > range.minVal)
			{
				// 红色段深浅由 (当前 - 最低) 决定：>=6 紫，>=3 红，>=0 浅红
				COLORREF redColor = (rise >= 6.0) ? COLOR_BG_PURPLE
					: (rise >= 3.0) ? COLOR_BG_RED : COLOR_BG_LIGHT_RED;

				// 绿色段深浅由 (最高 - 当前) 决定：>=6 墨绿，>=3 绿，>=0 浅绿
				COLORREF greenColor = (fall >= 6.0) ? COLOR_BG_DARK_GREEN
					: (fall >= 3.0) ? COLOR_BG_GREEN : COLOR_BG_LIGHT_GREEN;

				// 当前值在 [min, max] 中的位置决定红绿分界
				double ratio = (diffPercent - range.minVal) / (range.maxVal - range.minVal);
				ratio = max(0.0, min(1.0, ratio));
				int redW = static_cast<int>(ratio * bgW);
				int greenW = bgW - redW;

				if (redW > 0)
					memDC.FillSolidRect(bgX, topBarY, redW, singleBarHeight, redColor);
				if (greenW > 0)
					memDC.FillSolidRect(bgX + redW, topBarY, greenW, singleBarHeight, greenColor);
			}
			else if (bgW > 0)
			{
				// 最低 == 最高（或暂无区间数据）：rise>0 用红色，fall>0 用绿色，0 不绘制
				if (rise > 0.0)
				{
					COLORREF redColor = (rise >= 6.0) ? COLOR_BG_PURPLE
						: (rise >= 3.0) ? COLOR_BG_RED : COLOR_BG_LIGHT_RED;
					memDC.FillSolidRect(bgX, topBarY, bgW, singleBarHeight, redColor);
				}
				else if (fall > 0.0)
				{
					COLORREF greenColor = (fall >= 6.0) ? COLOR_BG_DARK_GREEN
						: (fall >= 3.0) ? COLOR_BG_GREEN : COLOR_BG_LIGHT_GREEN;
					memDC.FillSolidRect(bgX, topBarY, bgW, singleBarHeight, greenColor);
				}
			}

			// 上涨箭头放在涨跌幅前面，下跌箭头仍跟在涨跌幅后面
			if (hasTrend && trend.slope > 0)
			{
				memDC.SetTextColor(textColor);
				memDC.TextOut(textX, textY, strTrend);
				memDC.SetTextColor(textColor);
				memDC.TextOut(textX + trendW, textY, changeStr);
			}
			else
			{
				memDC.SetTextColor(textColor);
				memDC.TextOut(textX, textY, changeStr);
				if (hasTrend)
				{
					memDC.SetTextColor(textColor);
					memDC.TextOut(textX + changeW + GAP, textY, strTrend);
				}
			}
		}
		else
		{
			CString nameStr = CString(ctx.relatedCodes[i].c_str()) + _T(" --");
			memDC.SetTextColor(COLOR_GRAY_PURPLE);
			memDC.TextOut(textX, topBarY + g_data.RDPI(2), nameStr);
		}
	}

	// 关联股票整体统计：↑xx yy↓，右对齐到均幅区域左侧（无均幅时贴窗口右侧）
	CString upStr, downStr;
	upStr.Format(_T("%d↑"), upCount);
	downStr.Format(_T("%d↓"), downCount);
	int upW = memDC.GetTextExtent(upStr).cx;
	int downW = memDC.GetTextExtent(downStr).cx;
	int summaryW = upW + GAP + downW;
	int colsEnd = relatedCount * (bgColWidth + COL_GAP);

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
		int sumY = topBarY + g_data.RDPI(2);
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

	double range = ctx.maxAvgDiff - ctx.minAvgDiff;
	int redIdx, greenIdx;
	if (range == 0)
	{
		redIdx = 0;
		greenIdx = 2;
	}
	else
	{
		double posRatio = (ctx.avgDiffPercent - ctx.minAvgDiff) / range;
		posRatio = max(0.0, min(1.0, posRatio));
		redIdx = static_cast<int>(posRatio * 2 + 0.5);
		greenIdx = 2 - redIdx;
		redIdx = max(0, min(2, redIdx));
		greenIdx = max(0, min(2, greenIdx));
	}
	COLORREF redColor = AVG_RED_COLORS[redIdx];
	COLORREF greenColor = AVG_GREEN_COLORS[greenIdx];

	if (ctx.avgDiffPercent <= ctx.minAvgDiff)
	{
		memDC.FillSolidRect(avgAreaX, avgAreaY, avgAreaWidth, avgAreaH, greenColor);
	}
	else if (ctx.avgDiffPercent >= ctx.maxAvgDiff)
	{
		memDC.FillSolidRect(avgAreaX, avgAreaY, avgAreaWidth, avgAreaH, redColor);
	}
	else
	{
		double ratio = (ctx.avgDiffPercent - ctx.minAvgDiff) / range;
		int redWidth = static_cast<int>(ratio * avgAreaWidth);
		redWidth = max(0, min(redWidth, avgAreaWidth));
		int greenWidth = avgAreaWidth - redWidth;

		memDC.FillSolidRect(avgAreaX, avgAreaY, redWidth, avgAreaH, redColor);
		memDC.FillSolidRect(avgAreaX + redWidth, avgAreaY, greenWidth, avgAreaH, greenColor);
	}

	CFont* pPrevFont = memDC.SelectObject(&avgFont);

	int thirdWidth = avgAreaWidth / 3;

	if (!ctx.trendArrowStr.IsEmpty())
	{
		TCHAR firstChar = ctx.trendArrowStr.GetAt(0);
		if (firstChar == _T('↑'))
			memDC.SetTextColor(COLOR_RED_UP);
		else if (firstChar == _T('↓'))
			memDC.SetTextColor(COLOR_GREEN_DOWN);
		else
			memDC.SetTextColor(RGB(0, 0, 0));
		int trendX = avgAreaX - GAP - memDC.GetTextExtent(ctx.trendArrowStr).cx;
		memDC.TextOut(trendX, avgAreaY + g_data.RDPI(2), ctx.trendArrowStr);
	}

	memDC.SetTextColor(RGB(255, 255, 255));
	int minX = avgAreaX + (thirdWidth - memDC.GetTextExtent(ctx.minAvgValueStr).cx) / 2;
	memDC.TextOut(minX, avgAreaY + g_data.RDPI(2), ctx.minAvgValueStr);

	int avgX = avgAreaX + thirdWidth + (thirdWidth - memDC.GetTextExtent(ctx.avgValueStr).cx) / 2;
	memDC.TextOut(avgX, avgAreaY + g_data.RDPI(2), ctx.avgValueStr);

	int maxX = avgAreaX + thirdWidth * 2 + (thirdWidth - memDC.GetTextExtent(ctx.maxAvgValueStr).cx) / 2;
	memDC.TextOut(maxX, avgAreaY + g_data.RDPI(2), ctx.maxAvgValueStr);

	memDC.SelectObject(pPrevFont);
}

void CStatusBarPanel::DrawDefaultModeColumns(CDC& memDC, int w, int topBarY, int singleBarHeight,
	const RelatedBarContext& ctx)
{
	const int GAP = 2;
	std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);

	const int relatedCount = static_cast<int>(ctx.relatedCodes.size());
	const int colWidth = w / max(relatedCount, 1);
	for (int i = 0; i < relatedCount; i++)
	{
		auto stockData = g_data.GetStockData(ctx.relatedCodes[i]);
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

			memDC.SetTextColor(COLOR_BLACK);
			memDC.TextOut(textX, topBarY + g_data.RDPI(2), nameStr);
			textX += memDC.GetTextExtent(nameStr).cx + GAP;

			memDC.SetTextColor(CCommon::GetProfitLossColor(diffPercent));
			memDC.TextOut(textX, topBarY + g_data.RDPI(2), priceStr);
			textX += memDC.GetTextExtent(priceStr).cx + GAP;

			memDC.SetTextColor(CCommon::GetProfitLossColor(diffPercent));
			memDC.TextOut(textX, topBarY + g_data.RDPI(2), changeStr);
		}
		else
		{
			CString nameStr = CString(ctx.relatedCodes[i].c_str());
			memDC.SetTextColor(COLOR_GRAY_PURPLE);
			memDC.TextOut(textX, topBarY + g_data.RDPI(2), nameStr + _T(" --"));
		}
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
	std::vector<std::wstring> codes = g_data.GetRelatedStockCodes(stockId);
	if (codes.empty())
		return;

	RelatedBarContext ctx;
	ctx.primaryCode = stockId;
	if (auto mainData = g_data.GetStockData(stockId))
		ctx.primaryName = mainData->info.GetStockListName();
	ctx.isRelatedMode = true;
	ctx.relatedCodes = std::move(codes);
	CheckRelatedConsensusAlert(ctx);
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
			DrawAvgDiffArea(memDC, w, topBarY, singleBarHeight, ctx, avgFont);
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