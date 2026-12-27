#include "pch.h"
#include "StockHttpFetcher.h"
#include "Common.h"
#include "Stock.h"
#include "NetFetch.h"
#include <afxinet.h>
#include "utilities/yyjson/yyjson.h"
#include "utilities/JsonHelper.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

// HTTP 获取器专用 User-Agent
constexpr auto WEB_USERAGENT = _T("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/135.0.0.0 Safari/537.36 Edg/135.0.0.0");

CStockHttpFetcher g_http_fetcher;

// ===== 内部辅助函数 =====

static double generateRandomDouble()
{
	srand(time(nullptr)); // 设置随机种子
	double random = (double)rand() / RAND_MAX;
	return random;
}

static double GetJsonDoubleValue(yyjson_val* val)
{
	if (val == nullptr) return 0.0;
	if (yyjson_is_real(val)) return yyjson_get_real(val);
	if (yyjson_is_sint(val)) return static_cast<double>(yyjson_get_sint(val));
	if (yyjson_is_uint(val)) return static_cast<double>(yyjson_get_uint(val));
	if (yyjson_is_str(val))
	{
		try
		{
			return std::stod(yyjson_get_str(val));
		}
		catch (...)
		{
			return 0.0;
		}
	}
	return 0.0;
}

static bool TryParseDouble(const std::string& value, double& result)
{
	try
	{
		result = std::stod(value);
		return true;
	}
	catch (...)
	{
		result = 0.0;
		return false;
	}
}

// ===== 实现 =====
bool CStockHttpFetcher::FetchRealtimeHtml(const std::vector<std::wstring>& allCodes,
	std::vector<std::wstring>& outCodes, std::string& outResp)
{
	outCodes.clear();
	outCodes = allCodes;

	if (outCodes.empty())
		return false;

	std::wstring url{ L"https://hq.sinajs.cn/?" };
	std::vector<std::wstring> params;
	params.push_back(L"_=" + std::to_wstring(generateRandomDouble()));
	params.push_back(L"list=" + CCommon::vectorJoinString(outCodes, L","));
	url += CCommon::vectorJoinString(params, L"&");

	CString strHeaders = _T("Referer: https://finance.sina.com.cn");
	return CCommon::GetURL(url, outResp, false, WEB_USERAGENT, strHeaders, strHeaders.GetLength());
}

bool CStockHttpFetcher::FetchTimeline(const std::wstring& code, std::string& outResp)
{
	std::wstring url{ L"https://cn.finance.sina.com.cn/minline/getMinlineData?" };
	std::vector<std::wstring> params;
	params.push_back(L"symbol=" + code);
	params.push_back(L"version=7.11.0");
	params.push_back(L"dpc=1");

	SYSTEMTIME st;
	GetLocalTime(&st);
	wchar_t dateBuf[20];
	swprintf_s(dateBuf, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
	params.push_back(L"date=" + std::wstring(dateBuf));

	url += CCommon::vectorJoinString(params, L"&");

	std::wstring strHeaders{ L"Referer: https://finance.sina.com.cn/realstock/company/" };
	strHeaders += code;
	strHeaders += L"/nc.shtml";
	CString headers = strHeaders.c_str();

	return CCommon::GetURL(url, outResp, false, WEB_USERAGENT, headers, headers.GetLength());
}

bool CStockHttpFetcher::FetchDayKLine(const std::wstring& code, int days, std::string& outResp)
{
	std::wstring url{ L"https://money.finance.sina.com.cn/quotes_service/api/json_v2.php/CN_MarketData.getKLineData?" };
	std::vector<std::wstring> params;
	params.push_back(L"symbol=" + code);
	params.push_back(L"scale=240");
	params.push_back(L"ma=no");
	params.push_back(L"datalen=" + std::to_wstring(days));
	url += CCommon::vectorJoinString(params, L"&");

	CString strHeaders = _T("Referer: http://finance.sina.com.cn");
	return CCommon::GetURL(url, outResp, false, WEB_USERAGENT, strHeaders, strHeaders.GetLength());
}

bool CStockHttpFetcher::FetchMin5KLine(const std::wstring& code, int datalen, std::string& outResp)
{
	std::wstring url{ L"https://money.finance.sina.com.cn/quotes_service/api/json_v2.php/CN_MarketData.getKLineData?" };
	std::vector<std::wstring> params;
	params.push_back(L"symbol=" + code);
	params.push_back(L"scale=5");
	params.push_back(L"ma=no");
	params.push_back(L"datalen=" + std::to_wstring(datalen));
	url += CCommon::vectorJoinString(params, L"&");

	CString strHeaders = _T("Referer: http://finance.sina.com.cn");
	return CCommon::GetURL(url, outResp, false, WEB_USERAGENT, strHeaders, strHeaders.GetLength());
}

bool CStockHttpFetcher::FetchMin30KLine(const std::wstring& code, int datalen, std::string& outResp)
{
	std::wstring url{ L"https://money.finance.sina.com.cn/quotes_service/api/json_v2.php/CN_MarketData.getKLineData?" };
	std::vector<std::wstring> params;
	params.push_back(L"symbol=" + code);
	params.push_back(L"scale=30");
	params.push_back(L"ma=no");
	params.push_back(L"datalen=" + std::to_wstring(datalen));
	url += CCommon::vectorJoinString(params, L"&");

	CString strHeaders = _T("Referer: http://finance.sina.com.cn");
	return CCommon::GetURL(url, outResp, false, WEB_USERAGENT, strHeaders, strHeaders.GetLength());
}

bool CStockHttpFetcher::FetchFundIOPV(const std::wstring& stock_id, std::string& outResp)
{
	// 仅对ETF基金代码获取IOPV
	if (!CCommon::IsFundCode(stock_id))
		return false;

	// 提取纯数字代码（sh513770 -> 513770）
	std::wstring pureCode = stock_id;
	if (pureCode.size() >= 8 && iswalpha(pureCode[0]) && iswalpha(pureCode[1]))
		pureCode = pureCode.substr(2);

	std::wstring url;
	CString strHeaders;

	if (stock_id.find(L"sh") != 0)
		return false;

	// 上交所ETF：yunhq.sse.com.cn接口，含真实IOPV
	time_t now = time(nullptr);
	url = L"https://yunhq.sse.com.cn:32042/v1/sh1/snap/" + pureCode
		+ L"?callback=jQuery&select=name,last,chg_rate,change,open,prev_close,high,low,volume,amount,iopv&_="
		+ std::to_wstring(now);
	strHeaders = _T("Referer: https://etf.sse.com.cn");

	return CCommon::GetURL(url, outResp, false, WEB_USERAGENT, strHeaders, strHeaders.GetLength());
}

bool CStockHttpFetcher::FetchChipKLines(const std::wstring& stock_id, STOCK::Volume circulatingAShares,
	std::vector<STOCK::ChipKLinePoint>& outKlines)
{
	outKlines.clear();

	std::vector<STOCK::ChipKLinePoint> klines;

	// 用新浪日K线接口，换手率按流通股本计算
	if (klines.empty())
	{
		try
		{
			std::wstring url{ L"https://money.finance.sina.com.cn/quotes_service/api/json_v2.php/CN_MarketData.getKLineData?" };
			std::vector<std::wstring> params;
			params.push_back(L"symbol=" + stock_id);
			params.push_back(L"scale=240");
			params.push_back(L"ma=no");
			params.push_back(L"datalen=750");
			url += CCommon::vectorJoinString(params, L"&");

			CString strHeaders = _T("Referer: http://finance.sina.com.cn");
			std::string response;
			if (CCommon::GetURL(url, response, true, WEB_USERAGENT, strHeaders, strHeaders.GetLength()) && !response.empty())
			{
				yyjson_doc* doc = yyjson_read(response.c_str(), response.size(), 0);
				if (doc != nullptr)
				{
					yyjson_val* root = yyjson_doc_get_root(doc);
					if (root != nullptr && yyjson_is_arr(root))
					{
						auto getDouble = [](yyjson_val* obj, const char* key) -> double {
							yyjson_val* val = yyjson_obj_get(obj, key);
							if (val == nullptr) return 0.0;
							if (yyjson_is_real(val)) return yyjson_get_real(val);
							if (yyjson_is_int(val)) return static_cast<double>(yyjson_get_int(val));
							if (yyjson_is_str(val)) return atof(yyjson_get_str(val));
							return 0.0;
							};

						yyjson_val* item;
						yyjson_arr_iter iter;
						yyjson_arr_iter_init(root, &iter);
						while ((item = yyjson_arr_iter_next(&iter)))
						{
							if (item == nullptr || !yyjson_is_obj(item))
								continue;

							STOCK::ChipKLinePoint point;
							point.date = utilities::JsonHelper::GetJsonString(item, "day");
							point.open = getDouble(item, "open");
							point.high = getDouble(item, "high");
							point.low = getDouble(item, "low");
							point.close = getDouble(item, "close");
							point.volume = static_cast<STOCK::Volume>(getDouble(item, "volume"));

							// 换手率 = 成交量(股) / 流通股本(股) * 100%
							if (circulatingAShares > 0 && point.volume > 0)
								point.turnoverRate = static_cast<double>(point.volume) / circulatingAShares * 100.0;

							if (point.high > 0 && point.low > 0 && point.volume > 0)
								klines.push_back(point);
						}
					}
					yyjson_doc_free(doc);
				}
			}
		}
		catch (CInternetException* e)
		{
			e->Delete();
		}
		catch (...)
		{
		}
	}

	if (klines.empty())
		return false;

	outKlines = std::move(klines);
	return true;
}

// ===== 新浪成交明细（HTML 表格）=====
// 页面：https://vip.stock.finance.sina.com.cn/quotes_service/view/vMS_tradedetail.php?symbol=sh513060&date=YYYY-MM-DD&page=N
// 解析要点（均为实测踩过的坑）：
//  1) 表头与数据行同为 7 列且 <th>/<td> 混排，不能数 <td> 个数；
//     唯一可靠的判别是首列内容形如 HH:MM:SS。页面还有「最近访问股」等空表，必须先锚定 datatbl 再扫 <tr>。
//  2) 跨页边界同一笔成交会重复，且两页的「性质」标签不同（中性盘/卖盘），
//     去重键只能用 时间+价+量+额，绝不能带方向，否则成交量会被重复累加。
//  3) 方向不要按中文文本判（页面是 gb2312），按 <h5>买盘 / <h6>卖盘 / <h1>中性盘 标签判，与编码无关。
//  4) 成交量单位是「手」，成交额带千分位逗号，需要去掉。
struct SinaTickRow
{
	std::string time;      // HH:MM:SS
	double price{ 0.0 };   // 成交价（元）
	long long vol{ 0 };    // 成交量（手）
	double amount{ 0.0 };  // 成交额（元）
	int dir{ 0 };          // 1=买盘(外盘) -1=卖盘(内盘) 0=中性
};

namespace
{
	inline bool SinaIsBlank(char c)
	{
		return c == ' ' || c == '\t' || c == '\r' || c == '\n';
	}

	inline std::string SinaTrim(const std::string& s)
	{
		std::string::size_type b = 0, e = s.size();
		while (b < e && SinaIsBlank(s[b])) ++b;
		while (e > b && SinaIsBlank(s[e - 1])) --e;
		return s.substr(b, e - b);
	}

	// 去掉所有 <...> 标签并 Trim（"<h6>卖盘</h6>" → "卖盘"）
	inline std::string SinaStripTags(const std::string& s)
	{
		std::string r;
		r.reserve(s.size());
		bool inTag = false;
		for (std::string::size_type i = 0; i < s.size(); ++i)
		{
			char c = s[i];
			if (c == '<') { inTag = true; continue; }
			if (c == '>') { inTag = false; continue; }
			if (!inTag) r.push_back(c);
		}
		return SinaTrim(r);
	}

	// 定位 <td / <th，紧跟 '>' 或空白，避免误命中 <thead>
	inline std::string::size_type SinaFindCellOpen(const std::string& html, std::string::size_type from, bool& isTh)
	{
		std::string::size_type pTd = html.find("<td", from);
		std::string::size_type pTh = html.find("<th", from);
		while (pTh != std::string::npos && pTh + 3 < html.size()
			&& !(html[pTh + 3] == '>' || SinaIsBlank(html[pTh + 3])))
			pTh = html.find("<th", pTh + 3);
		if (pTd == std::string::npos && pTh == std::string::npos) return std::string::npos;
		if (pTd == std::string::npos) { isTh = true;  return pTh; }
		if (pTh == std::string::npos) { isTh = false; return pTd; }
		isTh = (pTh < pTd);
		return isTh ? pTh : pTd;
	}

	// 去掉千分位逗号 / "--"
	inline std::string SinaCleanNum(const std::string& s)
	{
		std::string r;
		r.reserve(s.size());
		for (std::string::size_type i = 0; i < s.size(); ++i)
		{
			if (s[i] != ',') r.push_back(s[i]);
		}
		if (r == "--" || r == "-" || r.empty()) r = "0";
		return r;
	}

	inline bool SinaIsTime(const std::string& s)
	{
		if (s.size() != 8) return false;
		if (s[2] != ':' || s[5] != ':') return false;
		for (int i = 0; i < 8; ++i)
		{
			if (i != 2 && i != 5 && (s[i] < '0' || s[i] > '9')) return false;
		}
		return true;
	}

	// 方向判定：按页面自身的 <hN> 标签，与编码无关
	//   <h5>买盘</h5> → 1（外盘）；<h6>卖盘</h6> → -1（内盘）；<h1>中性盘</h1> → 0
	//   09:25:01 集合竞价行的性质是 "--"，同样归 0
	inline int SinaDetectDir(const std::string& rawCell)
	{
		std::string::size_type h5 = rawCell.find("<h5");
		std::string::size_type h6 = rawCell.find("<h6");
		std::string::size_type h1 = rawCell.find("<h1");
		if (h5 != std::string::npos && (h6 == std::string::npos || h5 < h6)) return 1;
		if (h6 != std::string::npos && (h5 == std::string::npos || h6 < h5)) return -1;
		if (h1 != std::string::npos) return 0;
		return 0;
	}
}

// 解析一页成交明细 HTML，解析结果追加到 out（页面顺序 = 时间降序）
static bool ParseSinaTradeDetailHtml(const std::string& html, std::vector<SinaTickRow>& out,
	std::string* firstRowLog)
{
	size_t before = out.size();

	// 1. 锚定 datatbl 表格（页面上还有「最近访问股」等其它表格）
	std::string::size_type begin = 0, end = html.size();
	std::string::size_type anchor = html.find("id=\"datatbl\"");
	if (anchor == std::string::npos)
		anchor = html.find("class=\"datatbl\"");
	if (anchor != std::string::npos)
	{
		std::string::size_type tEnd = html.find("</table>", anchor);
		begin = anchor;
		if (tEnd != std::string::npos) end = tEnd;
	}

	// 2. 逐 <tr> 逐 <td>/<th>
	std::string::size_type pos = begin;
	while (true)
	{
		std::string::size_type trOpen = html.find("<tr", pos);
		if (trOpen == std::string::npos || trOpen >= end) break;
		std::string::size_type trClose = html.find("</tr>", trOpen);
		if (trClose == std::string::npos || trClose > end) break;

		std::vector<std::string> cells;     // 已去标签的文本
		std::string lastRaw;                // 最后一个单元格原始 HTML（判性质用）
		std::string::size_type c = trOpen;
		while (true)
		{
			bool isTh = false;
			std::string::size_type open = SinaFindCellOpen(html, c, isTh);
			if (open == std::string::npos || open >= trClose) break;
			std::string::size_type gt = html.find('>', open);
			if (gt == std::string::npos || gt >= trClose) break;
			std::string::size_type close = html.find(isTh ? "</th" : "</td", gt);
			if (close == std::string::npos || close > trClose) break;
			lastRaw = html.substr(gt + 1, close - gt - 1);
			cells.push_back(SinaStripTags(lastRaw));
			c = close + 3;
		}
		pos = trClose + 5;

		if (cells.size() < 7) continue;               // 表头另一段 / 异常行
		if (!SinaIsTime(cells[0])) continue;          // 剔除 thead 与空行

		SinaTickRow row;
		row.time = cells[0];
		row.price = atof(SinaCleanNum(cells[1]).c_str());
		row.vol = atoll(SinaCleanNum(cells[4]).c_str());
		row.amount = atof(SinaCleanNum(cells[5]).c_str());
		row.dir = SinaDetectDir(lastRaw);
		if (row.price <= 0.0 || row.vol <= 0)
			continue;                                 // 占位行（15:00:01 等）量为 0，直接丢弃
		out.push_back(row);

		if (firstRowLog != nullptr && firstRowLog->empty())
		{
			std::string logText = "新浪分笔首行:[" + row.time + "] 价=" + std::to_string(row.price)
				+ " 量=" + std::to_string(row.vol) + " 额=" + std::to_string((long long)row.amount)
				+ " 方向=" + (row.dir > 0 ? "买" : (row.dir < 0 ? "卖" : "中性"))
				+ " 列数=" + std::to_string(cells.size());
			*firstRowLog = logText;
			CCommon::WriteLog(logText.c_str());
		}
	}

	return out.size() > before;
}

bool CStockHttpFetcher::FetchTransactionsFromSina(const std::wstring& stock_id, const std::string& tradeDate,
	int startPage, int maxPages, std::vector<STOCK::Transaction>& outTicks, int& outLastPage, bool& outPage1Newest)
{
	outTicks.clear();
	outLastPage = -1;
	outPage1Newest = true;
	if (maxPages <= 0)
		maxPages = 1;

	std::vector<SinaTickRow> rows;
	std::string firstRowLog;
	bool pageOrderDetermined = false;

	for (int page = startPage; page < startPage + maxPages; ++page)
	{
		if (CNetFetch::IsAbort())
			break;

		std::wstring url{ L"https://vip.stock.finance.sina.com.cn/quotes_service/view/vMS_tradedetail.php?symbol=" };
		url += stock_id;
		url += L"&date=" + CCommon::StrToUnicode(tradeDate.c_str());
		url += L"&page=" + std::to_wstring(page);

		CString strHeaders = _T("Referer: http://vip.stock.finance.sina.com.cn");
		std::string response;
		if (!CCommon::GetURL(url, response, false, WEB_USERAGENT, strHeaders, strHeaders.GetLength()))
		{
			if (!CNetFetch::IsAbort())
			{
				std::string logText = "新浪分笔请求失败: " + CCommon::UnicodeToStr(url.c_str(), true);
				CCommon::WriteLog(logText.c_str());
			}
			break;
		}

		std::vector<SinaTickRow> pageRows;
		if (!ParseSinaTradeDetailHtml(response, pageRows, &firstRowLog))
			break;      // 该页已无数据：当日数据抓完

		if (!pageOrderDetermined)
		{
			// 页面按时间降序渲染：首行时间晚于末行 → page 越小越新
			outPage1Newest = (pageRows.front().time > pageRows.back().time);
			pageOrderDetermined = true;
		}

		rows.insert(rows.end(), pageRows.begin(), pageRows.end());
		outLastPage = page;
	}

	if (rows.empty())
		return false;

	// 去重：键只能是 时间+价+量+额（跨页边界同一笔的「性质」标签不一致，带上方向会漏去重）
	std::vector<SinaTickRow> uniq;
	uniq.reserve(rows.size());
	{
		std::set<std::string> seen;
		for (const auto& row : rows)
		{
			char key[128];
			snprintf(key, sizeof(key), "%s|%.3f|%lld|%.0f",
				row.time.c_str(), row.price, row.vol, row.amount);
			if (seen.insert(key).second)
				uniq.push_back(row);
		}
	}

	// 统一按时间升序（增量追加依赖升序）
	std::stable_sort(uniq.begin(), uniq.end(),
		[](const SinaTickRow& a, const SinaTickRow& b) { return a.time < b.time; });

	outTicks.reserve(uniq.size());
	for (const auto& row : uniq)
	{
		STOCK::Transaction tick;
		tick.timeKey = row.time;
		tick.price = row.price;
		tick.vol = static_cast<STOCK::Volume>(row.vol);
		// 入库口径：1=主动买 / 0=主动卖 / 2=中性
		tick.buyOrSell = (row.dir > 0) ? 1 : ((row.dir < 0) ? 0 : 2);
		outTicks.push_back(std::move(tick));
	}
	return true;
}

bool CStockHttpFetcher::FetchTransactions(const std::wstring& stock_id,
	std::vector<STOCK::Transaction>& outTicks)
{
	outTicks.clear();

	const std::string today = CCommon::get_stock_trade_date();
	SinaTickPage& state = m_sina_tick_pages[stock_id];
	if (state.date != today)
	{
		state.date = today;
		state.lastPage = 0;
		state.page1Newest = true;
	}

	bool firstToday = (state.lastPage == 0);
	int startPage = 1;
	int maxPages = 60;   // 当日首次：从头回补当日全部页
	if (!firstToday)
	{
		// 增量：第1页最新时抓前两页，否则抓最后两页
		startPage = state.page1Newest ? 1 : state.lastPage;
		maxPages = 2;
	}

	int lastPage = -1;
	bool page1Newest = state.page1Newest;
	std::vector<STOCK::Transaction> ticks;
	if (!FetchTransactionsFromSina(stock_id, today, startPage, maxPages, ticks, lastPage, page1Newest))
		return false;

	if (firstToday)
	{
		state.page1Newest = page1Newest;
		state.lastPage = (lastPage > 0) ? lastPage : 1;
		std::string logText = "新浪分笔回补完成: " + CCommon::UnicodeToStr(stock_id.c_str(), true)
			+ " 页数=" + std::to_string(state.lastPage)
			+ " 笔数=" + std::to_string(ticks.size())
			+ " 第1页最新=" + (page1Newest ? "是" : "否");
		CCommon::WriteLog(logText.c_str());
	}
	else if (!state.page1Newest && lastPage > state.lastPage)
	{
		state.lastPage = lastPage;   // 末页前移（新成交追加）
	}

	outTicks = std::move(ticks);
	return true;
}
