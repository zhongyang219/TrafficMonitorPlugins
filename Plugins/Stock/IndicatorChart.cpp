#include "pch.h"
#include "IndicatorChart.h"
#include "TimelineChart.h"
#include "ChartColors.h"
#include "Common.h"
#include "DataManager.h"
#include "TechnicalIndicatorModel.h"
#include <algorithm>
#include <functional>

// ========== 隔天交替上色公共逻辑（时间标签+各区域竖向虚线共用） ==========

// DayColorCtx 定义在 IndicatorChart.h

// 由可视区间首点日期起统计交易日序号（不依赖日历天数，假期/长周末不破坏交替）
DayColorCtx CalcDayColorCtx(const std::vector<STOCK::TimelinePoint>& timelinePoint)
{
	DayColorCtx ctx;
	int n = static_cast<int>(timelinePoint.size());
	if (n == 0)
		return ctx;
	if (timelinePoint[0].fullTime.length() >= 11 && timelinePoint[0].fullTime[10] == ' ')
		ctx.klineMode = true;
	if (!ctx.klineMode)
		return ctx;

	ctx.dayIdx.assign(n, 0);
	std::string curDay = timelinePoint[0].fullTime.substr(0, 10);
	int runNo = 0;
	for (int i = 1; i < n; i++)
	{
		if (timelinePoint[i].fullTime.length() < 10)
			continue;
		std::string d = timelinePoint[i].fullTime.substr(0, 10);
		if (d != curDay)
		{
			curDay = d;
			runNo++;
		}
		ctx.dayIdx[i] = runNo;
	}
	// 最新交易日序号=runNo；要求它与相邻前一个交易日异色，即奇偶自然成立；
	// 再把"最新那天不标色"翻转一次
	bool lastIsOdd = (runNo % 2 != 0);
	ctx.flipColor = lastIsOdd;   // dayIdx与runNo同奇偶的颜色 == 标色，取反保证最新日为灰
	return ctx;
}

// 第idx个点所属交易日序号是否标色（首个交易日=基准0）
bool IsBlueDayAt(const std::vector<STOCK::TimelinePoint>& timelinePoint, int idx, const DayColorCtx& ctx)
{
	if (!ctx.klineMode || idx < 0 || idx >= static_cast<int>(ctx.dayIdx.size()))
		return false;
	// 可视区间首日为灰（序号0），其后每个真实交易日交替标色；
	// flip保证最新交易日不标色
	bool isOdd = (ctx.dayIdx[idx] % 2 != 0);
	return ctx.flipColor ? !isOdd : isOdd;
}

// ========== 竖向虚线公共绘制（各图表区域共用） ==========

void DrawDayColoredVLines(CDC& memDC, const std::vector<STOCK::TimelinePoint>& timelinePoint,
	int chartWidth, int xAxisPoints, int top, int height, CPen& grayPen)
{
	const int totalPts = static_cast<int>(timelinePoint.size());
	if (totalPts <= 0 || height <= 0)
		return;

	const int numVLines = 6;
	const int slots = (xAxisPoints > 0) ? xAxisPoints : totalPts;
	for (int i = 0; i <= numVLines; i++)
	{
		int idx = totalPts * i / numVLines;
		if (idx >= totalPts) idx = totalPts - 1;
		// 对齐柱中心：槽宽 = chartWidth/slots，中心 = (idx+0.5)*槽宽
		// 历史K线不再使用突出的黑色竖线，统一使用调用方的灰色网格笔
		int xPos = static_cast<int>(chartWidth / static_cast<float>(slots) * (static_cast<float>(idx) + 0.5f));
		if (xPos < 0) xPos = 0;
		memDC.SelectObject(&grayPen);
		memDC.MoveTo(xPos, top);
		memDC.LineTo(xPos, top + height);
	}
	// 还原为调用方画笔
	memDC.SelectObject(&grayPen);
}

// ========== 通用绘图小工具（本文件内各指标区域共用） ==========

namespace
{
	// 指标值 → Y坐标（KDJ/WR/RSI等振荡指标共用）
	using ValueToYFn = std::function<int(double)>;

	// 振荡指标第i个可视槽位的中心X（曲线与金叉死叉圆点对齐）
	int OscSlotCenterX(int x, int width, int xSlots, int i)
	{
		const float slot = width / static_cast<float>(xSlots);
		return x + static_cast<int>(slot * i) + static_cast<int>(slot / 2);
	}

	// 绘制量程参考线（KDJ的0/100边界与20/50/80参考线、WR/RSI参考线共用）
	// lo/hi：只画落在量程内的参考线（J线叠加需要，其余默认全画）
	void DrawRefLines(CDC& memDC, int x, int width, const double* values, int count,
		const ValueToYFn& valueToY, int penStyle, COLORREF color,
		double lo = -1e308, double hi = 1e308)
	{
		CPen pen(penStyle, 1, color);
		CPen* pOldPen = memDC.SelectObject(&pen);
		for (int i = 0; i < count; i++)
		{
			if (values[i] < lo || values[i] > hi)
				continue;
			int gy = valueToY(values[i]);
			memDC.MoveTo(x, gy);
			memDC.LineTo(x + width, gy);
		}
		memDC.SelectObject(pOldPen);
	}

	// 绘制一条振荡指标折线：无效点断笔（下个有效点重新MoveTo）
	// getter: 数据点 → 取哪条曲线（K/D/J、WR1/WR2、RSI1/RSI2）
	template <typename DataT, typename GetterT>
	void DrawOscillatorSeries(CDC& memDC, int x, int width, int xSlots, int totalPts,
		int startIndex, const std::vector<DataT>& data, GetterT getter,
		const ValueToYFn& valueToY, COLORREF color)
	{
		CPen pen(PS_SOLID, 1, color);
		CPen* pOldPen = memDC.SelectObject(&pen);
		bool first = true;
		for (int i = 0; i < totalPts && (startIndex + i) < static_cast<int>(data.size()); i++)
		{
			int idx = startIndex + i;
			if (!data[idx].valid)
				continue;
			int pointX = OscSlotCenterX(x, width, xSlots, i);
			int pointY = valueToY(getter(data[idx]));
			if (first) { memDC.MoveTo(pointX, pointY); first = false; }
			else memDC.LineTo(pointX, pointY);
		}
		memDC.SelectObject(pOldPen);
	}

	// 金叉死叉标记几何：圆点位置 + 箭头画法
	// MACD的箭头贴0轴上/下边缘、KDJ的箭头贴圆点边缘，故箭头画法由调用方注入
	struct CrossMarkGeom
	{
		std::function<int(int)> markX;                                   // 可视索引 → 圆点X
		std::function<int(int)> markY;                                   // 可视索引 → 圆点Y
		std::function<void(int, int, int, bool)> drawArrow;              // (可视索引, markX, markY, 金叉?)
		bool showArrows{ true };                                         // 是否绘制方向箭头
		bool arrowOnlyLast{ false };                                     // 只在可视区间最近的一个金叉/死叉处画箭头（MACD图）
	};

	// 金叉死叉标记：方向反转时画箭头，同方向重复只画圆点（MACD/KDJ共用）
	// 圆点大小与颜色、"重复信号是否画箭头"的规则在两处完全一致，故整体下沉
	// 金叉实心圆点；死叉在 MACD 图中为空心圆点（hollowDeathDot），KDJ 保持实心
	void DrawCrossSignalMarks(CDC& memDC,
		const std::vector<CStockIndicator::MACDCrossSignal>& crossSignals,
		int startIndex, int totalPts, const CrossMarkGeom& geom)
	{
		const int dotRadius = g_data.RDPI(3);
		const int smallDotRadius = g_data.RDPI(2);
		int oldBkMode = memDC.SetBkMode(TRANSPARENT);
		int lastDrawnDir = 0; // 0=无, 1=金叉, -1=死叉

		// arrowOnlyLast 模式下先定位可视区间内最后一个有效信号（仅用于决定箭头位置）
		int lastSignalI = -1;
		if (geom.arrowOnlyLast)
		{
			for (int i = totalPts - 1; i >= 0; --i)
			{
				int idx = startIndex + i;
				if (idx < static_cast<int>(crossSignals.size())
					&& crossSignals[idx] != CStockIndicator::MACDCrossSignal::None)
				{
					lastSignalI = i;
					break;
				}
			}
		}

		for (int i = 0; i < totalPts && (startIndex + i) < static_cast<int>(crossSignals.size()); i++)
		{
			int idx = startIndex + i;
			if (crossSignals[idx] == CStockIndicator::MACDCrossSignal::None)
				continue;

			int markX = geom.markX(i);
			int markY = geom.markY(i);

			bool isGolden = (crossSignals[idx] == CStockIndicator::MACDCrossSignal::GoldenCross
				|| crossSignals[idx] == CStockIndicator::MACDCrossSignal::RepeatedGoldenCross);
			bool isRepeated = (crossSignals[idx] == CStockIndicator::MACDCrossSignal::RepeatedGoldenCross
				|| crossSignals[idx] == CStockIndicator::MACDCrossSignal::RepeatedDeathCross);
			int curDir = isGolden ? 1 : -1;

			// 箭头：普通模式方向反转时绘制；arrowOnlyLast 模式只在最近一个信号处绘制
			bool drawArrow = geom.showArrows && (geom.arrowOnlyLast
				? (i == lastSignalI)
				: (!isRepeated || (curDir != lastDrawnDir)));
			if (drawArrow && geom.drawArrow)
			{
				geom.drawArrow(i, markX, markY, isGolden);
				lastDrawnDir = curDir;
			}

			// 绘制圆点：金叉实心，死叉在MACD图中空心
			int r = (isRepeated && !drawArrow) ? smallDotRadius : dotRadius;
			COLORREF dotColor = isGolden ? COLOR_RED_UP : COLOR_GREEN_DOWN;
			CBrush dotBrush(dotColor);
			CPen dotPen(PS_SOLID, 1, dotColor);
			CPen* pOldDotPen = memDC.SelectObject(&dotPen);
			CBrush* pOldBrush = memDC.SelectObject(&dotBrush);
			memDC.Ellipse(markX - r, markY - r, markX + r, markY + r);

			memDC.SelectObject(pOldBrush);
			memDC.SelectObject(pOldDotPen);
		}
		memDC.SetBkMode(oldBkMode);
	}

	// 趋势箭头回看根数：1分钟6根，5分钟8根，30分钟和日K10根
	int GetTrendLookback(UIViewMode viewMode)
	{
		if (viewMode == UI_VIEW_MIN5_KLINE)
			return 8;
		if (viewMode == UI_VIEW_TIMELINE)
			return 6;
		return 10;
	}

	// 趋势计算的结束索引：悬停位置优先（越界钳到末尾），否则最后一个有效点
	int ResolveTrendEndIdx(const CString& titleTip, int hoveredBarIndex, int startIndex,
		int dataCount, const std::function<bool(int)>& isValid)
	{
		if (!titleTip.IsEmpty() && hoveredBarIndex >= 0)
		{
			int endIdx = startIndex + hoveredBarIndex;
			if (endIdx >= dataCount)
				endIdx = dataCount - 1;
			return endIdx;
		}
		for (int i = dataCount - 1; i >= 0; i--)
		{
			if (isValid(i))
				return i;
		}
		return -1;
	}

	// 绘制趋势箭头（↑/↓按斜率方向，个数由调用方按阈值算出）
	void DrawTrendArrows(CDC& memDC, int xPos, int centerY, bool isUp, int arrowCount, COLORREF color)
	{
		if (arrowCount <= 0)
			return;
		CString arrows;
		for (int a = 0; a < arrowCount; a++)
			arrows += isUp ? _T("↑") : _T("↓");
		memDC.SetTextColor(color);
		CSize arrowSize = memDC.GetTextExtent(arrows);
		memDC.TextOut(xPos, centerY - arrowSize.cy / 2, arrows);
	}

	// 解析悬停tip "DIF:xxx DEA:xxx" → (dif, dea)；解析失败返回false
	bool ParseMacdTip(const CString& tip, double& difVal, double& deaVal)
	{
		int difPos = tip.Find(_T("DIF:"));
		int deaPos = tip.Find(_T("DEA:"));
		if (difPos < 0 || deaPos < 0)
			return false;
		CString difStr = tip.Mid(difPos + 4, deaPos - difPos - 4);
		difStr.TrimRight();
		CString deaStr = tip.Mid(deaPos + 4);
		deaStr.TrimRight();
		difVal = _ttof(difStr);
		deaVal = _ttof(deaStr);
		return true;
	}

	// 解析悬停tip "K:xx.x D:xx.x J:xx.x" → (k, d, j)；解析失败返回false
	bool ParseKDJTip(const CString& tip, double& kVal, double& dVal, double& jVal)
	{
		int kPos = tip.Find(_T("K:"));
		int dPos = tip.Find(_T("D:"));
		int jPos = tip.Find(_T("J:"));
		if (kPos < 0 || dPos < 0 || jPos < 0)
			return false;
		CString kStr = tip.Mid(kPos + 2, dPos - kPos - 2); kStr.TrimRight();
		CString dStr = tip.Mid(dPos + 2, jPos - dPos - 2); dStr.TrimRight();
		CString jStr = tip.Mid(jPos + 2); jStr.TrimRight();
		kVal = _ttof(kStr);
		dVal = _ttof(dStr);
		jVal = _ttof(jStr);
		return true;
	}
}

// ========== DrawMACDChart（分时数据版本） ==========

namespace
{
	using MACDData = CIndicatorChart::MACDData;
	using MACDCrossSignal = CIndicatorChart::MACDCrossSignal;

	// MACD绘图几何：双轴缩放 + 槽位尺寸（背景/柱/线/标记共用，算一次到处传）
	struct MacdGeom
	{
		float unitY{ 0 };      // DIF/DEA 像素/值（共用轴）
		float barUnitY{ 0 };   // MACD柱 像素/值（独立轴）
		int zeroY{ 0 };        // 0轴Y坐标
		int xSlots{ 0 };       // X轴槽位数
		int halfSlot{ 0 };     // 槽位半宽
		int barWidth{ 0 };     // 柱宽
	};

	// DIF/DEA折线采样点（双线绘制与极值标记共用）
	struct MacdPoint { int x; int yDif; int yDea; double dif; double dea; };

	// 第i个可视槽位的中心X（柱/线/交叉标记/竖线共用同一套对齐规则）
	int SlotCenterX(const MacdGeom& geom, int x, int width, int i)
	{
		return x + static_cast<int>(width / static_cast<float>(geom.xSlots) * i) + geom.halfSlot;
	}

	// ===== Y轴自适应缩放（仅在绘图层做，指标数据保持原值不动）=====
	// 双轴方案：DIF/DEA 共用一套Y轴，MACD柱单独一套独立Y轴。
	// 柱值(DIF-DEA的2倍差)通常远小于DIF/DEA本身，共用一套轴时柱子会被压扁；
	// 柱单独按自己可视区间的极值缩放后可以撑满子图（行情软件通用做法）
	MacdGeom CalcMacdGeom(const std::vector<MACDData>& macdData, int totalPts, int startIndex,
		int x, int y, int width, int height, int xAxisPoints)
	{
		double lineMaxAbs = 0;   // DIF/DEA 共用轴半径
		double barMaxAbs = 0;    // MACD柱独立轴半径
		for (int i = 0; i < totalPts && (startIndex + i) < static_cast<int>(macdData.size()); i++)
		{
			int idx = startIndex + i;
			if (macdData[idx].valid)
			{
				lineMaxAbs = (std::max)(lineMaxAbs, std::abs(macdData[idx].dif));
				lineMaxAbs = (std::max)(lineMaxAbs, std::abs(macdData[idx].dea));
				barMaxAbs = (std::max)(barMaxAbs, std::abs(macdData[idx].bar));
			}
		}
		// 10%边距，避免极值线贴图表边框
		lineMaxAbs *= 1.1;
		barMaxAbs *= 1.1;

		MacdGeom geom;
		geom.zeroY = y + height / 2;
		// 自适应Y轴：单位 = 可用半高 / 可视区间最大绝对值（不再固定量程）
		// 极值为0时（区间内全为0）回退固定量程1，避免除0
		geom.unitY = (height / 2.0f - g_data.RDPI(2)) / static_cast<float>(lineMaxAbs > 0 ? lineMaxAbs : 1.0);
		geom.barUnitY = (height / 2.0f - g_data.RDPI(2)) / static_cast<float>(barMaxAbs > 0 ? barMaxAbs : 1.0);
		geom.xSlots = (xAxisPoints > 0) ? xAxisPoints : totalPts;
		int slotWidth = geom.xSlots > 0 ? width / geom.xSlots : 1;
		// MACD柱宽在所有界面统一固定为2像素
		geom.barWidth = 2;
		geom.halfSlot = slotWidth / 2;
		return geom;
	}

	// ===== DIF上行区间浅红背景（读模型缓存区间序列，渲染层不做计算）=====
	// MVC：区间提取在 TechnicalIndicatorModel::UpdateAll 完成并缓存，
	// 此处只把索引对换算成x坐标绘制背景（先画背景，柱/线后画不被覆盖）
	// 背景只画快线所在一侧的一半：DIF在0轴上方只画零轴以上半段，
	// DIF在0轴下方只画零轴以下半段，随DIF水上/水下分段切换
	void DrawMacdDIFUpBackground(CDC& memDC, const std::vector<MACDData>& macdData,
		const TimelineDrawContext* modelData, const MacdGeom& geom,
		int x, int y, int width, int height, int startIndex, int totalPts)
	{
		static const std::vector<std::pair<int, int>> emptyIntervals;
		const auto& upIntervals = (modelData && modelData->indicatorModel)
			? modelData->indicatorModel->GetDIFUpIntervals() : emptyIntervals;
		if (upIntervals.empty())
			return;

		CBrush bgBrush(COLOR_LIGHT_RED_BG);
		const int zeroY = geom.zeroY;
		const int halfSlot = geom.halfSlot;
		const float pxPerSlot = width / static_cast<float>(geom.xSlots);
		for (const auto& range : upIntervals)
		{
			// 全局索引 → 可视槽位索引；区间与可视窗口的交集部分绘制
			int from = max(range.first - startIndex, 0);
			int to = min(range.second - startIndex, totalPts - 1);
			if (from > to)
				continue;
			int left = max(x + static_cast<int>(pxPerSlot * from) - halfSlot / 2, x);
			int right = min(x + static_cast<int>(pxPerSlot * (to + 1)) + halfSlot / 2, x + width);
			if (right <= left)
				continue;
			// 按槽位遍历可视交集，DIF同在水上/水下的连续槽位合并成一块矩形：
			// 水上→上半区 [y, zeroY]；水下→下半区 [zeroY, y+height]
			int segStart = from;
			bool segAboveZero = (startIndex + from < static_cast<int>(macdData.size())
				&& macdData[startIndex + from].valid && macdData[startIndex + from].dif >= 0);
			for (int i = from + 1; i <= to + 1; ++i)
			{
				bool aboveZero = (i <= to && startIndex + i < static_cast<int>(macdData.size())
					&& macdData[startIndex + i].valid && macdData[startIndex + i].dif >= 0);
				// 槽位终点(i==to+1)或状态切换时flush当前段
				if (i > to || aboveZero != segAboveZero)
				{
					int segLeft = (segStart == from) ? left
						: max(x + static_cast<int>(pxPerSlot * segStart) - halfSlot / 2, x);
					int segRight = (i == to + 1) ? right
						: min(x + static_cast<int>(pxPerSlot * i) + halfSlot / 2, x + width);
					if (segRight > segLeft)
					{
						if (segAboveZero)
							memDC.FillRect(CRect(segLeft, y, segRight, zeroY), &bgBrush);
						else
							memDC.FillRect(CRect(segLeft, zeroY, segRight, y + height), &bgBrush);
					}
					segStart = i;
					if (i <= to) segAboveZero = aboveZero;
				}
			}
		}
	}

	// 绘制 MACD 柱状图（独立Y轴缩放）
	// 颜色按趋势逐根判定（与上一根有效柱比较）：
	// 水上：柱体变长（上升）深红，柱体缩短（回落）浅红；
	// 水下：柱体继续变长（下行）深绿，柱体缩短（回升）浅绿。
	// 支持段内二次上升/下降（未回到0轴即再次转向时按局部趋势换色）
	void DrawMacdBars(CDC& memDC, const std::vector<MACDData>& macdData, const MacdGeom& geom,
		int x, int y, int width, int height, int startIndex, int totalPts)
	{
		const int dataSize = static_cast<int>(macdData.size());
		double prevBar = 0.0;   // 首柱以0轴为基准判断趋势
		for (int i = 0; i < totalPts && (startIndex + i) < dataSize; i++)
		{
			int idx = startIndex + i;
			if (!macdData[idx].valid)
			{
				prevBar = 0.0;   // 数据中断后重新以0轴为基准
				continue;
			}

			const double barVal = macdData[idx].bar;
			int barX = SlotCenterX(geom, x, width, i) - geom.barWidth / 2;
			int barHeight = static_cast<int>(std::abs(barVal) * geom.barUnitY);
			// 最小高度保护：数值极小时柱子至少2px，避免肉眼不可见
			barHeight = max(2, barHeight);

			COLORREF color;
			if (barVal >= 0)
				color = (barVal >= prevBar) ? COLOR_MACD_BAR_UP_DARK : COLOR_MACD_BAR_UP_LIGHT;
			else
				color = (barVal <= prevBar) ? COLOR_MACD_BAR_DOWN_DARK : COLOR_MACD_BAR_DOWN_LIGHT;

			CBrush brush(color);
			int barY = (barVal >= 0) ? geom.zeroY - barHeight : geom.zeroY;
			memDC.FillRect(CRect(barX, barY, barX + geom.barWidth,
				geom.zeroY + (barVal >= 0 ? 0 : barHeight)), &brush);

			prevBar = barVal;
		}
	}

	// 收集DIF/DEA有效采样点（双线与极值标记共用同一份采样）
	std::vector<MacdPoint> CollectMacdPoints(const std::vector<MACDData>& macdData, const MacdGeom& geom,
		int x, int width, int startIndex, int totalPts)
	{
		std::vector<MacdPoint> pts;
		pts.reserve(totalPts);
		for (int i = 0; i < totalPts && (startIndex + i) < static_cast<int>(macdData.size()); i++)
		{
			int idx = startIndex + i;
			if (!macdData[idx].valid)
				continue;
			pts.push_back({ SlotCenterX(geom, x, width, i),
				geom.zeroY - static_cast<int>(macdData[idx].dif * geom.unitY),
				geom.zeroY - static_cast<int>(macdData[idx].dea * geom.unitY),
				macdData[idx].dif, macdData[idx].dea });
		}
		return pts;
	}

	// 绘制 DIF/DEA 双线（分段动态画笔：多头DIF粗橙实线+DEA细黑实线，空头DEA粗蓝实线+DIF细黑实线）
	void DrawMacdDIFDEALines(CDC& memDC, const std::vector<MacdPoint>& pts)
	{
		if (pts.size() >= 2)
		{
			// 切分连续同状态区间（交叉点搭接1根bar，消除间隙）
			enum EMacdState { STATE_LONG, STATE_SHORT };
			struct Seg { int from; int to; EMacdState state; };
			std::vector<Seg> segList;
			int segStart = 0;
			EMacdState curState = (pts[0].dif >= pts[0].dea) ? STATE_LONG : STATE_SHORT;
			for (size_t i = 1; i < pts.size(); i++)
			{
				EMacdState st = (pts[i].dif >= pts[i].dea) ? STATE_LONG : STATE_SHORT;
				if (st != curState)
				{
					segList.push_back({ segStart, static_cast<int>(i), curState });
					segStart = static_cast<int>(i);
					curState = st;
				}
			}
			segList.push_back({ segStart, static_cast<int>(pts.size()) - 1, curState });

			// 分段绘制
			for (const auto& seg : segList)
			{
				std::vector<CPoint> ptsDif, ptsDea;
				ptsDif.reserve(seg.to - seg.from + 1);
				ptsDea.reserve(seg.to - seg.from + 1);
				for (int i = seg.from; i <= seg.to; i++)
				{
					ptsDif.push_back(CPoint(pts[i].x, pts[i].yDif));
					ptsDea.push_back(CPoint(pts[i].x, pts[i].yDea));
				}

				if (seg.state == STATE_LONG)
				{
					// 多头：DIF粗橙色实线（主线），DEA细黑色实线（辅助）
					CPen penMain(PS_SOLID, 2, COLOR_DARK_ORANGE);
					CPen penSub(PS_SOLID, 1, COLOR_BLACK);
					memDC.SelectObject(&penMain);
					memDC.Polyline(&ptsDif[0], static_cast<int>(ptsDif.size()));
					memDC.SelectObject(&penSub);
					memDC.Polyline(&ptsDea[0], static_cast<int>(ptsDea.size()));
				}
				else
				{
					// 空头：DEA粗蓝色实线（主线），DIF细黑色实线（辅助）
					CPen penMain(PS_SOLID, 2, COLOR_BLUE_AVG1);
					CPen penSub(PS_SOLID, 1, COLOR_BLACK);
					memDC.SelectObject(&penMain);
					memDC.Polyline(&ptsDea[0], static_cast<int>(ptsDea.size()));
					memDC.SelectObject(&penSub);
					memDC.Polyline(&ptsDif[0], static_cast<int>(ptsDif.size()));
				}
			}
		}
		else if (pts.size() == 1)
		{
			// 单点：画小圆点
			CPen penMain(PS_SOLID, 2, (pts[0].dif >= pts[0].dea) ? COLOR_DARK_ORANGE : COLOR_BLUE_AVG1);
			memDC.SelectObject(&penMain);
			memDC.SetPixel(pts[0].x, pts[0].yDif, (pts[0].dif >= pts[0].dea) ? COLOR_DARK_ORANGE : COLOR_BLACK);
			memDC.SetPixel(pts[0].x, pts[0].yDea, (pts[0].dif >= pts[0].dea) ? COLOR_BLACK : COLOR_BLUE_AVG1);
		}
	}

	// ===== 叠加KDJ的J线（紫色）：点击KDJ按钮后开启（ctx.overlayKDJInMacd）=====
	// J值范围(通常-10~110)与DIF量级无关，独立线性映射到图表全高。
	// 量程固定为 [-30, 130]：分屏三列（30分/5分/分时）以及单独视图都用同一量程，
	// J=0 / J=100 参考线的纵坐标在各图中完全一致，不会因各列可视区间J极值不同而上下漂移
	constexpr double J_OVERLAY_MIN = -30.0;
	constexpr double J_OVERLAY_MAX = 130.0;

	void DrawMacdKDJOverlay(CDC& memDC, const TimelineDrawContext* modelData, const MacdGeom& geom,
		int x, int y, int width, int height, int startIndex, int totalPts)
	{
		if (!modelData || !modelData->overlayKDJInMacd || !modelData->indicatorModel)
			return;
		const auto& kdjData = modelData->indicatorModel->GetKDJ();
		if (kdjData.empty())
			return;

		const double jMin = J_OVERLAY_MIN;
		const double jMax = J_OVERLAY_MAX;

		const int jPadding = g_data.RDPI(4);
		const int jTop = y + jPadding;
		const int jBottom = y + height - jPadding;
		if (jBottom <= jTop)
			return;
		const float jUnit = (jBottom - jTop) / static_cast<float>(jMax - jMin);
		auto jToY = [&](double jval) {
			// 超出量程时贴边绘制，避免曲线跑出图表区域
			int py = jTop + static_cast<int>((jMax - jval) * jUnit);
			return (std::max)(jTop, (std::min)(py, jBottom));
		};

		// J线量程刻度：0/100两条灰色虚线（样式与KDJ副图的量程边界线一致）
		const double jRefValues[] = { 0.0, 100.0 };
		DrawRefLines(memDC, x, width, jRefValues, 2, jToY, PS_DASH, COLOR_GRAY_GRID);

		CPen jPen(PS_SOLID, 1, COLOR_BG_PURPLE);
		CPen* pOldJPen = memDC.SelectObject(&jPen);
		bool jFirst = true;
		for (int i = 0; i < totalPts && (startIndex + i) < static_cast<int>(kdjData.size()); i++)
		{
			const auto& kd = kdjData[startIndex + i];
			if (!kd.valid) { jFirst = true; continue; }
			int px = SlotCenterX(geom, x, width, i);
			int py = jToY(kd.j);
			if (jFirst) { memDC.MoveTo(px, py); jFirst = false; }
			else memDC.LineTo(px, py);
		}
		memDC.SelectObject(pOldJPen);
	}

	// DIF 极值标记的实际绘制（不依赖类状态，故下沉为本文件内自由函数，
	// 供 DrawMacdDIFExtremeMarks 与 CIndicatorChart::DrawDifExtremeMark 共用）
	// 最高点倒三角、最低点正三角（实心，直接标记在快线上）
	void DrawDifMark(CDC& memDC, int markX, int markY, bool isHigh)
	{
		COLORREF color = isHigh ? COLOR_BG_PURPLE : COLOR_BG_DARK_GREEN;
		const int w = g_data.RDPI(3);   // 三角半宽
		const int h = g_data.RDPI(4);   // 三角半高

		// 最高点：倒三角（顶点朝下）；最低点：正三角（顶点朝上）
		CPoint tri[3];
		if (isHigh)
		{
			tri[0] = CPoint(markX, markY + h);
			tri[1] = CPoint(markX - w, markY - h);
			tri[2] = CPoint(markX + w, markY - h);
		}
		else
		{
			tri[0] = CPoint(markX, markY - h);
			tri[1] = CPoint(markX - w, markY + h);
			tri[2] = CPoint(markX + w, markY + h);
		}

		CBrush brush(color);
		CPen pen(PS_SOLID, 1, color);
		CBrush* pOldBrush = memDC.SelectObject(&brush);
		CPen* pOldPen = memDC.SelectObject(&pen);
		memDC.Polygon(tri, 3);
		memDC.SelectObject(pOldBrush);
		memDC.SelectObject(pOldPen);
	}

	// DIF 最高/最低点标记：在MACD区域上下边界处画实心三角（最高点倒三角、最低点正三角）
	// 5分钟/30分钟模式优先展示最后一个交易日（可视序列末尾连续同fullTime日期）的极值，
	// 可视序列无法界定日期（分时模式）时退回整个可视区间
	void DrawMacdDIFExtremeMarks(CDC& memDC, const std::vector<MacdPoint>& pts,
		const std::vector<STOCK::TimelinePoint>& timelinePoint, int totalPts,
		int chartTop, int chartHeight)
	{
		if (pts.size() < 2)
			return;

		// 最后交易日界：从末尾向前找连续同fullTime日期（如"2026-09-11"）的点
		// 分时点fullTime=0的用time（无日期）→ 最后全区间
		std::string lastDay;
		for (int i = totalPts - 1; i >= 0; --i)
		{
			const auto& tp = timelinePoint[i];
			const std::string& ft = tp.fullTime.empty() ? tp.time : tp.fullTime;
			if (ft.length() >= 10 && ft[4] == '-' && ft[7] == '-')
			{
				lastDay = ft.substr(0, 10);
				break;
			}
		}
		int dayFirst = totalPts;
		if (!lastDay.empty())
		{
			for (int i = totalPts - 1; i >= 0; --i)
			{
				const std::string& ft = timelinePoint[i].fullTime;
				if (ft.substr(0, 10) == lastDay) dayFirst = i;
				else break;
			}
		}

		int difHiIdx = -1, difLoIdx = -1;
		double difHi = -1e308, difLo = 1e308;
		// 优先扫描最后交易日区间；区间内不足2点时扫描整个可视区间
		int scanFrom = (!lastDay.empty() && dayFirst < totalPts - 1) ? dayFirst : 0;
		for (int i = scanFrom; i < static_cast<int>(pts.size()); i++)
		{
			if (pts[i].dif > difHi) { difHi = pts[i].dif; difHiIdx = i; }
			if (pts[i].dif < difLo) { difLo = pts[i].dif; difLoIdx = i; }
		}
		// 三角标记贴着MACD区域上下边界绘制（中心内缩半个三角高度，避免越界）
		const int markHalfH = g_data.RDPI(4);
		const int highMarkY = chartTop + markHalfH;
		const int lowMarkY = chartTop + chartHeight - markHalfH;
		if (difHiIdx >= 0)
			DrawDifMark(memDC, pts[difHiIdx].x, highMarkY, true);
		if (difLoIdx >= 0 && difLoIdx != difHiIdx)
			DrawDifMark(memDC, pts[difLoIdx].x, lowMarkY, false);
	}
}

void CIndicatorChart::DrawMACDChart(CDC& memDC, int x, int y, int width, int height,
	const std::vector<STOCK::TimelinePoint>& timelinePoint,
	const std::vector<MACDData>& macdData, int startIndex /* = 0 */, int visibleCount /* = -1 */, int xAxisPoints /* = 0 */,
	const TimelineDrawContext* modelData /* = nullptr */)
{
	if (timelinePoint.empty() || macdData.empty())
		return;

	const int totalPts = static_cast<int>(timelinePoint.size());
	const MacdGeom geom = CalcMacdGeom(macdData, totalPts, startIndex, x, y, width, height, xAxisPoints);

	// 零轴画笔：整个区域绘制期间保持选中，函数末尾还原
	CPen zeroPen(PS_SOLID, 1, COLOR_GRAY_MIDDLE);
	CPen* pOldPen = memDC.SelectObject(&zeroPen);

	// 背景在最底层，柱/线后画不会被覆盖
	DrawMacdDIFUpBackground(memDC, macdData, modelData, geom, x, y, width, height, startIndex, totalPts);

	memDC.MoveTo(x, geom.zeroY);
	memDC.LineTo(x + width, geom.zeroY);

	DrawMacdBars(memDC, macdData, geom, x, y, width, height, startIndex, totalPts);

	// DIF/DEA双线、KDJ的J线叠加、DIF极值标记
	const std::vector<MacdPoint> pts = CollectMacdPoints(macdData, geom, x, width, startIndex, totalPts);
	DrawMacdDIFDEALines(memDC, pts);
	DrawMacdKDJOverlay(memDC, modelData, geom, x, y, width, height, startIndex, totalPts);
	DrawMacdDIFExtremeMarks(memDC, pts, timelinePoint, totalPts, y, height);

	memDC.SelectObject(pOldPen);

	// 绘制金叉死叉标记：金叉红色↑，死叉绿色↓
	// 金叉死叉信号：直接读模型缓存序列，不再每帧重算
	static const std::vector<MACDCrossSignal> emptyCross;
	const auto& crossSignals = (modelData && modelData->indicatorModel)
		? modelData->indicatorModel->GetMACDCross() : emptyCross;
	const int dotRadius = g_data.RDPI(3);

	CrossMarkGeom markGeom;
	markGeom.markX = [&](int i) { return SlotCenterX(geom, x, width, i); };
	markGeom.markY = [&](int i) { return geom.zeroY - static_cast<int>(macdData[startIndex + i].dif * geom.unitY); };
	// 所有金叉/死叉圆点照常绘制，仅最近一个金叉/死叉处保留箭头
	markGeom.arrowOnlyLast = true;
	// 箭头语义：金叉恒为红↑、死叉恒为绿↓（箭头头朝交叉方向）；
	// 位置按交叉点DIF所在0轴上/下半区：0轴上方贴图表顶边，0轴下方贴底边，
	// 箭头全部画在图表内部、不越过MACD图像边缘
	markGeom.drawArrow = [&](int i, int markX, int /*markY*/, bool isGolden) {
		bool aboveZero = (macdData[startIndex + i].dif >= 0);
		DrawCrossArrow2(memDC, markX, aboveZero ? y : (y + height), dotRadius, isGolden, aboveZero);
		};
	DrawCrossSignalMarks(memDC, crossSignals, startIndex, totalPts, markGeom);
}

// ========== DrawVolumeChartArea ==========

void CIndicatorChart::DrawVolumeChartArea(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int areaHeight, bool drawTimeLabels, const HoverState& hover)
{
	const int titleH = g_data.RDPI(16);
	int oldBkMode = memDC.SetBkMode(TRANSPARENT);

	// 标题栏背景 + 文字
	memDC.FillSolidRect(CRect(0, areaTop, ctx.chartWidth, areaTop + titleH), COLOR_LIGHT_BLUE);
	DrawVolumeTitleBar(memDC, ctx, areaTop, titleH, hover);

	memDC.SetBkMode(oldBkMode);

	const int chartTop = areaTop + titleH;
	const int chartHeight = areaHeight - titleH;
	DrawVolumeChartBody(memDC, ctx, chartTop, chartHeight, hover);

	if (drawTimeLabels && !ctx.timelinePoint->empty())
	{
		// 时间标签：柱中心对齐，5/30分钟隔天交替黑色（公共函数DrawTimeLabelsAt）
		DrawTimeLabelsAt(memDC, *ctx.timelinePoint, ctx.chartWidth,
			chartTop + chartHeight + g_data.RDPI(2), ctx.xAxisPoints, ctx.xAxisLabelCount);
	}
}

// ========== 实时净流入区域 ==========

// 净流入文本（手）：带正负号，>=1万折算为万并保留2位小数
static CString FormatNetVolumeText(long long net)
{
	CString str;
	const TCHAR* sign = net > 0 ? _T("+") : (net < 0 ? _T("-") : _T(""));
	long long absVal = net < 0 ? -net : net;
	if (absVal >= 10000)
		str.Format(_T("%s%s万"), sign, (LPCTSTR)CCommon::FormatNumber(absVal / 10000.0, 2));
	else
		str.Format(_T("%s%lld"), sign, absVal);
	return str;
}

// "HH:MM" → 当日分钟数，解析失败返回-1
static int MinuteKeyToInt(const std::string& key)
{
	auto pos = key.find(':');
	if (pos == std::string::npos)
		return -1;
	int h = std::atoi(key.substr(0, pos).c_str());
	int m = std::atoi(key.substr(pos + 1).c_str());
	if (h < 0 || h > 23 || m < 0 || m > 59)
		return -1;
	return h * 60 + m;
}

// 实时净流入图：取每分钟主动买-主动卖手数，以0轴为中心，正流入向上画红柱、负流入向下画绿柱
void CIndicatorChart::DrawNetInflowChartArea(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int areaHeight, bool drawTimeLabels, const HoverState& hover)
{
	const auto& timelinePoint = *ctx.timelinePoint;

	// 按数据点时间从分时成交汇总取净流入（手）：当前值 + 周期内最高/最低（用于K线式上下影线）
	std::vector<long long> netVols(timelinePoint.size(), 0);
	std::vector<long long> netHighs(timelinePoint.size(), 0);
	std::vector<long long> netLows(timelinePoint.size(), 0);
	if (!timelinePoint.empty() && !ctx.realtimeData.code.empty())
	{
		// 分屏时 30分/5分列会跨天显示：按数据点自身日期分别加载分钟汇总（同一帧内按日期缓存）
		const std::string todayStr = CCommon::get_stock_trade_date();
		std::map<std::string, std::map<std::string, STOCK::TickSummary>> daySummaryCache;
		auto getSummary = [&](const std::string& date) -> const std::map<std::string, STOCK::TickSummary>&
			{
				auto it = daySummaryCache.find(date);
				if (it != daySummaryCache.end())
					return it->second;
				return daySummaryCache.emplace(date,
					g_data.GetDbManager().LoadTickSummary(ctx.realtimeData.code, date)).first->second;
			};

		// 用当前列自己的视图模式（分屏时 30分/5分/分时列各自不同），不能用全局当前模式
		auto curMode = hover.viewMode;

		// 分时列：一次查询可视分钟范围内的逐笔成交，用于累计分钟内净流入的运行高低点
		std::vector<STOCK::Transaction> tickCache;
		std::map<std::string, std::vector<const STOCK::Transaction*>> minuteTicks;
		if (curMode == UI_VIEW_TIMELINE)
		{
			std::string firstKey = CCommon::subtractOneMinuteFast(timelinePoint.front().time.substr(0, 5));
			std::string lastKey = CCommon::subtractOneMinuteFast(timelinePoint.back().time.substr(0, 5));
			tickCache = g_data.GetDbManager().LoadTicksInRange(ctx.realtimeData.code, todayStr, firstKey, lastKey);
			for (const auto& t : tickCache)
				minuteTicks[t.timeKey].push_back(&t);
		}

		for (size_t i = 0; i < timelinePoint.size(); ++i)
		{
			const auto& item = timelinePoint[i];
			if (curMode == UI_VIEW_TIMELINE)
			{
				const std::string key = CCommon::subtractOneMinuteFast(item.time.substr(0, 5));
				auto mt = minuteTicks.find(key);
				if (mt != minuteTicks.end() && !mt->second.empty())
				{
					// 分钟内逐笔累计（buyorsell: 0=主动买 1=主动卖），得到该分钟净流入的运行高低点与当前值
					long long running = 0, high = 0, low = 0;
					for (const auto* t : mt->second)
					{
						running += (t->buyOrSell == 0) ? static_cast<long long>(t->vol) : -static_cast<long long>(t->vol);
						high = max(high, running);
						low = min(low, running);
					}
					netVols[i] = running;
					netHighs[i] = high;
					netLows[i] = low;
				}
				else
				{
					// 无逐笔数据时退回分钟汇总值（高低值与当前值一致）
					const auto& summary = getSummary(todayStr);
					auto it = summary.find(key);
					if (it != summary.end())
					{
						netVols[i] = static_cast<long long>(it->second.buy) - static_cast<long long>(it->second.sell);
						netHighs[i] = netLows[i] = netVols[i];
					}
				}
			}
			else if (curMode == UI_VIEW_MIN5_KLINE || curMode == UI_VIEW_MIN30_KLINE)
			{
				// K线模式：按时间窗口 [K线结束时刻-interval, K线结束时刻) 累加分钟买卖量。
				// 未走完的K线（如9:40时最新30分K线显示10:00）只累计窗口内已有数据，随行情实时更新
				std::string date = (item.fullTime.size() >= 10 && item.fullTime[4] == '-')
					? item.fullTime.substr(0, 10) : todayStr;
				const auto& summary = getSummary(date);
				if (summary.empty())
					continue;
				int labelMin = MinuteKeyToInt(item.time);
				if (labelMin < 0)
					continue;
				int interval = (curMode == UI_VIEW_MIN5_KLINE) ? 5 : 30;
				int startMin = labelMin - interval;
				if (startMin < 0)
					startMin = 0;
				char startKey[8], endKey[8];
				sprintf_s(startKey, "%02d:%02d", startMin / 60, startMin % 60);
				sprintf_s(endKey, "%02d:%02d", labelMin / 60, labelMin % 60);
				// 逐分钟累计得到周期内净流入的运行轨迹，记录最高/最低/当前值（用于上下影线）
				long long running = 0, high = 0, low = 0;
				for (auto it = summary.lower_bound(std::string(startKey));
					it != summary.end() && it->first < std::string(endKey); ++it)
				{
					running += static_cast<long long>(it->second.buy) - static_cast<long long>(it->second.sell);
					high = max(high, running);
					low = min(low, running);
				}
				netVols[i] = running;
				netHighs[i] = high;
				netLows[i] = low;
			}
		}
	}

	const int titleH = g_data.RDPI(16);
	int oldBkMode = memDC.SetBkMode(TRANSPARENT);

	// 标题栏背景 + 文字
	memDC.FillSolidRect(CRect(0, areaTop, ctx.chartWidth, areaTop + titleH), COLOR_LIGHT_BLUE);
	DrawNetInflowTitleBar(memDC, ctx, areaTop, titleH, hover, netVols);

	memDC.SetBkMode(oldBkMode);

	const int chartTop = areaTop + titleH;
	const int chartHeight = areaHeight - titleH;
	DrawNetInflowChartBody(memDC, ctx, chartTop, chartHeight, netVols, netHighs, netLows);
	DrawNetInflowGrid(memDC, ctx, chartTop, chartHeight, netVols, netHighs, netLows);

	if (drawTimeLabels && !timelinePoint.empty())
	{
		DrawTimeLabelsAt(memDC, timelinePoint, ctx.chartWidth,
			chartTop + chartHeight + g_data.RDPI(2), ctx.xAxisPoints, ctx.xAxisLabelCount);
	}
}

// 标题栏右侧布林轨数值：统一取可视区间最后一个有效值
static CString FormatBollTitleValue(const TimelineDrawContext& ctx, const std::vector<double>& seq, bool threeDecimals)
{
	if (!ctx.indicatorModel) return CString();
	double val = GetLatestVisibleIndicatorValue(seq, ctx.startIndex, ctx.visibleCount);
	if (val <= 0) return CString();
	return threeDecimals ? CCommon::FormatETFPrice(val) : CCommon::FormatFloat(val);
}

static CString GetBollLowerTitleText(const TimelineDrawContext& ctx, bool threeDecimals)
{
	return FormatBollTitleValue(ctx, ctx.indicatorModel ? ctx.indicatorModel->GetBollLower() : std::vector<double>(), threeDecimals);
}

// 在标题栏靠右绘制布林轨项（黑标签 + 轨道色数值）
// highlightBg 非 0 时：该整项以该背景色填充并使用白色文字（用于突出三列布林轨极值）
static void DrawBollBandTitleItem(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int titleH,
	const CString& label, const CString& valText, COLORREF valColor, COLORREF highlightBg = 0)
{
	if (valText.IsEmpty()) return;
	int centerY = areaTop + titleH / 2;
	CSize ls = memDC.GetTextExtent(label);
	CSize vs = memDC.GetTextExtent(valText);
	const int gap = g_data.RDPI(4);
	const int padX = g_data.RDPI(2);
	const int padY = g_data.RDPI(1);
	const int itemWidth = static_cast<int>(ls.cx + vs.cx);
	// 高亮时左右各留内边距，避免背景色块贴边或被裁剪
	const int extra = (highlightBg != 0) ? padX * 2 : 0;
	int x = (std::max)(gap, ctx.chartWidth - gap - itemWidth - extra);
	if (highlightBg != 0)
	{
		// 高亮：整块填充背景色 + 白色文字（无边框）
		const int textH = static_cast<int>((std::max)(ls.cy, vs.cy));
		const int boxH = textH + padY * 2;
		CRect box(x - padX, centerY - boxH / 2, x + itemWidth + padX, centerY + boxH / 2);
		memDC.FillSolidRect(box, highlightBg);
		memDC.SetTextColor(COLOR_WHITE);
		memDC.TextOut(x, centerY - ls.cy / 2, label);
		x += ls.cx;
		memDC.TextOut(x, centerY - vs.cy / 2, valText);
		return;
	}
	memDC.SetTextColor(COLOR_BLACK);
	memDC.TextOut(x, centerY - ls.cy / 2, label);
	x += ls.cx;
	memDC.SetTextColor(valColor);
	memDC.TextOut(x, centerY - vs.cy / 2, valText);
}

void CIndicatorChart::DrawNetInflowTitleBar(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int titleH,
	const HoverState& hover, const std::vector<long long>& netVols)
{
	if (netVols.empty())
		return;

	// 悬停时显示悬停分钟的值；鼠标移出后始终显示最后一根净流入柱（最新有效数据点）
	int displayIdx = static_cast<int>(netVols.size()) - 1;
	if (hover.isHoveringVolume && hover.hoveredBarIndex >= 0 && hover.hoveredBarIndex < static_cast<int>(netVols.size()))
	{
		displayIdx = hover.hoveredBarIndex;
	}
	else
	{
		for (int i = static_cast<int>(netVols.size()) - 1; i >= 0; --i)
		{
			if (netVols[i] != 0)
			{
				displayIdx = i;
				break;
			}
		}
	}
	displayIdx = max(0, min(displayIdx, static_cast<int>(netVols.size()) - 1));

	long long net = netVols[displayIdx];
	int xPos = g_data.RDPI(4);
	int centerY = areaTop + titleH / 2;

	CString label = _T("流入:");
	CString valText = FormatNetVolumeText(net);
	// 布林下轨在此处靠右显示，字体自适应需同时兼顾左侧净流入与右侧下轨
	CString bollDnText = GetBollLowerTitleText(ctx, ctx.realtimeData.IsETF());

	// 与走势图/成交量/MACD标题栏统一字体基准，空间不足时再按可用宽高等比缩小并裁剪，避免文字溢出
	int savedDC = memDC.SaveDC();
	memDC.IntersectClipRect(0, areaTop, ctx.chartWidth, areaTop + titleH);
	CFont titleFont;
	CFont* pOldTitleFont = nullptr;
	CString sampleText = label + valText;
	if (!bollDnText.IsEmpty())
		sampleText += CString(_T(" 下:")) + bollDnText;
	if (CreateFittedTitleFont(memDC, sampleText, ctx.chartWidth - g_data.RDPI(8), titleH, titleFont,
		TITLE_BAR_MIN_FONT_HEIGHT, TITLE_BAR_FONT_SCALE))
		pOldTitleFont = memDC.SelectObject(&titleFont);

	memDC.SetTextColor(COLOR_GRAY_TEXT);
	CSize labelSize = memDC.GetTextExtent(label);
	memDC.TextOut(xPos, centerY - labelSize.cy / 2, label);
	xPos += labelSize.cx;

	memDC.SetTextColor(net >= 0 ? COLOR_RED_UP : COLOR_GREEN_DOWN);
	CSize valSize = memDC.GetTextExtent(valText);
	memDC.TextOut(xPos, centerY - valSize.cy / 2, valText);

	// 分时三列中下轨值最小者以绿色底 + 白字突出
	DrawBollBandTitleItem(memDC, ctx, areaTop, titleH, _T("下:"), bollDnText,
		COLOR_GREEN_DOWN, ctx.bollLowerIsMin ? COLOR_GREEN_DOWN : 0);

	if (pOldTitleFont)
		memDC.SelectObject(pOldTitleFont);
	memDC.RestoreDC(savedDC);
}

void CIndicatorChart::DrawNetInflowChartBody(CDC& memDC, const TimelineDrawContext& ctx, int chartTop, int chartHeight,
	const std::vector<long long>& netVols, const std::vector<long long>& netHighs, const std::vector<long long>& netLows)
{
	if (netVols.empty() || chartHeight <= 0)
		return;

	// 缩放按周期内最高/最低值计算，保证上下影线完整可见
	long long maxAbs = 0;
	for (size_t i = 0; i < netVols.size(); ++i)
	{
		long long hi = i < netHighs.size() ? netHighs[i] : netVols[i];
		long long lo = i < netLows.size() ? netLows[i] : netVols[i];
		maxAbs = max(maxAbs, std::abs(hi));
		maxAbs = max(maxAbs, std::abs(lo));
		maxAbs = max(maxAbs, std::abs(netVols[i]));
	}
	if (maxAbs == 0)
		return;

	const int centerY = chartTop + chartHeight / 2;
	const int halfH = chartHeight / 2;
	const int xSlots = ctx.xAxisPoints > 0 ? ctx.xAxisPoints : static_cast<int>(netVols.size());
	int slotWidth = xSlots > 0 ? ctx.chartWidth / xSlots : 1;
	int barWidth = max(2, slotWidth - 1);
	// 柱宽缩小 1/4（最小保留 2px，避免窄列时柱子消失）
	barWidth = max(2, barWidth * 3 / 4);
	int halfSlot = slotWidth / 2;
	auto valueToY = [&](long long v) -> int
		{
			return centerY - static_cast<int>(v / static_cast<double>(maxAbs) * halfH);
		};

	for (int i = 0; i < static_cast<int>(netVols.size()); ++i)
	{
		long long cur = netVols[i];
		long long high = i < static_cast<int>(netHighs.size()) ? netHighs[i] : cur;
		long long low = i < static_cast<int>(netLows.size()) ? netLows[i] : cur;
		if (cur == 0 && high == 0 && low == 0)
			continue;
		// K线式：实体为 0轴~当前值；上影线=实体顶部（当前值为负时是0轴）到最高值；下影线=实体底部到最低值
		high = max(high, max(cur, 0LL));
		low = min(low, min(cur, 0LL));
		COLORREF color = cur > 0 ? COLOR_RED_UP : (cur < 0 ? COLOR_GREEN_DOWN : RGB(150, 150, 150));
		int barX = static_cast<int>(ctx.chartWidth / static_cast<float>(xSlots) * i) + halfSlot - barWidth / 2;
		int bodyTop = valueToY(max(cur, 0LL));
		int bodyBottom = valueToY(min(cur, 0LL));
		// 柱子最小高度保证 3px；按数值正负向对应方向补齐，避免正值柱体被补到0轴下方
		if (bodyBottom - bodyTop < 3)
		{
			if (cur >= 0)
				bodyTop = bodyBottom - 3;
			else
				bodyBottom = bodyTop + 3;
		}

		// 影线用 2px 宽填充矩形实现：以柱体中心对齐；上影线固定红色，下影线固定绿色
		int wickLeft = barX + barWidth / 2;
		if (high > max(cur, 0LL))
			memDC.FillSolidRect(CRect(wickLeft, valueToY(high), wickLeft + 1, bodyTop), COLOR_RED_UP);
		if (low < min(cur, 0LL))
			memDC.FillSolidRect(CRect(wickLeft, bodyBottom, wickLeft + 1, valueToY(low) + 1), COLOR_GREEN_DOWN);

		CBrush brush(color);
		memDC.FillRect(CRect(barX, bodyTop, barX + barWidth, bodyBottom), &brush);
	}
}

void CIndicatorChart::DrawNetInflowGrid(CDC& memDC, const TimelineDrawContext& ctx, int chartTop, int chartHeight,
	const std::vector<long long>& netVols, const std::vector<long long>& netHighs, const std::vector<long long>& netLows)
{
	// 与正文同一缩放口径：含上下影线极值
	long long maxAbs = 0;
	for (size_t i = 0; i < netVols.size(); ++i)
	{
		long long hi = i < netHighs.size() ? netHighs[i] : netVols[i];
		long long lo = i < netLows.size() ? netLows[i] : netVols[i];
		maxAbs = max(maxAbs, std::abs(hi));
		maxAbs = max(maxAbs, std::abs(lo));
		maxAbs = max(maxAbs, std::abs(netVols[i]));
	}
	if (maxAbs == 0)
		return;

	CPen pGrid(PS_DOT, 1, COLOR_GRAY_GRID);
	CPen* pOld = memDC.SelectObject(&pGrid);

	// 顶边框 + 上下 1/4 刻度虚线（对应 ±maxAbs/2），左侧显示刻度值
	memDC.MoveTo(0, chartTop);
	memDC.LineTo(ctx.chartWidth, chartTop);

	int labelSavedDC = memDC.SaveDC();
	CFont labelFont;
	if (CreateScaledUiFont(memDC, labelFont, AXIS_LABEL_FONT_SCALE))
		memDC.SelectObject(&labelFont);
	memDC.SetTextColor(COLOR_GRAY_TEXT);
	for (int i = 1; i <= 3; i += 2)
	{
		int yPos = chartTop + chartHeight * i / 4;
		memDC.MoveTo(0, yPos);
		memDC.LineTo(ctx.chartWidth, yPos);
		long long volAtLine = (i == 1) ? (maxAbs / 2) : -(maxAbs / 2);
		CString volLabel = FormatNetVolumeText(volAtLine);
		CSize labelSize = memDC.GetTextExtent(volLabel);
		memDC.TextOut(-labelSize.cx - g_data.RDPI(3), yPos - labelSize.cy / 2, volLabel);
	}
	memDC.RestoreDC(labelSavedDC);

	// 0轴中线（实线，加粗视觉区分）
	CPen axisPen(PS_SOLID, 1, RGB(150, 150, 150));
	memDC.SelectObject(&axisPen);
	int centerY = chartTop + chartHeight / 2;
	memDC.MoveTo(0, centerY);
	memDC.LineTo(ctx.chartWidth, centerY);
	memDC.SelectObject(&pGrid);

	// 竖向虚线：柱中心对齐，5/30分钟隔天交替黑色
	if (!ctx.timelinePoint->empty())
	{
		DrawDayColoredVLines(memDC, *ctx.timelinePoint, ctx.chartWidth, ctx.xAxisPoints,
			chartTop, chartHeight, pGrid);
	}
	memDC.SelectObject(pOld);
}

// ========== 成交量标题栏（CJL区域与成交量区域共用） ==========

void CIndicatorChart::DrawVolumeTitleBar(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int titleH, const HoverState& hover)
{
	const auto& timelinePoint = *ctx.timelinePoint;

	CString perVolStr, perAmtStr;
	bool isVolHovering = !hover.timelineVolumeTitleTip.IsEmpty();
	int displayVolIdx = isVolHovering ? hover.hoveredBarIndex : static_cast<int>(timelinePoint.size()) - 1;
	displayVolIdx = max(0, min(displayVolIdx, static_cast<int>(timelinePoint.size()) - 1));
	if (displayVolIdx >= 0 && displayVolIdx < static_cast<int>(timelinePoint.size()))
	{
		const auto& displayPt = timelinePoint[displayVolIdx];
		perVolStr = CCommon::FormatVolumeInt(displayPt.volume / 100);
		double displayAmount = static_cast<double>(displayPt.volume) * displayPt.price;
		perAmtStr = CCommon::FormatAmount(displayAmount);
	}

	auto calcVolumeMA = [&](int globalIndex, int period) -> double {
		if (!ctx.fullTimeline || globalIndex < period - 1 || globalIndex >= static_cast<int>(ctx.fullTimeline->size()))
			return 0.0;
		double sum = 0.0;
		for (int i = globalIndex - period + 1; i <= globalIndex; i++)
			sum += static_cast<double>((*ctx.fullTimeline)[i].volume);
		return sum / period;
		};

	auto formatVolumeMA = [](double volume) -> CString {
		return CCommon::FormatVolumeInt(volume / 100.0);
		};

	const int globalVolIdx = ctx.startIndex + displayVolIdx;
	double volMa5 = calcVolumeMA(globalVolIdx, 5);
	double prevVolMa5 = calcVolumeMA(globalVolIdx - 1, 5);
	double volMa10 = calcVolumeMA(globalVolIdx, 10);
	double prevVolMa10 = calcVolumeMA(globalVolIdx - 1, 10);

	int xPos = g_data.RDPI(4);
	int centerY = areaTop + titleH / 2;
	const COLORREF hoverBgColor = RGB(200, 220, 255);

	// 分屏时单列宽度较窄：按可用宽高自动缩小标题栏字体，并裁剪到图区内，避免文字超出范围
	int savedDC = memDC.SaveDC();
	memDC.IntersectClipRect(0, areaTop, ctx.chartWidth, areaTop + titleH);
	CFont titleFont;
	CFont* pOldTitleFont = nullptr;
	// 布林下轨在此处靠右显示，字体自适应需兼顾全部文字
	CString bollDnText = GetBollLowerTitleText(ctx, hover.viewMode == UI_VIEW_DAY_KLINE || ctx.realtimeData.IsETF());
	{
		CString sampleText = _T("分量:") + perVolStr + _T("分额:") + perAmtStr;
		if (hover.viewMode == UI_VIEW_MIN5_KLINE)
			sampleText += _T("MA5:") + formatVolumeMA(volMa5) + _T("MA10:") + formatVolumeMA(volMa10);
		if (!bollDnText.IsEmpty())
			sampleText += CString(_T(" 下:")) + bollDnText;
		if (CreateFittedTitleFont(memDC, sampleText, ctx.chartWidth - g_data.RDPI(8), titleH, titleFont,
			TITLE_BAR_MIN_FONT_HEIGHT, TITLE_BAR_FONT_SCALE))
			pOldTitleFont = memDC.SelectObject(&titleFont);
	}

	auto drawLabelValueHL = [&](const CString& labelText, const CString& valStr, COLORREF labelColor, COLORREF valueColor, bool highlight) {
		memDC.SetTextColor(labelColor);
		CSize ls = memDC.GetTextExtent(labelText);
		memDC.TextOut(xPos, centerY - ls.cy / 2, labelText);
		xPos += ls.cx;
		memDC.SetTextColor(valueColor);
		CSize vs = memDC.GetTextExtent(valStr);
		if (highlight)
		{
			CRect hlRect(xPos, areaTop + 1, xPos + vs.cx, areaTop + titleH - 1);
			memDC.FillSolidRect(hlRect, hoverBgColor);
		}
		memDC.TextOut(xPos, centerY - vs.cy / 2, valStr);
		xPos += vs.cx + g_data.RDPI(4);
		};

	auto drawVolumeMA = [&](const CString& labelText, double maValue, double prevMaValue, COLORREF maColor) {
		if (maValue <= 0)
			return;
		CString valueText = formatVolumeMA(maValue);
		memDC.SetTextColor(maColor);
		CString text = labelText + valueText;
		CSize textSize = memDC.GetTextExtent(text);
		memDC.TextOut(xPos, centerY - textSize.cy / 2, text);
		xPos += textSize.cx;
		if (prevMaValue > 0 && maValue != prevMaValue)
		{
			CString arrowText = maValue > prevMaValue ? _T("↑") : _T("↓");
			memDC.SetTextColor(maValue > prevMaValue ? COLOR_RED_UP : COLOR_GREEN_DOWN);
			CSize arrowSize = memDC.GetTextExtent(arrowText);
			memDC.TextOut(xPos, centerY - arrowSize.cy / 2, arrowText);
			xPos += arrowSize.cx;
		}
		xPos += g_data.RDPI(4);
		};

	memDC.SetTextColor(COLOR_GRAY_TEXT);
	if (!perVolStr.IsEmpty())
		drawLabelValueHL(_T("分量:"), perVolStr, COLOR_GRAY_TEXT, COLOR_GRAY_TEXT, isVolHovering);
	if (!perAmtStr.IsEmpty())
		drawLabelValueHL(_T("分额:"), perAmtStr, COLOR_GRAY_TEXT, COLOR_GRAY_TEXT, isVolHovering);
	if (hover.viewMode == UI_VIEW_MIN5_KLINE)
	{
		drawVolumeMA(_T("MA5:"), volMa5, prevVolMa5, RGB(0, 0, 230));
		drawVolumeMA(_T("MA10:"), volMa10, prevVolMa10, RGB(0, 166, 235));
	}

	// 布林下轨靠右显示（与MACD标题栏中轨取值口径一致）
	// 分时三列中下轨值最小者以绿色底 + 白字突出
	DrawBollBandTitleItem(memDC, ctx, areaTop, titleH, _T("下:"), bollDnText,
		COLOR_GREEN_DOWN, ctx.bollLowerIsMin ? COLOR_GREEN_DOWN : 0);

	// 恢复字体与裁剪区域
	if (pOldTitleFont != nullptr)
		memDC.SelectObject(pOldTitleFont);
	memDC.RestoreDC(savedDC);
}

// ========== 成交量区域正文 ==========

void CIndicatorChart::DrawVolumeChartBody(CDC& memDC, const TimelineDrawContext& ctx, int chartTop, int chartHeight, const HoverState& hover)
{
	// 先绘制背景高亮，确保数据不被覆盖
	//CTimelineChart::DrawTimelineBackgroundHighlightsForArea(memDC, tmpCtx, chartTop, chartHeight);

	DrawVolumeChart(memDC, 0, chartTop, ctx.chartWidth, chartHeight,
		*ctx.timelinePoint, &ctx.realtimeData, 0, -1, ctx.xAxisPoints);
	DrawVolumeMALines(memDC, ctx, chartTop, chartHeight, hover);
	DrawVolumeGrid(memDC, ctx, chartTop, chartHeight);
}

// 5/10分钟成交量均线叠加（仅5分钟K线模式）
void CIndicatorChart::DrawVolumeMALines(CDC& memDC, const TimelineDrawContext& ctx, int chartTop, int chartHeight, const HoverState& hover)
{
	if (hover.viewMode != UI_VIEW_MIN5_KLINE || !ctx.fullTimeline || ctx.fullTimeline->empty()
		|| !ctx.timelinePoint || ctx.timelinePoint->empty())
		return;

	const auto& fullData = *ctx.fullTimeline;
	const int totalPoints = static_cast<int>(ctx.timelinePoint->size());
	const int startIndex = ctx.startIndex;
	const int endIndex = min(static_cast<int>(fullData.size()), startIndex + totalPoints);

	STOCK::Volume maxVolume = 0;
	for (int i = startIndex; i < endIndex; i++)
		maxVolume = max(maxVolume, fullData[i].volume);
	if (maxVolume == 0)
		return;

	// 成交量均线直接读模型缓存序列（fullTimeline等长），不再逐点重算
	static const std::vector<double> emptySeq;
	const auto& ma5 = ctx.indicatorModel ? ctx.indicatorModel->GetVolumeMA5() : emptySeq;
	const auto& ma10 = ctx.indicatorModel ? ctx.indicatorModel->GetVolumeMA10() : emptySeq;

	auto volumeToY = [&](double volume) -> int {
		int py = chartTop + chartHeight - static_cast<int>(volume / static_cast<double>(maxVolume) * chartHeight);
		return max(chartTop, min(py, chartTop + chartHeight));
		};

	auto drawVolumeMALine = [&](const std::vector<double>& values, COLORREF color) {
		CPen pen(PS_SOLID, 1, color);
		CPen* pOldPen = memDC.SelectObject(&pen);
		bool first = true;
		for (int i = 0; i < totalPoints; i++)
		{
			int globalIndex = startIndex + i;
			if (globalIndex >= static_cast<int>(values.size()) || values[globalIndex] <= 0) { first = true; continue; }
			int pointX = static_cast<int>(ctx.chartWidth / static_cast<float>(totalPoints) * i)
				+ static_cast<int>(ctx.chartWidth / static_cast<float>(totalPoints) / 2);
			int pointY = volumeToY(values[globalIndex]);
			if (first) { memDC.MoveTo(pointX, pointY); first = false; }
			else memDC.LineTo(pointX, pointY);
		}
		memDC.SelectObject(pOldPen);
		};

	drawVolumeMALine(ma5, RGB(0, 0, 230));
	drawVolumeMALine(ma10, RGB(0, 166, 235));
}

// 成交量网格线（含左侧刻度标签与隔天交替竖向虚线）
void CIndicatorChart::DrawVolumeGrid(CDC& memDC, const TimelineDrawContext& ctx, int chartTop, int chartHeight)
{
	const auto& timelinePoint = *ctx.timelinePoint;

	CPen pGrid(PS_DOT, 1, COLOR_GRAY_GRID);
	CPen* pOldVolPen = memDC.SelectObject(&pGrid);
	memDC.MoveTo(0, chartTop);
	memDC.LineTo(ctx.chartWidth, chartTop);

	if (!timelinePoint.empty())
	{
		STOCK::Volume maxVolume = 0;
		for (const auto& item : timelinePoint)
		{
			if (item.volume > maxVolume)
				maxVolume = item.volume;
		}
		if (maxVolume > 0)
		{
			CPen dotPen(PS_DOT, 1, COLOR_GRAY_MIDDLE);
			memDC.SelectObject(&dotPen);
			memDC.SetTextColor(COLOR_GRAY_TEXT);
			// 左侧成交量刻度标签统一缩小 1/15
			int labelSavedDC = memDC.SaveDC();
			CFont labelFont;
			if (CreateScaledUiFont(memDC, labelFont, AXIS_LABEL_FONT_SCALE))
				memDC.SelectObject(&labelFont);
			for (int i = 1; i <= 2; i++)
			{
				int yPos = chartTop + chartHeight * i / 3;
				memDC.MoveTo(0, yPos);
				memDC.LineTo(ctx.chartWidth, yPos);
				STOCK::Volume volAtLine = maxVolume * (3 - i) / 3;
				CString volLabel = CCommon::FormatVolumeInt(volAtLine / 100);
				CSize labelSize = memDC.GetTextExtent(volLabel);
				memDC.TextOut(-labelSize.cx - g_data.RDPI(3), yPos - labelSize.cy / 2, volLabel);
			}
			memDC.RestoreDC(labelSavedDC);
			memDC.SelectObject(&pGrid);
		}
	}

	if (!timelinePoint.empty())
	{
		// 竖向虚线：柱中心对齐，5/30分钟隔天交替黑色，其余灰色
		DrawDayColoredVLines(memDC, timelinePoint, ctx.chartWidth, ctx.xAxisPoints,
			chartTop, chartHeight, pGrid);
	}
	memDC.SelectObject(pOldVolPen);
}

// ========== DrawMacdChartArea ==========

void CIndicatorChart::DrawMacdChartArea(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int areaHeight, const CString& macdTitleTip, const HoverState& hover)
{
	const int titleH = g_data.RDPI(16);
	int oldBkMode = memDC.SetBkMode(TRANSPARENT);

	// 标题栏背景 + KDJ实时J值与布林中轨
	memDC.FillSolidRect(CRect(0, areaTop, ctx.chartWidth, areaTop + titleH), COLOR_LIGHT_BLUE);
	DrawMacdTitleBar(memDC, ctx, areaTop, titleH, hover);

	memDC.SetBkMode(oldBkMode);

	TimelineDrawContext tmpCtx = ctx;
	tmpCtx.macdChartTop = areaTop + titleH;
	tmpCtx.macdChartHeight = areaHeight - titleH;

	// 指标序列由 TechnicalIndicatorModel 在序列变化时计算并缓存，此处只读
	static const std::vector<MACDData> emptyMacd;
	const std::vector<MACDData>& macdData =
		ctx.indicatorModel ? ctx.indicatorModel->GetMACD() : emptyMacd;

	// 先绘制背景高亮，确保数据不被覆盖
	//CTimelineChart::DrawTimelineBackgroundHighlightsForArea(memDC, tmpCtx, tmpCtx.macdChartTop, tmpCtx.macdChartHeight);

	DrawMACDChart(memDC, 0, tmpCtx.macdChartTop, ctx.chartWidth, tmpCtx.macdChartHeight,
		*ctx.timelinePoint, macdData, ctx.startIndex, -1, ctx.xAxisPoints, &ctx);

	// 上下边框线 + 竖向虚线（不含时间标签）
	DrawSectionGridAndTimeLabels(memDC, tmpCtx, tmpCtx.macdChartTop, tmpCtx.macdChartHeight, false);
}

// ========== MACD标题栏 ==========

void CIndicatorChart::DrawMacdTitleBar(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int titleH, const HoverState& hover)
{
	// 左侧显示KDJ实时J值（布林中轨已移至走势图标题栏左侧）
	static const std::vector<KDJData> emptyKdjTitle;
	const std::vector<KDJData>& kdjData = ctx.indicatorModel ? ctx.indicatorModel->GetKDJ() : emptyKdjTitle;

	double kVal = 0, dVal = 0, jVal = 0;
	bool hasJVal = false;
	// 当前J值在KDJ序列中的下标（用于取前一根柱子的J值计算差值）
	int curJIdx = -1;
	if (hover.hoveredBarIndex >= 0)
	{
		int idx = ctx.startIndex + hover.hoveredBarIndex;
		if (idx >= 0 && idx < static_cast<int>(kdjData.size()))
			curJIdx = idx;
	}
	if (!hover.timelineKdjTitleTip.IsEmpty())
		hasJVal = ParseKDJTip(hover.timelineKdjTitleTip, kVal, dVal, jVal);
	if (!hasJVal && curJIdx >= 0 && kdjData[curJIdx].valid)
	{
		jVal = kdjData[curJIdx].j;
		hasJVal = true;
	}
	// 非悬停时取可视区间最后一个有效J值（与布林轨标题项同口径）
	if (!hasJVal && !kdjData.empty())
	{
		int lastIdx = ctx.startIndex + ctx.visibleCount - 1;
		if (lastIdx >= static_cast<int>(kdjData.size())) lastIdx = static_cast<int>(kdjData.size()) - 1;
		for (int i = lastIdx; i >= 0; --i)
		{
			if (kdjData[i].valid)
			{
				jVal = kdjData[i].j;
				curJIdx = i;
				hasJVal = true;
				break;
			}
		}
	}
	if (!hasJVal && ctx.indicatorModel)
		hasJVal = ctx.indicatorModel->GetLastKDJ(kVal, dVal, jVal);

	CString jValText;
	if (hasJVal)
		jValText.Format(_T("%.1f"), jVal);

	// J值 >= 100 或 <= 0 时，J值部分改用红/绿底 + 白字突出（差值与箭头不受影响）
	const bool jHighlight = hasJVal && ((jVal >= 100) || (jVal <= 0));
	const COLORREF jHighlightBg = (jVal >= 100) ? COLOR_RED_UP : COLOR_GREEN_DOWN;

	// 与前一根柱子的J值差值 + 方向箭头（红涨绿跌）
	CString jDiffText;
	CString jArrowText;
	COLORREF jDiffColor = COLOR_GRAY_TEXT;
	if (hasJVal && curJIdx > 0)
	{
		double jPrevVal = 0;
		bool hasPrev = false;
		for (int i = curJIdx - 1; i >= 0; --i)
		{
			if (kdjData[i].valid)
			{
				jPrevVal = kdjData[i].j;
				hasPrev = true;
				break;
			}
		}
		if (hasPrev)
		{
			const double diff = jVal - jPrevVal;
			// 先取整显示，差值不足0.5时保留一位小数，避免显示成0
			CString intText;
			intText.Format(_T("%.0f"), diff);
			if ((intText == _T("0") || intText == _T("-0")) && diff != 0.0)
			{
				if (diff > 0)
					jDiffText.Format(_T("+%.1f"), diff);
				else
					jDiffText.Format(_T("%.1f"), diff);
			}
			else if (diff > 0)
			{
				jDiffText = CString(_T("+")) + intText;
			}
			else
			{
				jDiffText = intText;
			}
			if (diff > 0)
			{
				jArrowText = _T("↑");
				jDiffColor = COLOR_RED_UP;
			}
			else if (diff < 0)
			{
				jArrowText = _T("↓");
				jDiffColor = COLOR_GREEN_DOWN;
			}
		}
	}
	// 标题栏字体按可用宽高自适应，并裁剪到标题栏范围内，避免窄列下文字超出范围
	int titleSavedDC = memDC.SaveDC();
	memDC.IntersectClipRect(0, areaTop, ctx.chartWidth, areaTop + titleH);
	CFont titleFitFont;
	{
		CString sampleText = _T("J:") + (jValText.IsEmpty() ? _T("999.9") : jValText);
		if (!jDiffText.IsEmpty())
			sampleText += _T(" ") + jDiffText + _T(" ") + jArrowText;
		if (jHighlight)
			sampleText += _T("  ");   // J值高亮色块左右各有内边距，测宽时一并计入
		if (CreateFittedTitleFont(memDC, sampleText, ctx.chartWidth - g_data.RDPI(8), titleH, titleFitFont,
			TITLE_BAR_MIN_FONT_HEIGHT, TITLE_BAR_FONT_SCALE))
			memDC.SelectObject(&titleFitFont);
	}

	const int centerY = areaTop + titleH / 2;
	if (!jValText.IsEmpty())
	{
		// J值配色：>=100 紫，50~100 红，0~50 绿，<=0 墨绿
		COLORREF jColor = (jVal >= 100) ? COLOR_BG_PURPLE
			: (jVal >= 50) ? COLOR_RED_UP
			: (jVal > 0) ? COLOR_GREEN_DOWN
			: COLOR_BG_DARK_GREEN;
		// J值 >= 100 或 <= 0 时，J值部分改用红/绿底 + 白字突出（差值与箭头不受影响）
		const CString jLabel = _T("J:");
		const int xLeft = g_data.RDPI(4);
		memDC.SetTextColor(COLOR_BLACK);
		CSize ls = memDC.GetTextExtent(jLabel);
		memDC.SetTextColor(jColor);
		CSize vs = memDC.GetTextExtent(jValText);

		int xCur = xLeft;
		if (jHighlight)
		{
			// 高亮：整块填充背景色 + 白色文字（仅 J 值部分）
			const int padX = g_data.RDPI(2);
			const int padY = g_data.RDPI(1);
			const int textH = static_cast<int>((std::max)(ls.cy, vs.cy));
			const int boxH = textH + padY * 2;
			CRect box(xCur - padX, centerY - boxH / 2, xCur + ls.cx + vs.cx + padX, centerY + boxH / 2);
			memDC.FillSolidRect(box, jHighlightBg);
			memDC.SetTextColor(COLOR_WHITE);
			memDC.TextOut(xCur, centerY - ls.cy / 2, jLabel);
			xCur += ls.cx;
			memDC.TextOut(xCur, centerY - vs.cy / 2, jValText);
			xCur += vs.cx + padX;   // 跨过高亮色块右侧内边距
		}
		else
		{
			memDC.SetTextColor(COLOR_BLACK);
			memDC.TextOut(xCur, centerY - ls.cy / 2, jLabel);
			xCur += ls.cx;
			memDC.SetTextColor(jColor);
			memDC.TextOut(xCur, centerY - vs.cy / 2, jValText);
			xCur += vs.cx;
		}

		// 差值 + 方向箭头（红涨绿跌）
		if (!jDiffText.IsEmpty())
		{
			xCur += g_data.RDPI(3);
			memDC.SetTextColor(jDiffColor);
			CSize ds = memDC.GetTextExtent(jDiffText);
			memDC.TextOut(xCur, centerY - ds.cy / 2, jDiffText);
			xCur += ds.cx;
			if (!jArrowText.IsEmpty())
			{
				xCur += g_data.RDPI(2);
				CSize as = memDC.GetTextExtent(jArrowText);
				memDC.TextOut(xCur, centerY - as.cy / 2, jArrowText);
			}
		}
	}

	// 布林中轨已移至走势图标题栏左侧显示，此处不再重复
	memDC.RestoreDC(titleSavedDC);
}

// ========== 指标标题栏 ==========

namespace
{
	// W&R / RSI 标题栏共用实现：悬停时按空格切分tip逐段上色，否则画默认标签
	void DrawTwoPeriodTitleBar(CDC& memDC, int areaTop, int titleH,
		const CString& titleTip, const CString& defaultLabel1, const CString& defaultLabel2)
	{
		int xPos = g_data.RDPI(4);
		int centerY = areaTop + titleH / 2;
		auto drawLabel = [&](const CString& label, const CString& value, COLORREF color) {
			memDC.SetTextColor(color);
			CString text = label + value;
			CSize ts = memDC.GetTextExtent(text);
			memDC.TextOut(xPos, centerY - ts.cy / 2, text);
			xPos += ts.cx + g_data.RDPI(4);
			};

		if (!titleTip.IsEmpty())
		{
			CString tip = titleTip;
			int pos = 0;
			CString token;
			COLORREF colors[] = { RGB(0, 68, 204), RGB(204, 34, 34) };
			int colorIdx = 0;
			while ((token = tip.Tokenize(_T(" "), pos)) != _T(""))
			{
				drawLabel(_T(""), token, colors[min(colorIdx, 1)]);
				colorIdx++;
			}
		}
		else
		{
			drawLabel(defaultLabel1, _T(""), RGB(0, 68, 204));
			drawLabel(defaultLabel2, _T(""), RGB(204, 34, 34));
		}
	}
}

void CIndicatorChart::DrawKDJTitleBar(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int titleH, const HoverState& hover)
{
	// KDJ序列由 TechnicalIndicatorModel 缓存，此处只读
	static const std::vector<KDJData> emptyKdjTitle;
	const auto& kdjData = ctx.indicatorModel ? ctx.indicatorModel->GetKDJ() : emptyKdjTitle;

	int xPos = g_data.RDPI(4);
	int centerY = areaTop + titleH / 2;
	auto drawKDJLabel = [&](const CString& label, COLORREF labelColor) {
		memDC.SetTextColor(labelColor);
		CSize ts = memDC.GetTextExtent(label);
		memDC.TextOut(xPos, centerY - ts.cy / 2, label);
		xPos += ts.cx;
		};
	auto drawKDJValue = [&](const CString& value, double val) {
		// KDJ值：>50红色，<50绿色，=50灰色
		COLORREF valColor = (val > 50) ? COLOR_RED_UP : ((val < 50) ? COLOR_GREEN_DOWN : COLOR_GRAY_TEXT);
		memDC.SetTextColor(valColor);
		CSize ts = memDC.GetTextExtent(value);
		memDC.TextOut(xPos, centerY - ts.cy / 2, value);
		xPos += ts.cx + g_data.RDPI(4);
		};

	// 获取当前K/D/J值（非悬停时直接读模型缓存）
	double kVal = 0, dVal = 0, jVal = 0;
	if (!hover.timelineKdjTitleTip.IsEmpty())
		ParseKDJTip(hover.timelineKdjTitleTip, kVal, dVal, jVal);
	else if (ctx.indicatorModel)
		ctx.indicatorModel->GetLastKDJ(kVal, dVal, jVal);

	drawKDJLabel(_T("K:"), COLOR_RED_UP);
	CString kStr; kStr.Format(_T("%.1f"), kVal);
	drawKDJValue(kStr, kVal);
	drawKDJLabel(_T("D:"), RGB(0, 68, 204));
	CString dStr; dStr.Format(_T("%.1f"), dVal);
	drawKDJValue(dStr, dVal);
	drawKDJLabel(_T("J:"), RGB(0, 136, 34));
	CString jStr; jStr.Format(_T("%.1f"), jVal);
	drawKDJValue(jStr, jVal);

	// J值趋势箭头（随悬停位置截断，规则与MACD的DIF箭头一致）
	const int trendEndIdx = ResolveTrendEndIdx(hover.timelineKdjTitleTip, hover.hoveredBarIndex,
		ctx.startIndex, static_cast<int>(kdjData.size()),
		[&kdjData](int i) { return kdjData[i].valid; });
	if (trendEndIdx < 0)
		return;

	std::vector<KDJData> subKdj(kdjData.begin(), kdjData.begin() + trendEndIdx + 1);
	auto trend = CStockIndicator::CalcKDJTrend(subKdj, GetTrendLookback(hover.viewMode));
	if (!trend.valid || trend.slope == 0.0)
		return;

	// K-D差值范围通常-20~20，阈值：1个箭头=slope>=0.5, 2个>=1.5, 3个>=3
	double absSlope = std::abs(trend.slope);
	int arrowCount = 1;
	if (absSlope >= 3) arrowCount = 3;
	else if (absSlope >= 1.5) arrowCount = 2;

	// K>=D用红色，K<D用绿色
	COLORREF arrowColor = (kdjData[trendEndIdx].k >= kdjData[trendEndIdx].d) ? COLOR_RED_UP : COLOR_GREEN_DOWN;
	DrawTrendArrows(memDC, xPos, centerY, trend.slope > 0, arrowCount, arrowColor);
}

void CIndicatorChart::DrawWRTitleBar(CDC& memDC, int areaTop, int titleH, const HoverState& hover)
{
	DrawTwoPeriodTitleBar(memDC, areaTop, titleH, hover.timelineWrTitleTip, _T("WR6:"), _T("WR14:"));
}

void CIndicatorChart::DrawRSITitleBar(CDC& memDC, int areaTop, int titleH, const HoverState& hover)
{
	DrawTwoPeriodTitleBar(memDC, areaTop, titleH, hover.timelineRsiTitleTip, _T("RSI6:"), _T("RSI14:"));
}

// ========== DrawIndicatorChartArea ==========

void CIndicatorChart::DrawIndicatorChartArea(CDC& memDC, const TimelineDrawContext& ctx, int areaTop, int areaHeight, bool drawTimeLabels, TimelineIndicator indicator, const HoverState& hover)
{
	const int titleH = g_data.RDPI(16);
	int oldBkMode = memDC.SetBkMode(TRANSPARENT);

	// 标题栏背景 + 各指标专属标题文字
	memDC.FillSolidRect(CRect(0, areaTop, ctx.chartWidth, areaTop + titleH), COLOR_LIGHT_BLUE);
	if (indicator == TimelineIndicator::KDJ)
		DrawKDJTitleBar(memDC, ctx, areaTop, titleH, hover);
	else if (indicator == TimelineIndicator::WR)
		DrawWRTitleBar(memDC, areaTop, titleH, hover);
	else if (indicator == TimelineIndicator::RSI)
		DrawRSITitleBar(memDC, areaTop, titleH, hover);
	else
		DrawVolumeTitleBar(memDC, ctx, areaTop, titleH, hover);

	memDC.SetBkMode(oldBkMode);

	const int chartTop = areaTop + titleH;
	const int chartHeight = areaHeight - titleH;
	TimelineDrawContext tmpCtx = ctx;

	if (indicator == TimelineIndicator::KDJ)
	{
		tmpCtx.macdChartTop = chartTop;
		tmpCtx.macdChartHeight = chartHeight;
		//CTimelineChart::DrawTimelineBackgroundHighlightsForArea(memDC, tmpCtx, tmpCtx.macdChartTop, tmpCtx.macdChartHeight);
		DrawTimelineKDJSection(memDC, tmpCtx, hover);
	}
	else if (indicator == TimelineIndicator::WR)
	{
		tmpCtx.macdChartTop = chartTop;
		tmpCtx.macdChartHeight = chartHeight;
		//CTimelineChart::DrawTimelineBackgroundHighlightsForArea(memDC, tmpCtx, tmpCtx.macdChartTop, tmpCtx.macdChartHeight);
		DrawTimelineWRSection(memDC, tmpCtx, hover);
	}
	else if (indicator == TimelineIndicator::RSI)
	{
		tmpCtx.macdChartTop = chartTop;
		tmpCtx.macdChartHeight = chartHeight;
		//CTimelineChart::DrawTimelineBackgroundHighlightsForArea(memDC, tmpCtx, tmpCtx.macdChartTop, tmpCtx.macdChartHeight);
		DrawTimelineRSISection(memDC, tmpCtx, hover);
	}
	else
	{
		// 成交量模式（MACD枚举值现在表示成交量）
		//CTimelineChart::DrawTimelineBackgroundHighlightsForArea(memDC, tmpCtx, chartTop, chartHeight);
		DrawVolumeChartBody(memDC, ctx, chartTop, chartHeight, hover);
	}

	// X轴时间标签已提取为独立的 DrawTimeLabels（由CFloatingWnd统一调用，
	// 不再依附于KDJ区域——该区域隐藏时标签仍需显示）
}

// ========== DrawCrossArrow ==========

void CIndicatorChart::DrawCrossArrow(CDC& memDC, int markX, int markY, int dotRadius, bool isGolden)
{
	COLORREF arrowColor = isGolden ? COLOR_RED_UP : COLOR_GREEN_DOWN;
	CBrush arrowBrush(arrowColor);
	CPen arrowPen(PS_SOLID, 1, arrowColor);
	CBrush* pOldBrush = memDC.SelectObject(&arrowBrush);
	CPen* pOldPen = memDC.SelectObject(&arrowPen);
	int aw = g_data.RDPI(3);    // 箭头头部半宽
	int ah = g_data.RDPI(5);    // 箭头头部高度
	int shaft = g_data.RDPI(7); // 箭头竖线长度
	int sw = g_data.RDPI(1);    // 箭头竖线半宽
	if (isGolden)
	{
		// ↑箭头：从圆点上边缘向上绘制（箭头头+竖线杆）
		int base = markY - dotRadius;
		CPoint pts[7] = {
			CPoint(markX, base - ah - shaft),
			CPoint(markX - aw, base - shaft),
			CPoint(markX - sw, base - shaft),
			CPoint(markX - sw, base),
			CPoint(markX + sw, base),
			CPoint(markX + sw, base - shaft),
			CPoint(markX + aw, base - shaft)
		};
		memDC.Polygon(pts, 7);
	}
	else
	{
		// ↓箭头：从圆点下边缘向下绘制（箭头头+竖线杆）
		int base = markY + dotRadius;
		CPoint pts[7] = {
			CPoint(markX, base + ah + shaft),
			CPoint(markX - aw, base + shaft),
			CPoint(markX - sw, base + shaft),
			CPoint(markX - sw, base),
			CPoint(markX + sw, base),
			CPoint(markX + sw, base + shaft),
			CPoint(markX + aw, base + shaft)
		};
		memDC.Polygon(pts, 7);
	}
	memDC.SelectObject(pOldBrush);
	memDC.SelectObject(pOldPen);
}

// ========== DrawCrossArrow2 ==========
// 金叉红↑/死叉绿↓（方向与颜色绑定语义），位置贴图表顶边/底边：
// 同一边缘的金叉/死叉箭头占据同一水平带（高度水平一致）——
// 死叉头在带内下端指向图内，金叉头在带内上端指向图外方向，
// 全部画在图表内部，不越过MACD图像边缘

void CIndicatorChart::DrawCrossArrow2(CDC& memDC, int markX, int markY, int dotRadius, bool isGolden, bool arrowAtTop)
{
	COLORREF arrowColor = isGolden ? COLOR_RED_UP : COLOR_GREEN_DOWN;
	CBrush arrowBrush(arrowColor);
	CPen arrowPen(PS_SOLID, 1, arrowColor);
	CBrush* pOldBrush = memDC.SelectObject(&arrowBrush);
	CPen* pOldPen = memDC.SelectObject(&arrowPen);
	int aw = g_data.RDPI(3);    // 箭头头部半宽
	int ah = g_data.RDPI(5);    // 箭头头部高度
	int shaft = g_data.RDPI(7); // 箭头竖线长度
	int sw = g_data.RDPI(1);    // 箭头竖线半宽
	// 同一水平带的下端（顶边模式：带从边缘dotRadius处向下延伸ah+shaft；
	// 底边模式：带从边缘dotRadius处向上延伸ah+shaft）
	int spanBot = arrowAtTop ? (markY + dotRadius + ah + shaft) : (markY - dotRadius);
	// 金叉↑：杆底=spanBot、头在带内上端；死叉↓：杆顶=带内上端、头在下端
	// （两种箭头基线不同但占据同一区间，视觉高度水平对齐）
	int base = isGolden ? spanBot : (spanBot - ah - shaft);
	if (isGolden)
	{
		// ↑箭头：头朝上、竖线杆向下连到base
		CPoint pts[7] = {
			CPoint(markX, base - ah - shaft),
			CPoint(markX - aw, base - shaft),
			CPoint(markX - sw, base - shaft),
			CPoint(markX - sw, base),
			CPoint(markX + sw, base),
			CPoint(markX + sw, base - shaft),
			CPoint(markX + aw, base - shaft)
		};
		memDC.Polygon(pts, 7);
	}
	else
	{
		// ↓箭头：头朝下、竖线杆向上连到base
		CPoint pts[7] = {
			CPoint(markX, base + ah + shaft),
			CPoint(markX - aw, base + shaft),
			CPoint(markX - sw, base + shaft),
			CPoint(markX - sw, base),
			CPoint(markX + sw, base),
			CPoint(markX + sw, base + shaft),
			CPoint(markX + aw, base + shaft)
		};
		memDC.Polygon(pts, 7);
	}
	memDC.SelectObject(pOldBrush);
	memDC.SelectObject(pOldPen);
}

// ========== DrawSectionGridAndTimeLabels ==========

void CIndicatorChart::DrawSectionGridAndTimeLabels(CDC& memDC, const TimelineDrawContext& ctx, int chartTop, int chartHeight, bool drawTimeLabels)
{
	const auto& timelinePoint = *ctx.timelinePoint;
	CPen pGrid(PS_DOT, 1, COLOR_GRAY_GRID);
	CPen* pOldPen = memDC.SelectObject(&pGrid);
	memDC.MoveTo(0, chartTop);
	memDC.LineTo(ctx.chartWidth, chartTop);
	memDC.MoveTo(0, chartTop + chartHeight);
	memDC.LineTo(ctx.chartWidth, chartTop + chartHeight);
	const int totalPts = static_cast<int>(timelinePoint.size());
	if (totalPts > 0)
	{
		// 竖向虚线：柱中心对齐，5/30分钟隔天交替黑色，其余灰色
		DrawDayColoredVLines(memDC, timelinePoint, ctx.chartWidth, ctx.xAxisPoints,
			chartTop, chartHeight, pGrid);
	}
	memDC.SelectObject(pOldPen);
	if (drawTimeLabels && totalPts > 0)
	{
		DrawTimeLabelsAt(memDC, timelinePoint, ctx.chartWidth,
			chartTop + chartHeight + g_data.RDPI(2), ctx.xAxisPoints, ctx.xAxisLabelCount);
	}
}

// ========== DrawDifExtremeMark ==========
// 在DIF线极值点（最高/最低）对应的X位置绘制实心三角（MACD图贴上下边界）
// 最高点倒三角，最低点正三角

void CIndicatorChart::DrawDifExtremeMark(CDC& memDC, int markX, int markY, bool isHigh)
{
	// 实现在文件内匿名命名空间 DrawDifMark（与DrawMacdDIFExtremeMarks共用）
	DrawDifMark(memDC, markX, markY, isHigh);
}

// ========== DrawTimeLabels ==========
// 不依附任何指标区域——KDJ区域隐藏（MACD扩展）时标签仍然绘制在图表底部
// 隔天标签变色逻辑在 DrawTimeLabelsAt（两处标签绘制路径共用）

void CIndicatorChart::DrawTimeLabels(CDC& memDC, const TimelineDrawContext& ctx)
{
	if (!ctx.timelinePoint || ctx.timelinePoint->empty())
		return;
	DrawTimeLabelsAt(memDC, *ctx.timelinePoint, ctx.chartWidth, ctx.positionY, ctx.xAxisPoints, ctx.xAxisLabelCount);
}

void CIndicatorChart::DrawTimeLabelsAt(CDC& memDC, const std::vector<STOCK::TimelinePoint>& timelinePoint,
	int xAxisWidth, int labelY, int xAxisPts /* = 0 */, int labelCount /* = 7 */)
{
	const int totalPts = static_cast<int>(timelinePoint.size());
	if (labelCount < 1)
		labelCount = 1;
	// 标签X坐标对齐柱中心（与K线/鼠标十字线/竖线一致）
	const int slots = (xAxisPts > 0) ? xAxisPts : totalPts;
	// 隔天标签交替变色（仅5/30分钟K线模式生效）：绝对天数奇偶决定颜色，最新交易日为蓝
	const DayColorCtx dayCtx = CalcDayColorCtx(timelinePoint);
	const COLORREF crossDayColor = COLOR_BLACK;   // 隔天标签颜色
	for (int i = 0; i < labelCount; i++)
	{
		int idx = (labelCount == 1) ? (totalPts - 1) : totalPts * i / (labelCount - 1);
		if (idx >= totalPts) idx = totalPts - 1;
		int xPos = static_cast<int>(xAxisWidth / static_cast<float>(slots) * (static_cast<float>(idx) + 0.5f));
		int xPosClamp = max(0, xPos);   // 首标签中心可能为负，钳到0
		CString timeLabel(timelinePoint[idx].time.c_str());
		if (timeLabel.GetLength() >= 5) timeLabel = timeLabel.Left(5);
		CSize labelSize = memDC.GetTextExtent(timeLabel);
		int labelX = max(0, min(xPosClamp - labelSize.cx / 2, xAxisWidth - labelSize.cx));
		memDC.SetTextColor(IsBlueDayAt(timelinePoint, idx, dayCtx) ? crossDayColor : COLOR_GRAY_TEXT);
		memDC.TextOut(labelX, labelY, timeLabel);
	}
}

// ========== DrawTimelineKDJSection ==========

void CIndicatorChart::DrawTimelineKDJSection(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover)
{
	const auto& timelinePoint = *ctx.timelinePoint;
	// KDJ序列由 TechnicalIndicatorModel 缓存，此处只读
	static const std::vector<KDJData> emptyKdj;
	const auto& kdjData = ctx.indicatorModel ? ctx.indicatorModel->GetKDJ() : emptyKdj;
	DrawTimelineKDJChart(memDC, 0, ctx.macdChartTop, ctx.chartWidth, ctx.macdChartHeight, timelinePoint, kdjData, ctx.startIndex, ctx.xAxisPoints, &ctx);
	DrawSectionGridAndTimeLabels(memDC, ctx, ctx.macdChartTop, ctx.macdChartHeight, true);
}

// ========== DrawTimelineKDJChart ==========

void CIndicatorChart::DrawTimelineKDJChart(CDC& memDC, int x, int y, int width, int height, const std::vector<STOCK::TimelinePoint>& timelinePoint, const std::vector<KDJData>& kdjData, int startIndex /* = 0 */, int xAxisPoints /* = 0 */, const TimelineDrawContext* modelCtx /* = nullptr */)
{
	if (timelinePoint.empty() || kdjData.empty())
		return;

	// 量程：以J值的可视极值为准，但至少覆盖0~100
	double minVal = 0;
	double maxVal = 100;
	int drawStart = startIndex;
	int drawEnd = startIndex + static_cast<int>(timelinePoint.size());
	if (drawEnd > static_cast<int>(kdjData.size())) drawEnd = static_cast<int>(kdjData.size());
	for (int i = drawStart; i < drawEnd; i++)
	{
		if (!kdjData[i].valid) continue;
		minVal = (std::min)(minVal, kdjData[i].j);
		maxVal = (std::max)(maxVal, kdjData[i].j);
	}
	if (minVal > 0) minVal = 0;
	if (maxVal < 100) maxVal = 100;

	const int padding = g_data.RDPI(4);
	int drawHeight = height - padding * 2;
	if (drawHeight <= 0) return;

	const ValueToYFn valueToY = [&](double val) {
		double ratio = (val - minVal) / (maxVal - minVal);
		return y + padding + static_cast<int>((1.0 - ratio) * drawHeight);
		};

	// 0/100量程边界（虚线）与20/50/80参考线（点线）
	const double borderValues[] = { 0.0, 100.0 };
	DrawRefLines(memDC, x, width, borderValues, 2, valueToY, PS_DASH, COLOR_GRAY_GRID);
	const double refValues[] = { 20.0, 50.0, 80.0 };
	DrawRefLines(memDC, x, width, refValues, 3, valueToY, PS_DOT, COLOR_GRAY_GRID);

	const int xSlots = (xAxisPoints > 0) ? xAxisPoints : static_cast<int>(timelinePoint.size());
	const int totalPts = static_cast<int>(timelinePoint.size());

	// K/D/J三条曲线
	DrawOscillatorSeries(memDC, x, width, xSlots, totalPts, startIndex, kdjData,
		[](const KDJData& d) { return d.k; }, valueToY, COLOR_RED_UP);
	DrawOscillatorSeries(memDC, x, width, xSlots, totalPts, startIndex, kdjData,
		[](const KDJData& d) { return d.d; }, valueToY, RGB(0, 68, 204));
	DrawOscillatorSeries(memDC, x, width, xSlots, totalPts, startIndex, kdjData,
		[](const KDJData& d) { return d.j; }, valueToY, RGB(0, 136, 34));

	// KDJ金叉死叉信号：直接读模型缓存序列
	static const std::vector<MACDCrossSignal> emptyCross2;
	const auto& crossSignals = (modelCtx && modelCtx->indicatorModel)
		? modelCtx->indicatorModel->GetKDJCross() : emptyCross2;

	// 圆点落在K线上，箭头从圆点边缘伸出
	CrossMarkGeom markGeom;
	markGeom.markX = [&](int i) { return OscSlotCenterX(x, width, xSlots, i); };
	markGeom.markY = [&](int i) { return valueToY(kdjData[startIndex + i].k); };
	markGeom.drawArrow = [&](int /*i*/, int markX, int markY, bool isGolden) {
		DrawCrossArrow(memDC, markX, markY, g_data.RDPI(3), isGolden);
		};
	DrawCrossSignalMarks(memDC, crossSignals, startIndex, totalPts, markGeom);
}

// ========== DrawTimelineWRChart ==========

void CIndicatorChart::DrawTimelineWRChart(CDC& memDC, int x, int y, int width, int height, const std::vector<STOCK::TimelinePoint>& timelinePoint, const std::vector<WRData>& wrData, int startIndex /* = 0 */, int xAxisPoints /* = 0 */)
{
	if (timelinePoint.empty() || wrData.empty())
		return;

	// 量程固定0~100
	const double minVal = 0;
	const double maxVal = 100;

	const int padding = g_data.RDPI(4);
	int drawHeight = height - padding * 2;
	if (drawHeight <= 0) return;

	const ValueToYFn valueToY = [&](double val) {
		double ratio = (val - minVal) / (maxVal - minVal);
		return y + padding + static_cast<int>((1.0 - ratio) * drawHeight);
		};

	const double refValues[] = { 20.0, 50.0, 80.0 };
	DrawRefLines(memDC, x, width, refValues, 3, valueToY, PS_DOT, COLOR_GRAY_GRID);

	const int xSlots = (xAxisPoints > 0) ? xAxisPoints : static_cast<int>(timelinePoint.size());
	const int totalPts = static_cast<int>(timelinePoint.size());

	// WR6 / WR14 两条曲线
	DrawOscillatorSeries(memDC, x, width, xSlots, totalPts, startIndex, wrData,
		[](const WRData& d) { return d.wr1; }, valueToY, RGB(0, 68, 204));
	DrawOscillatorSeries(memDC, x, width, xSlots, totalPts, startIndex, wrData,
		[](const WRData& d) { return d.wr2; }, valueToY, RGB(204, 34, 34));
}

// ========== DrawTimelineWRSection ==========

void CIndicatorChart::DrawTimelineWRSection(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover)
{
	const auto& timelinePoint = *ctx.timelinePoint;

	// W&R序列由 TechnicalIndicatorModel 缓存（K线/分时模式在Update时自动选择对应计算）
	static const std::vector<WRData> emptyWr;
	const auto& wrData = ctx.indicatorModel ? ctx.indicatorModel->GetWR() : emptyWr;

	DrawTimelineWRChart(memDC, 0, ctx.macdChartTop, ctx.chartWidth, ctx.macdChartHeight, timelinePoint, wrData, ctx.startIndex, ctx.xAxisPoints);
	DrawSectionGridAndTimeLabels(memDC, ctx, ctx.macdChartTop, ctx.macdChartHeight, true);
}

// ========== DrawTimelineRSIChart ==========

void CIndicatorChart::DrawTimelineRSIChart(CDC& memDC, int x, int y, int width, int height, const std::vector<STOCK::TimelinePoint>& timelinePoint, const std::vector<RSIData>& rsiData, int startIndex /* = 0 */, int xAxisPoints /* = 0 */)
{
	if (timelinePoint.empty() || rsiData.empty())
		return;

	// 量程固定0~100
	const double minVal = 0;
	const double maxVal = 100;

	const int padding = g_data.RDPI(4);
	int drawHeight = height - padding * 2;
	if (drawHeight <= 0) return;

	const ValueToYFn valueToY = [&](double val) {
		double ratio = (val - minVal) / (maxVal - minVal);
		return y + padding + static_cast<int>((1.0 - ratio) * drawHeight);
		};

	const double refValues[] = { 30.0, 50.0, 70.0 };
	DrawRefLines(memDC, x, width, refValues, 3, valueToY, PS_DOT, COLOR_GRAY_GRID);

	const int xSlots = (xAxisPoints > 0) ? xAxisPoints : static_cast<int>(timelinePoint.size());
	const int totalPts = static_cast<int>(timelinePoint.size());

	// RSI6 / RSI14 两条曲线
	DrawOscillatorSeries(memDC, x, width, xSlots, totalPts, startIndex, rsiData,
		[](const RSIData& d) { return d.rsi1; }, valueToY, RGB(0, 68, 204));
	DrawOscillatorSeries(memDC, x, width, xSlots, totalPts, startIndex, rsiData,
		[](const RSIData& d) { return d.rsi2; }, valueToY, RGB(204, 34, 34));
}

// ========== DrawTimelineRSISection ==========

void CIndicatorChart::DrawTimelineRSISection(CDC& memDC, const TimelineDrawContext& ctx, const HoverState& hover)
{
	const auto& timelinePoint = *ctx.timelinePoint;

	// RSI序列由 TechnicalIndicatorModel 缓存（K线/分时模式在Update时自动选择对应计算）
	static const std::vector<RSIData> emptyRsi;
	const auto& rsiData = ctx.indicatorModel ? ctx.indicatorModel->GetRSI() : emptyRsi;

	DrawTimelineRSIChart(memDC, 0, ctx.macdChartTop, ctx.chartWidth, ctx.macdChartHeight, timelinePoint, rsiData, ctx.startIndex, ctx.xAxisPoints);
	DrawSectionGridAndTimeLabels(memDC, ctx, ctx.macdChartTop, ctx.macdChartHeight, true);
}

// ========== 成交量柱的拆分/配色计算（DrawVolumeChart 专用） ==========

namespace
{
	// 可视区间归一化：visibleCount>0 时钳到[startIndex, startIndex+visibleCount)，否则取全部
	void ResolveVisibleRange(int total, int visibleCount, int& startIndex, int& endIndex)
	{
		endIndex = total;
		if (visibleCount > 0)
		{
			endIndex = (std::min)(total, startIndex + visibleCount);
			startIndex = (std::max)(0, (std::min)(startIndex, total - 1));
			if (endIndex <= startIndex)
				endIndex = startIndex + 1;
		}
		else
		{
			startIndex = 0;
		}
	}

	// 单根量柱按主动买卖拆分后的高度（手数比例），netBuy>=0 时红段在上
	struct VolumeSplit
	{
		int buy{ 0 };
		int sell{ 0 };
		int netBuy{ 0 };
	};

	// 从分时成交汇总中算出当前柱的红绿拆分高度
	// 返回false表示该视图模式/该时刻无汇总数据，调用方退回默认涨跌色
	bool CalcVolumeSplitHeights(const std::map<std::string, ::TickSummary>& vecTickSummary,
		UIViewMode curMode, const STOCK::TimelinePoint& item, int barHeight, VolumeSplit& out)
	{
		if (vecTickSummary.empty())
			return false;

		if (curMode == UI_VIEW_TIMELINE)
		{
			// 分时：取前一分钟的买卖占比
			std::string strTime = item.time.substr(0, 5);
			auto it = vecTickSummary.find(CCommon::subtractOneMinuteFast(strTime));
			if (it == vecTickSummary.end())
				return false;
			out.buy = static_cast<int>(barHeight * it->second.BuyRatio());
			out.sell = static_cast<int>(barHeight * it->second.SellRatio());
			out.netBuy = static_cast<int>(it->second.netBuy);
			return true;
		}

		if (curMode == UI_VIEW_MIN5_KLINE || curMode == UI_VIEW_MIN30_KLINE)
		{
			// 只统计与汇总同一天的K线
			if (item.fullTime.find(vecTickSummary.begin()->second.tradeDate) != 0)
				return false;
			int interval = (curMode == UI_VIEW_MIN5_KLINE) ? 5 : 30;
			auto itFind = vecTickSummary.find(item.time.substr(0, 5));
			if (itFind != vecTickSummary.end())
			{
				STOCK::TickSummary sumTick{};
				auto it = itFind;
				// 关键：向前跳一步，跳过K线结束时刻本身(09:35)
				if (it != vecTickSummary.begin())
				{
					--it;
					for (int i = 0; i < interval; ++i)
					{
						sumTick.buy += it->second.buy;
						sumTick.sell += it->second.sell;
						if (it == vecTickSummary.begin())
							break;
						--it;
					}
				}
				out.netBuy = static_cast<int>(sumTick.buy - sumTick.sell);
				out.buy = static_cast<int>(barHeight * sumTick.BuyRatio());
				out.sell = static_cast<int>(barHeight * sumTick.SellRatio());
			}
			// 日期匹配即按拆分柱绘制；无该时刻明细时高度为0（柱体全绿）
			return true;
		}
		return false;
	}

	// 绘制红绿分层柱：netBuy>=0 红段在上，否则绿段在上
	void DrawSplitVolumeBar(CDC& memDC, const VolumeSplit& split,
		int barX, int barY, int barWidth, int chartBottom)
	{
		if (split.netBuy >= 0)
		{
			CBrush brush(COLOR_RED_UP);
			memDC.FillRect(CRect(barX, barY, barX + barWidth, chartBottom - split.sell), &brush);
			CBrush brush1(COLOR_GREEN_DOWN);
			memDC.FillRect(CRect(barX, barY + split.buy, barX + barWidth, chartBottom), &brush1);
		}
		else
		{
			CBrush brush(COLOR_GREEN_DOWN);
			memDC.FillRect(CRect(barX, barY, barX + barWidth, chartBottom - split.buy), &brush);
			CBrush brush1(COLOR_RED_UP);
			memDC.FillRect(CRect(barX, barY + split.sell, barX + barWidth, chartBottom), &brush1);
		}
	}

	// 默认柱色：K线模式用收盘价vs开盘价（与K线柱颜色一致），分时模式用vs前一分钟价格
	COLORREF CalcDefaultVolumeColor(const std::vector<STOCK::TimelinePoint>& timelinePoint, int i)
	{
		const auto& item = timelinePoint[i];
		if (item.openPrice > 0)
			return (item.price >= item.openPrice) ? COLOR_RED_UP : COLOR_GREEN_DOWN;
		if (i > 0 && item.price >= timelinePoint[i - 1].price)
			return COLOR_RED_UP;
		return COLOR_GREEN_DOWN;
	}
}

// ========== DrawVolumeChart ==========
// 直接按原始成交量线性缩放绘制（最大成交量对应图表满高），不做任何非线性变换
// 拆分柱高度/默认涨跌色的计算已下沉到匿名命名空间

void CIndicatorChart::DrawVolumeChart(CDC& memDC, int x, int y, int width, int height,
	const std::vector<STOCK::TimelinePoint>& timelinePoint,
	const STOCK::StockInfo* stockInfo,
	int startIndex /* = 0 */, int visibleCount /* = -1 */, int xAxisPoints /* = 0 */)
{
	if (timelinePoint.empty())
		return;

	int endIdx = 0;
	ResolveVisibleRange(static_cast<int>(timelinePoint.size()), visibleCount, startIndex, endIdx);

	STOCK::Volume maxVolume = 0;
	for (int i = startIndex; i < endIdx; i++)
	{
		if (timelinePoint[i].volume > maxVolume)
			maxVolume = timelinePoint[i].volume;
	}
	if (maxVolume == 0)
		return;

	// 分时成交量汇总（主动买入/主动卖出明细），按当前视图模式选择拆分算法
	auto curMode = g_data.GetCurrentViewMode();
	std::map<std::string, ::TickSummary> vecTickSummary;
	if (stockInfo != nullptr)
	{
		auto strDate = CCommon::get_stock_trade_date();
		vecTickSummary = g_data.GetDbManager().LoadTickSummary(stockInfo->code, strDate);
	}

	const int xSlots = (xAxisPoints > 0) ? xAxisPoints : static_cast<int>(timelinePoint.size());
	const int fixedGap = 1;
	int slotWidth = xSlots > 0 ? width / xSlots : 1;
	int barWidth = max(2, slotWidth - fixedGap);
	int halfSlot = slotWidth / 2;

	for (int i = startIndex; i < endIdx; i++)
	{
		const auto& item = timelinePoint[i];
		int barX = x + static_cast<int>(width / static_cast<float>(xSlots) * i) + halfSlot - barWidth / 2;
		float ratio = static_cast<float>(item.volume) / maxVolume;
		int barHeight = max(static_cast<int>(ratio * height), 1);
		int barY = y + height - barHeight;

		// TODO : 这里的涨跌颜色判断逻辑可能需要根据实际需求调整，
		// 分时模式下柱子的颜色分成两部分，从vecTickSummary取当前时间下主动买入和主动卖出的成交量，主动买入为红色，主动卖出为绿色，
		// 可以直接将高度按比例分配给红色和绿色两部分，比例大的绘制在上方，比例小的绘制在下方，形成一个红绿分层的柱子。
		// K线模式下使用开盘价和收盘价判断涨跌
		VolumeSplit split;
		if (CalcVolumeSplitHeights(vecTickSummary, curMode, item, barHeight, split))
		{
			DrawSplitVolumeBar(memDC, split, barX, barY, barWidth, y + height);
		}
		else
		{
			CBrush brush(CalcDefaultVolumeColor(timelinePoint, i));
			memDC.FillRect(CRect(barX, barY, barX + barWidth, y + height), &brush);
		}
	}
}

// ========== DrawTimelineKDJChart ==========