#include "pch.h"
#include "StockDef.h"
#include "SignalAnalyzer.h"
#include <iomanip>
#include <cmath>
#include "Common.h"
#include <DataManager.h>
#include <Stock.h>
#include "utilities/yyjson/yyjson.h"
#include "utilities/Common.h"
#include "utilities/JsonHelper.h"

// 美股数据长度
constexpr auto _DATA_LEN_MG = 36;
// 上证A股 & 指数数据长度
constexpr auto _DATA_LEN_SH = 34;
// 深证A股 & 指数数据长度
constexpr auto _DATA_LEN_SZ = 33;
// 北证A股 & 指数数据长度
constexpr auto _DATA_LEN_BJ = 39;
// 港股数据长度
constexpr auto _DATA_LEN_HK = 25;
// 国内期货数据长度
constexpr auto _DATA_LEN_NF = 16;
// 海外期货数据长度
constexpr auto _DATA_LEN_HF = 14;

using namespace STOCK;

// 前向声明（实现在文件后面）
static Volume GetJsonVolume(yyjson_val* obj, const char* key);
static Price GetJsonPrice(yyjson_val* obj, const char* key);

void STOCK::StockMarket::LoadRealtimeDataByJson(std::string json, const std::vector<std::wstring>& codes)
{
	// 只清空本次要更新的非A股代码，避免覆盖A股通过腾讯API已获取的数据
	ClearRealtimeData(codes);

	if (json == "")
	{
		CCommon::WriteLog("Response is EMPTY!", g_data.m_log_path.c_str());
		return;
	}

	std::vector<std::string> lines = CCommon::split(CCommon::removeChar(json, '\n'), ";");
	if (lines.size() < 1)
	{
		CCommon::WriteLog("json is INVALID! lines.size < 1", g_data.m_log_path.c_str());
		return;
	}

	for (std::string line : lines)
	{
		if (line.empty())
		{
			continue;
		}
		line = CCommon::removeChar(CCommon::removeStr(line, "var hq_str_"), '\"');

		std::vector<std::string> item_arr = CCommon::split(line, '=');
		if (item_arr.size() <= 0)
		{
			CCommon::WriteLog("json is INVALID! item_arr.size <= 0", g_data.m_log_path.c_str());
			continue;
		}

		std::wstring key = CCommon::StrToUnicode(item_arr[0].c_str());
		auto stockData = getStock(key);
		stockData->info.code = CCommon::StrToUnicode(item_arr[0].c_str());

		stockData->info.is_ok = item_arr.size() >= 2;

		if (!stockData->info.is_ok)
		{
			CCommon::WriteLog("json is INVALID! stockData->info.is_ok =false", g_data.m_log_path.c_str());
			continue;
		}

		std::string data = item_arr[1];

		std::vector<std::string> data_arr = CCommon::split(data, ",");

		stockData->info.Load(key, data_arr);

		// 记录价格历史用于短期趋势计算
		stockData->AddPriceHistory(stockData->info.currentPrice);

		// 更新五档挂单变化量
		stockData->UpdateOrderPriceAccum();
	}
}

void STOCK::StockData::UpdateVolumeSample()
{
	if (info.innerVolume <= 0 && info.outerVolume <= 0)
	{
		return;
	}
	time_t now;
	time(&now);
	int tradingMinute = CCommon::GetTradingMinute(now);
	if (tradingMinute < 0)
	{
		return;
	}
	if (AddVolumeSample(now, info.innerVolume, info.outerVolume))
	{
		if (ShouldSaveSnapshot(now))
		{
			g_data.SaveInnerOuterSnapshot(info.code, now, info.innerVolume, info.outerVolume);
		}
	}
}

void STOCK::StockData::UpdateOrderPriceAccum()
{
	SaveOrderBookSnapshot();

	std::map<Price, OrderPriceAccum> currentPrices;
	auto updateLevelAccum = [&](const OrderLevel& level, bool isAskSide) {
		if (level.price <= 0)
			return;

		currentPrices[level.price] = { level.volume, 0, isAskSide };
		auto it = orderPriceAccumMap.find(level.price);
		if (it == orderPriceAccumMap.end() || it->second.isAskSide != isAskSide)
		{
			orderPriceAccumMap[level.price] = { level.volume, 0, isAskSide };
			return;
		}

		it->second.deltaVolume = level.volume - it->second.prevVolume;
		it->second.prevVolume = level.volume;
		};

	for (int i = 0; i < StockInfo::MAX_LEVEL; i++)
	{
		updateLevelAccum(info.askLevels[i], true);
		updateLevelAccum(info.bidLevels[i], false);
	}

	// 排队规则档位：内存实时维护"入库最低挂单量"（snapshotMinOrder 向下跟随）
	// 每10秒入库；正常计算全部读内存，不再依赖查询快照表求最小值
	// 行情推送线程不在锁内，需要持锁访问 estimateRuleMap（弹窗线程可能同时增删）
	if (auto stockData = g_data.GetStockData(info.code))
	{
		std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
		for (auto& kv : stockData->estimateRuleMap)
		{
			auto& rule = kv.second;
			const OrderLevel* levels = (rule.tradeType == 1) ? info.askLevels : info.bidLevels;
			for (int i = 0; i < StockInfo::MAX_LEVEL; i++)
			{
				if (levels[i].price > 0)
				{
					long long priceKey = static_cast<long long>(std::llround(levels[i].price * 10000.0));
					if (priceKey == kv.first)
					{
						long long cur = static_cast<long long>(levels[i].volume) / 100;   // 股→手
						if (rule.snapshotMinOrder < 0 || cur < rule.snapshotMinOrder)
							rule.snapshotMinOrder = cur;
						break;
					}
				}
			}
		}
	}

	// 盘口累计成交量已改为从数据库 tick_trade 聚合读取，不再在此处累加

	for (auto it = orderPriceAccumMap.begin(); it != orderPriceAccumMap.end(); )
	{
		if (currentPrices.find(it->first) == currentPrices.end())
			it = orderPriceAccumMap.erase(it);
		else
			++it;
	}
}

// 盘口排队监视数据的持久化调度（只在规则档位上存库）：
//   内存实时维护"入库时挂单量最低值"（UpdateOrderPriceAccum 每tick在 estimateRuleMap 中向下更新），
//   每10秒把最新最低挂单量连同当前累计成交量入库一次（snapshot_time=秒级时间戳）；
//   启动时 LoadEstimateRules 用一条 MIN(order_volume) SQL 恢复内存初值，日常计算全部读内存。
// 非交易时间（含盘前/午休/收盘后/周六日）不处理。
void STOCK::StockData::SaveOrderBookSnapshot()
{
	time_t now;
	time(&now);

	// 非交易时间不做任何盘口快照存档，重置去重时戳使次日开盘立即触发
	if (CCommon::GetTradingMinute(now) < 0)
	{
		lastOrderBookSaveTime = 0;
		return;
	}

	auto stockData = g_data.GetStockData(info.code);
	bool hasRules = false;
	if (stockData)
	{
		// 推送线程未持锁：持锁判断有无规则
		std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
		hasRules = !stockData->estimateRuleMap.empty();
	}
	if (!hasRules)
		return;

	// 无规则时时间点重置，避免规则新增后的首个10秒点误判
	if (now - now % 10 == 0)
		lastOrderBookSaveTime = 0;

	// 每10秒入库一次（秒级×10去重）
	time_t saveTime = now - now % 10;
	if (saveTime <= 0 || saveTime == lastOrderBookSaveTime)
		return;
	lastOrderBookSaveTime = saveTime;

	SaveOrderBookSnapshotWatched(stockData, now);
}

// 将存在排队监视规则的档位行入库（每10秒，秒级时间戳）
// 累计成交量从 tick_trade 聚合（与盘口口径一致，ETF价÷10还原）
void STOCK::StockData::SaveOrderBookSnapshotWatched(
	const std::shared_ptr<STOCK::StockData>& stockData, time_t now)
{
	OrderBookSnapshotRecord record;
	record.snapshotTime = now;

	std::map<double, std::pair<long long, long long>> priceCumVol;
	if (!info.code.empty())
	{
		bool isEtf = info.IsETF();
		auto stats = g_data.GetDbManager().LoadPriceVolumeStats(info.code, CCommon::get_stock_trade_date());
		for (const auto& s : stats)
		{
			double realPrice = isEtf ? (s.price / 10.0) : s.price;
			auto& volPair = priceCumVol[realPrice];
			if (s.buyOrSell == 0)      volPair.first = s.vol;
			else if (s.buyOrSell == 1) volPair.second = s.vol;
		}
	}
	auto addLevel = [&](bool isAsk, int idx, const OrderLevel& level) {
		if (level.price <= 0) return;
		long long priceKey = static_cast<long long>(std::llround(level.price * 10000.0));
		bool isRule = false;
		{
			// 推送线程未持锁：持锁查询规则map（弹窗线程可能同时增删）
			std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
			isRule = stockData->estimateRuleMap.find(priceKey) != stockData->estimateRuleMap.end();
		}
		if (!isRule)
			return;   // 只存规则档位
		OrderBookLevelSnapshot lv;
		lv.isAsk = isAsk;
		lv.levelIndex = idx;
		lv.price = level.price;
		lv.orderVolume = static_cast<long long>(level.volume);
		// 累计成交量：无该价位成交记录也存（挂单量下降本身是有效信息），全0
		auto it = priceCumVol.find(level.price);
		if (it != priceCumVol.end())
		{
			lv.cumActiveBuyVol = it->second.first;
			lv.cumActiveSellVol = it->second.second;
		}
		record.levels.push_back(std::move(lv));
		};
	for (int i = 4; i >= 0; i--) addLevel(true, i, info.askLevels[i]);
	for (int i = 0; i < 5; i++) addLevel(false, i, info.bidLevels[i]);

	if (!record.levels.empty())
		g_data.SaveOrderBookSnapshot(info.code, record);
}

RegResult STOCK::StockData::CalTimeLineTrend()
{
	// 直接使用priceHistory（每次行情更新时塞入的最新价格序列）
	std::lock_guard<std::mutex> lock(PriceHistoryMutex());
	return CSignalAnalyzer::CalcLinearReg(priceHistory, 6, true);
}

bool STOCK::StockData::GetRecentChangePct(int lookback, double& pctChange)
{
	std::lock_guard<std::mutex> lock(PriceHistoryMutex());
	const int n = static_cast<int>(priceHistory.size());
	if (lookback < 2 || n < lookback)
		return false;
	const double first = priceHistory[n - lookback];
	const double last = priceHistory[n - 1];
	if (first <= 0.0)
		return false;
	pctChange = (last - first) / first * 100.0;
	return true;
}

void STOCK::StockMarket::LoadInnerOuterData(std::string data)
{
	if (data.empty())
	{
		return;
	}

	std::vector<std::string> lines = CCommon::split(CCommon::removeChar(data, '\n'), ";");
	for (std::string line : lines)
	{
		if (line.empty()) continue;

		size_t pos = line.find("=\"");
		if (pos == std::string::npos) continue;

		std::string key_str = line.substr(0, pos);
		if (key_str.substr(0, 2) == "v_")
			key_str = key_str.substr(2);

		// 腾讯API港股前缀为 r_hk，需要转回 rt_hk 以匹配 stockData
		if (key_str.find("r_hk") == 0)
			key_str = "rt_hk" + key_str.substr(4);

		std::wstring key = CCommon::StrToUnicode(key_str.c_str());
		auto stockData = getStock(key);
		if (!stockData) continue;

		stockData->info.code = key;

		std::string values = line.substr(pos + 2);
		if (!values.empty() && values.back() == '\"')
			values.pop_back();

		std::vector<std::string> data_arr = CCommon::split(values, "~");
		if (data_arr.size() >= 9 && !data_arr[7].empty() && !data_arr[8].empty())
		{
			Volume innerVolume = convert<Volume>(data_arr[8]) * 100;
			Volume outerVolume = convert<Volume>(data_arr[7]) * 100;
			if (innerVolume > 0 || outerVolume > 0)
			{
				stockData->info.innerVolume = innerVolume;
				stockData->info.outerVolume = outerVolume;
				stockData->UpdateVolumeSample();
			}
		}

		if (data_arr.size() >= 39 && !data_arr[38].empty())
		{
			stockData->info.turnoverRate = { convert<Amount>(data_arr[38]) };
		}

		// A股(SH/SZ/BJ)：从腾讯API数据中提取完整行情，替代新浪API
		// 腾讯A股格式: [0]=市场 [1]=名称 [2]=代码 [3]=现价 [4]=昨收 [5]=今开 [6]=成交量(手)
		//   [7]=外盘(手) [8]=内盘(手) [9]=买一价 [10]=买一量(手) [11]=买二价 [12]=买二量(手) ...
		//   [19]=卖一价 [20]=卖一量(手) [21]=卖二价 [22]=卖二量(手) ...
		//   [30]=时间 [31]=涨跌额 [32]=涨跌幅 [33]=最高 [34]=最低
		//   [36]=成交量(手) [37]=成交额(万) [38]=换手率 [43]=振幅 [44]=涨停 [45]=跌停
		// A股：腾讯API仅补充内外盘和换手率，不覆盖新浪API的价格/五档买卖盘等数据
		// 内外盘和换手率已在上方 LoadInnerOuterData 逻辑中处理
		// 此处仅补充涨停/跌停价和流通股本（新浪API不提供）
		bool isAG = (key.find(kSH) == 0 || key.find(kSZ) == 0 || key.find(kBJ) == 0);
		if (isAG && data_arr.size() >= 35)
		{
			StockInfo& info = stockData->info;

			// 涨停/跌停价 [47]=涨停价 [48]=跌停价
			if (data_arr.size() >= 49)
			{
				stockData->callAuctionData.limitUpPrice = { convert<Price>(data_arr[47]) };
				stockData->callAuctionData.limitDownPrice = { convert<Price>(data_arr[48]) };
			}

			// 流通股本：索引44为流通市值（亿元），流通股本(股) = 流通市值 / 现价 * 1e8
			// 东方财富接口被 WAF 拦截时，用腾讯接口的流通市值作为替代
			if (data_arr.size() > 44 && !data_arr[44].empty() && info.currentPrice > 0)
			{
				double flowMarketValue = atof(data_arr[44].c_str());
				if (flowMarketValue > 0)
				{
					info.circulatingAShares = static_cast<STOCK::Volume>(flowMarketValue / info.currentPrice * 100000000.0);
				}
			}
		}

		// 港股实时行情补充：当新浪API未返回港股数据时，从腾讯API数据中提取
		// 腾讯港股数据格式：r_hk~名称~代码~现价~昨收~今开~成交量~...~涨跌额~涨跌幅~最高~最低~...~成交额~...~换手率~...~振幅
		if (key.find(kHK) == 0 && data_arr.size() >= 37 && stockData->info.currentPrice <= 0)
		{
			StockInfo& info = stockData->info;
			if (!data_arr[1].empty())
				info.displayName = CCommon::StrToUnicode(data_arr[1].c_str());
			info.currentPrice = { convert<Price>(data_arr[3]) };
			info.prevClosePrice = { convert<Price>(data_arr[4]) };
			info.openPrice = { convert<Price>(data_arr[5]) };
			info.volume = { convert<Volume>(data_arr[6]) };
			if (data_arr.size() >= 33)
			{
				info.highPrice = { convert<Price>(data_arr[32]) };
				info.lowPrice = { convert<Price>(data_arr[33]) };
			}
			if (data_arr.size() >= 37)
				info.turnover = { convert<Price>(data_arr[36]) };

			// 记录价格历史用于短期趋势计算
			stockData->AddPriceHistory(info.currentPrice);

			// 计算涨跌显示
			info.UpdateDisplayFields();

			info.is_ok = true;
		}
	}
}

void STOCK::StockMarket::LoadFundIOPVData(const std::wstring& key, const CString& data)
{
	auto stockData = getStock(key);
	if (!stockData) return;

	CStringA dataA(data);
	std::string rawData(dataA.GetString(), dataA.GetLength());

	// 兼容三种格式：
	// 1. 上交所JSONP: jQuery...({"code":"513060","snap":["恒生医疗",0.5220,...,0.5201,...]})
	//    snap[12] = IOPV值, snap[5] = 昨收价
	// 2. 天天基金JSONP: jsonpgz({"gsz":"0.3601","dwjz":"0.3441",...})
	// 3. 腾讯ETF JSON: {"data":{"timeline":[...],"iopv_timeline":[...]}}

	std::string jsonStr;

	// 检查是否是JSONP格式（包含 ( 前缀）
	size_t jsonpStart = rawData.find('(');
	if (jsonpStart != std::string::npos)
	{
		size_t endPos = rawData.rfind(')');
		if (endPos != std::string::npos && endPos > jsonpStart + 1)
			jsonStr = rawData.substr(jsonpStart + 1, endPos - jsonpStart - 1);
	}
	else
	{
		// 直接JSON格式
		jsonStr = rawData;
	}

	if (jsonStr.empty()) return;

	yyjson_doc* doc = yyjson_read(jsonStr.c_str(), jsonStr.size(), 0);
	if (!doc) return;

	yyjson_val* root = yyjson_doc_get_root(doc);
	if (!root || !yyjson_is_obj(root))
	{
		yyjson_doc_free(doc);
		return;
	}

	StockInfo& info = stockData->info;

	// 检查是否有"snap"字段（上交所格式）
	yyjson_val* snapArr = yyjson_obj_get(root, "snap");
	if (snapArr && yyjson_is_arr(snapArr))
	{
		// 上交所格式：snap数组
		// snap[0]=名称, [1]=最新价, [2]=涨跌幅, [3]=涨跌额, [4]=开盘, [5]=昨收, [6]=最高, [7]=最低
		// [8]=成交量, [9]=成交额, [10]=IOPV(如果select中包含iopv)
		size_t snapSize = yyjson_arr_size(snapArr);

		// IOPV在snap数组中的位置取决于select参数
		// select=name,last,chg_rate,change,open,prev_close,high,low,volume,amount,iopv
		// 索引: 0=名称, 1=最新价, 2=涨跌幅, 3=涨跌额, 4=开盘, 5=昨收, 6=最高, 7=最低, 8=成交量, 9=成交额, 10=IOPV
		if (snapSize > 10)
		{
			yyjson_val* iopvVal = yyjson_arr_get(snapArr, 10);
			Price iopvPrice = 0;
			if (iopvVal && yyjson_is_real(iopvVal))
				iopvPrice = yyjson_get_real(iopvVal);
			else if (iopvVal && yyjson_is_int(iopvVal))
				iopvPrice = static_cast<Price>(yyjson_get_int(iopvVal));
			else if (iopvVal && yyjson_is_str(iopvVal))
				iopvPrice = convert<Price>(yyjson_get_str(iopvVal));

			if (iopvPrice > 0)
			{
				info.iopv = iopvPrice;
				info.iopvPremium = info.currentPrice - info.iopv;
				if (info.iopv > 0)
					info.iopvPremiumRate = info.iopvPremium / info.iopv * 100;

				// 昨收价在snap[5]
				yyjson_val* prevCloseVal = yyjson_arr_get(snapArr, 5);
				if (prevCloseVal)
				{
					Price prevClose = 0;
					if (yyjson_is_real(prevCloseVal))
						prevClose = yyjson_get_real(prevCloseVal);
					else if (yyjson_is_int(prevCloseVal))
						prevClose = static_cast<Price>(yyjson_get_int(prevCloseVal));
					if (prevClose > 0)
					{
						info.iopvPrevClose = prevClose;
						info.iopvChange = (info.iopv - info.iopvPrevClose) / info.iopvPrevClose * 100;
					}
				}
			}
		}
	}
	// 检查是否有"data"字段（腾讯格式）
	else
	{
		yyjson_val* dataObj = yyjson_obj_get(root, "data");
		if (dataObj && yyjson_is_obj(dataObj))
		{
			// 腾讯ETF格式：从 iopv_timeline 获取最新IOPV值
			yyjson_val* iopvTimeline = yyjson_obj_get(dataObj, "iopv_timeline");
			if (iopvTimeline && yyjson_is_arr(iopvTimeline))
			{
				size_t count = yyjson_arr_size(iopvTimeline);
				if (count > 0)
				{
					yyjson_val* lastItem = yyjson_arr_get(iopvTimeline, count - 1);
					if (lastItem && yyjson_is_obj(lastItem))
					{
						yyjson_val* iopvVal = yyjson_obj_get(lastItem, "iopv");
						if (!iopvVal)
							iopvVal = yyjson_obj_get(lastItem, "price");

						Price iopvPrice = 0;
						if (iopvVal && yyjson_is_str(iopvVal))
							iopvPrice = convert<Price>(yyjson_get_str(iopvVal));
						else if (iopvVal && yyjson_is_real(iopvVal))
							iopvPrice = yyjson_get_real(iopvVal);
						else if (iopvVal && yyjson_is_int(iopvVal))
							iopvPrice = static_cast<Price>(yyjson_get_int(iopvVal));

						if (iopvPrice > 0)
						{
							info.iopv = iopvPrice;
							info.iopvPremium = info.currentPrice - info.iopv;
							if (info.iopv > 0)
								info.iopvPremiumRate = info.iopvPremium / info.iopv * 100;
						}
					}
				}
			}
		}
		else
		{
			// 天天基金格式：gsz=盘中估算净值, dwjz=昨收净值
			yyjson_val* gszVal = yyjson_obj_get(root, "gsz");
			if (gszVal && yyjson_is_str(gszVal))
			{
				Price iopvVal = convert<Price>(yyjson_get_str(gszVal));
				if (iopvVal > 0)
				{
					info.iopv = iopvVal;
					info.iopvPremium = info.currentPrice - info.iopv;
					if (info.iopv > 0)
						info.iopvPremiumRate = info.iopvPremium / info.iopv * 100;
				}
			}

			yyjson_val* dwjzVal = yyjson_obj_get(root, "dwjz");
			if (dwjzVal && yyjson_is_str(dwjzVal))
			{
				Price prevNav = convert<Price>(yyjson_get_str(dwjzVal));
				if (prevNav > 0)
				{
					info.iopvPrevClose = prevNav;
					if (info.iopv > 0)
						info.iopvChange = (info.iopv - info.iopvPrevClose) / info.iopvPrevClose * 100;
				}
			}
		}
	}

	yyjson_doc_free(doc);
}

void STOCK::StockMarket::LoadCallAuctionData(std::string data)
{
	if (data.empty())
		return;

	std::vector<std::string> lines = CCommon::split(CCommon::removeChar(data, '\n'), ";");
	time_t now;
	time(&now);

	for (std::string line : lines)
	{
		if (line.empty()) continue;

		size_t pos = line.find("=\"");
		if (pos == std::string::npos) continue;

		std::string key_str = line.substr(0, pos);
		if (key_str.substr(0, 2) == "v_")
			key_str = key_str.substr(2);

		// 仅处理A股代码（sh/sz/bj）
		if (key_str.find("sh") != 0 && key_str.find("sz") != 0 && key_str.find("bj") != 0)
			continue;

		std::wstring key = CCommon::StrToUnicode(key_str.c_str());
		auto stockData = getStock(key);
		if (!stockData) continue;

		std::string values = line.substr(pos + 2);
		if (!values.empty() && values.back() == '\"')
			values.pop_back();

		std::vector<std::string> data_arr = CCommon::split(values, "~");
		// 腾讯行情数据至少需要46个字段才能获取涨停/跌停价
		if (data_arr.size() < 46) continue;

		auto& ca = stockData->callAuctionData;

		// 昨收价 [4]
		ca.prevClosePrice = convert<Price>(data_arr[4]);
		// 虚拟撮合价/现价 [3]（集合竞价期间现价即为撮合价）
		ca.matchPrice = convert<Price>(data_arr[3]);
		// 成交量 [36]（单位：手→转换为股）
		ca.matchVolume = convert<Volume>(data_arr[36]) * 100;
		// 涨停价 [44]
		ca.limitUpPrice = convert<Price>(data_arr[44]);
		// 跌停价 [45]
		ca.limitDownPrice = convert<Price>(data_arr[45]);

		// 五档买盘 [9-18]: 买一价[9],买一量[10],买二价[11],买二量[12],...,买五价[17],买五量[18]
		for (int i = 0; i < 5; i++)
		{
			int priceIdx = 9 + i * 2;
			int volIdx = 10 + i * 2;
			if (data_arr.size() > (size_t)volIdx)
			{
				ca.bidLevels[i].price = convert<Price>(data_arr[priceIdx]);
				ca.bidLevels[i].volume = convert<Volume>(data_arr[volIdx]) * 100;
			}
		}

		// 五档卖盘 [19-28]: 卖一价[19],卖一量[20],卖二价[21],卖二量[22],...,卖五价[27],卖五量[28]
		for (int i = 0; i < 5; i++)
		{
			int priceIdx = 19 + i * 2;
			int volIdx = 20 + i * 2;
			if (data_arr.size() > (size_t)volIdx)
			{
				ca.askLevels[i].price = convert<Price>(data_arr[priceIdx]);
				ca.askLevels[i].volume = convert<Volume>(data_arr[volIdx]) * 100;
			}
		}

		// 委买总量 = 五档买量之和
		ca.totalBidVolume = 0;
		for (int i = 0; i < 5; i++)
			ca.totalBidVolume += ca.bidLevels[i].volume;

		// 委卖总量 = 五档卖量之和
		ca.totalAskVolume = 0;
		for (int i = 0; i < 5; i++)
			ca.totalAskVolume += ca.askLevels[i].volume;

		ca.lastUpdateTime = now;
		ca.isValid = (ca.matchPrice > 0);

		// 添加快照
		if (ca.isValid)
		{
			CallAuctionSnapshot snapshot;
			snapshot.timestamp = now;
			snapshot.matchPrice = ca.matchPrice;
			snapshot.matchVolume = ca.matchVolume;
			// 计算新增撮合量
			if (!ca.snapshots.empty())
				snapshot.addVol = ca.matchVolume - ca.snapshots.back().matchVolume;
			else
				snapshot.addVol = ca.matchVolume;
			if (snapshot.addVol < 0) snapshot.addVol = 0;
			snapshot.totalAskVolume = ca.totalAskVolume;
			snapshot.totalBidVolume = ca.totalBidVolume;
			// 未匹配量 = 委总量 - 已撮合量的一半（近似）
			// 更精确：未匹配买 = 委买总量中未成交部分，未匹配卖 = 委卖总量中未成交部分
			// 腾讯API不直接提供未匹配量，用委总量与撮合量的差值估算
			Volume halfMatch = ca.matchVolume / 2;
			snapshot.unmatchBidVol = (ca.totalBidVolume > halfMatch) ? (ca.totalBidVolume - halfMatch) : 0;
			snapshot.unmatchAskVol = (ca.totalAskVolume > halfMatch) ? (ca.totalAskVolume - halfMatch) : 0;
			for (int i = 0; i < 5; i++)
			{
				snapshot.askLevels[i] = ca.askLevels[i].price;
				snapshot.askVolumes[i] = ca.askLevels[i].volume;
				snapshot.bidLevels[i] = ca.bidLevels[i].price;
				snapshot.bidVolumes[i] = ca.bidLevels[i].volume;
			}
			ca.AddSnapshot(snapshot);
		}
	}
}

void STOCK::StockInfo::UpdateDisplayFields()
{
	if (currentPrice > 0 && prevClosePrice > 0)
	{
		CString priceStr = GetPriceStr();
		displayPrice = std::wstring(priceStr.GetString());

		char buff[32];
		float diff = currentPrice - prevClosePrice;
		float change = diff / prevClosePrice * 100;
		if (diff > 0)
			sprintf_s(buff, "(+%g) ", diff);
		else
			sprintf_s(buff, "(%g) ", diff);
		displayFluctuationDiff = CCommon::StrToUnicode(buff);

		sprintf_s(buff, "%.2f%%", std::fabs(change));
		displayFluctuation = CCommon::StrToUnicode(buff);
	}
}

void STOCK::StockInfo::Load(std::wstring key, std::vector<std::string> data_arr)
{
	size_t data_size = static_cast<size_t>(data_arr.size());

	if (key.find(kMG) == 0)
	{
		LoadMG(data_arr, data_size);
	}
	else if (key.find(kSH) == 0)
	{
		LoadSH(data_arr, data_size);
	}
	else if (key.find(kSZ) == 0)
	{
		LoadSZ(data_arr, data_size);
	}
	else if (key.find(kBJ) == 0)
	{
		LoadBJ(data_arr, data_size);
	}
	else if (key.find(kHK) == 0)
	{
		LoadHK(data_arr, data_size);
	}
	else if (key.find(kNF) == 0)
	{
		LoadNF(data_arr, data_size);
	}
	else if (key.find(kHF) == 0)
	{
		LoadHF(data_arr, data_size);
	}

	UpdateDisplayFields();

	// IOPV 溢折率自动计算
	if (iopv > 0)
	{
		iopvPremium = currentPrice - iopv;
		iopvPremiumRate = iopvPremium / iopv * 100;
		if (iopvPrevClose > 0)
			iopvChange = (iopv - iopvPrevClose) / iopvPrevClose * 100;
	}
}

void STOCK::StockInfo::LoadMG(std::vector<std::string> data, size_t size)
{
	if (size < _DATA_LEN_MG)
	{
		return;
	}
	displayName = CCommon::StrToUnicode(data[0].c_str());
	openPrice = { convert<Price>(data[5]) };
	prevClosePrice = { convert<Price>(data[26]) };
	currentPrice = { convert<Price>(data[1]) };
	highPrice = { convert<Price>(data[6]) };
	lowPrice = { convert<Price>(data[7]) };
	volume = { convert<Volume>(data[10]) };
	// turnover = {convert<Price>(data[5])};
}

void STOCK::StockInfo::LoadAG(std::vector<std::string> data, size_t size)
{
	displayName = CCommon::StrToUnicode(data[0].c_str());
	openPrice = { convert<Price>(data[1]) };
	prevClosePrice = { convert<Price>(data[2]) };
	currentPrice = { convert<Price>(data[3]) };
	highPrice = { convert<Price>(data[4]) };
	lowPrice = { convert<Price>(data[5]) };
	volume = { convert<Volume>(data[8]) };
	turnover = { convert<Amount>(data[9]) };

	Price upperLimit = abs(highPrice - prevClosePrice);
	Price lowerLimit = abs(lowPrice - prevClosePrice);

	priceLimit = max(upperLimit, lowerLimit);

	askLevels[4] = { {convert<Price>(data[29])}, {convert<Volume>(data[28])} };
	askLevels[3] = { {convert<Price>(data[27])}, {convert<Volume>(data[26])} };
	askLevels[2] = { {convert<Price>(data[25])}, {convert<Volume>(data[24])} };
	askLevels[1] = { {convert<Price>(data[23])}, {convert<Volume>(data[22])} };
	askLevels[0] = { {convert<Price>(data[21])}, {convert<Volume>(data[20])} };

	bidLevels[0] = { {convert<Price>(data[11])}, {convert<Volume>(data[10])} };
	bidLevels[1] = { {convert<Price>(data[13])}, {convert<Volume>(data[12])} };
	bidLevels[2] = { {convert<Price>(data[15])}, {convert<Volume>(data[14])} };
	bidLevels[3] = { {convert<Price>(data[17])}, {convert<Volume>(data[16])} };
	bidLevels[4] = { {convert<Price>(data[19])}, {convert<Volume>(data[18])} };
}

void STOCK::StockInfo::LoadSH(std::vector<std::string> data, size_t size)
{
	if (size < _DATA_LEN_SH)
	{
		return;
	}
	LoadAG(data, size);
}

void STOCK::StockInfo::LoadSZ(std::vector<std::string> data, size_t size)
{
	if (size < _DATA_LEN_SZ)
	{
		return;
	}
	LoadAG(data, size);
}

void STOCK::StockInfo::LoadBJ(std::vector<std::string> data, size_t size)
{
	if (size < _DATA_LEN_BJ)
	{
		return;
	}
	LoadAG(data, size);
}

void STOCK::StockInfo::LoadHK(std::vector<std::string> data, size_t size)
{
	if (size < _DATA_LEN_HK)
	{
		return;
	}
	displayName = CCommon::StrToUnicode(data[0].c_str());
	openPrice = { convert<Price>(data[2]) };
	prevClosePrice = { convert<Price>(data[3]) };
	currentPrice = { convert<Price>(data[6]) };
	highPrice = { convert<Price>(data[4]) };
	lowPrice = { convert<Price>(data[5]) };
	volume = { convert<Volume>(data[12]) };
	turnover = { convert<Price>(data[11]) };
}

void STOCK::StockInfo::LoadNF(std::vector<std::string> data, size_t size)
{
	if (size < _DATA_LEN_NF)
	{
		return;
	}
	/* 解析格式，与股票略有不同
	var hq_str_V2201="PVC2201,230000,
	8585.00, 8692.00, 8467.00, 8641.00, // params[2,3,4,5] 开，高，低，昨收
	8673.00, 8674.00, // params[6, 7] 买一、卖一价
	8675.00, // 现价 params[8]
	8630.00, // 均价
	8821.00, // 昨日结算价【一般软件的行情涨跌幅按这个价格显示涨跌幅】（后续考虑配置项，设置按收盘价还是结算价显示涨跌幅）
	109, // 买一量
	2, // 卖一量
	289274, // 持仓量
	230643, //总量
	连, // params[8 + 7] 交易所名称 ["连","沪", "郑"]
	PVC,2021-11-26,1,9243.000,8611.000,9243.000,8251.000,9435.000,8108.000,13380.000,8108.000,445.541";
	*/
	displayName = CCommon::StrToUnicode(data[0].c_str());
	openPrice = { convert<Price>(data[2]) };
	highPrice = { convert<Price>(data[3]) };
	lowPrice = { convert<Price>(data[4]) };
	prevClosePrice = { convert<Price>(data[10]) };  // 昨结算
	currentPrice = { convert<Price>(data[8]) };
	volume = { convert<Volume>(data[14]) };
}

void STOCK::StockInfo::LoadHF(std::vector<std::string> data, size_t size)
{
	if (size < _DATA_LEN_HF)
	{
		return;
	}
	// 海外期货格式
	// 0 当前价格
	// '105.306', '',
	//  2  买一价  3 卖一价  4  最高价   5 最低价
	// '105.270', '105.290', '105.540', '102.950',
	//  6 时间   7 昨日结算价  8 开盘价  9 持仓量
	// '15:51:34', '102.410', '103.500', '250168.000',
	// 10 买 11 卖 12 日期      13 名称  14 成交量
	// '5', '2', '2022-05-04', 'WTI纽约原油2206', '28346'
	currentPrice = { convert<Price>(data[0]) };
	highPrice = { convert<Price>(data[4]) };
	lowPrice = { convert<Price>(data[5]) };
	prevClosePrice = { convert<Price>(data[7]) };
	openPrice = { convert<Price>(data[8]) };
	displayName = CCommon::StrToUnicode(data[13].c_str());
	// The overseas futures name field (data[13]) may contain additional information in parentheses,
	// e.g. "伦敦金（现货黄金）". To keep the display name concise and consistent with other formats,
	// we strip any characters after '（', retaining only the main contract name.
	displayName = displayName.substr(0, displayName.find(L"（"));

	if (data.size() >= 15)
		volume = { convert<Volume>(data[14]) };
}

CString StockInfo::GetPriceStr() const
{
	CString priceStr;
	if (IsETF())
	{
		priceStr = CCommon::FormatETFPrice(currentPrice);
	}
	else
		priceStr = CCommon::FormatFloat(currentPrice);
	return priceStr;
}

double StockInfo::GetPriceChange() const
{
	double displayPrice = currentPrice > 0 ? currentPrice : prevClosePrice;
	double diffPercent = prevClosePrice != 0 ? ((displayPrice - prevClosePrice) / prevClosePrice) * 100 : 0;

	return diffPercent;
}

bool StockInfo::IsETF() const
{
	return CCommon::IsFundCode(code);
}

CString StockInfo::GetStockListName() const
{
	// 转成 CString 方便字符串操作
	CString fullName = displayName.c_str();
	CString shortName;

	if (fullName.Find(L"XD", 0) == 0 || fullName.Find(L"XR", 0) == 0 || fullName.Find(L"DR", 0) == 0)
	{
		// 从索引6开始，截取2个字符（红利低波ETF 共6个字符）
		fullName = fullName.Mid(2);
	}
	if (fullName.Find(L"HSTE", 0) == 0)
	{
		fullName = L"恒生科技";
	}

	int pos = fullName.Find(_T("ETF"));
	if (pos != -1)
	{
		shortName = fullName.Mid(pos, 5); // 从pos开始，取5位
	}
	else if (fullName.Find(L"沪深", 0) == 0)
	{
		// 从索引6开始，截取2个字符（红利低波ETF 共6个字符）
		shortName = fullName;
	}
	// 规则3：都不满足 → 取最前面2个字
	else
	{
		shortName = fullName.Left(4);
	}

	// 安全兜底：防止名称长度不足，返回空时给默认值
	if (shortName.IsEmpty())
	{
		shortName = L"--";
	}

	return shortName;
}

CString StockInfo::GetStockShortName() const
{
	// 转成 CString 方便字符串操作
	CString fullName = displayName.c_str();
	CString shortName;

	if (fullName.Find(L"XD", 0) == 0 || fullName.Find(L"XR", 0) == 0 || fullName.Find(L"DR", 0) == 0)
	{
		// 从索引6开始，截取2个字符（红利低波ETF 共6个字符）
		fullName = fullName.Mid(2);
	}

	// 规则1：开头是 "中国" → 取后面2个字
	if (fullName.Find(L"中国", 0) == 0)
	{
		// 从索引2开始，截取2个字符
		shortName = fullName.Mid(2, 2);
	}
	// 规则2：开头是 "红利低波ETF" → 取后面2个字
	else if (fullName.Find(L"红利低波ETF", 0) == 0)
	{
		// 从索引6开始，截取2个字符（红利低波ETF 共6个字符）
		shortName = fullName.Mid(7, 2);
	}
	// 规则3：都不满足 → 取最前面2个字
	else
	{
		shortName = fullName.Left(2);
	}

	// 安全兜底：防止名称长度不足，返回空时给默认值
	if (shortName.IsEmpty())
	{
		shortName = L"--";
	}

	return shortName;
}

void STOCK::StockMarket::LoadTimelineDataByJson(std::wstring stock_id, CString* pData)
{
	auto data = g_data.GetStockData(stock_id);
	if (pData)
	{
		// 先将新数据解析到临时向量，避免空响应覆盖已有缓存数据
		std::vector<TimelinePoint> newPoints;
		data->addTimelinePointTo(*pData, newPoints);
		// 仅当新数据非空时才替换旧数据
		if (!newPoints.empty())
		{
			std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);

			// 从旧数据中提取已有 iopv，按时间继承到新点 —— 避免 FetchTimeline 刷新时
			// 把之前从数据库缓存/ApplyFundIOPV 填好的净值字段丢掉
			std::vector<TimelinePoint>* oldData = data->getTimelineData() ? &data->getTimelineData()->data : nullptr;
			if (oldData && !oldData->empty())
			{
				std::map<std::string, Price> oldIopvByTime;
				for (const auto& oldPt : *oldData)
					if (oldPt.iopv > 0 && !oldPt.time.empty())
						oldIopvByTime[oldPt.time] = oldPt.iopv;
				for (auto& newPt : newPoints)
				{
					if (newPt.iopv <= 0 && !newPt.time.empty())
					{
						auto it = oldIopvByTime.find(newPt.time);
						if (it != oldIopvByTime.end())
							newPt.iopv = it->second;
					}
				}
			}

			data->clearTimelinePoint();
			for (const auto& pt : newPoints)
				data->addTimelinePoint(pt);
		}
	}
	else
	{
		// 网络异常时不清空已有数据
	}
	Stock::Instance().UpdateKLine();
}

static Volume GetJsonVolume(yyjson_val* obj, const char* key)
{
	if (obj != nullptr)
	{
		yyjson_val* val = yyjson_obj_get(obj, key);
		try
		{
			if (val != nullptr)
			{
				if (yyjson_is_uint(val))
				{
					return static_cast<Volume>(yyjson_get_uint(val));
				}
				else if (yyjson_is_str(val))
				{
					return static_cast<Volume>(std::stoul(yyjson_get_str(val)));
				}
			}
		}
		catch (const std::exception& e)
		{
			return 0L;
		}
	}
	return 0L;
}

static Price GetJsonPrice(yyjson_val* obj, const char* key)
{
	if (obj != nullptr)
	{
		yyjson_val* val = yyjson_obj_get(obj, key);
		try
		{
			if (val != nullptr)
			{
				if (yyjson_is_real(val))
				{
					return static_cast<Price>(yyjson_get_real(val));
				}
				else if (yyjson_is_str(val))
				{
					return static_cast<Price>(std::stod(yyjson_get_str(val)));
				}
			}
		}
		catch (const std::invalid_argument& e)
		{
			return 0.0F;
		}
		catch (const std::out_of_range& e)
		{
			return 0.0F;
		}
	}
	return 0.0F;
}

void STOCK::StockData::addTimelinePoint(const CString& json_data)
{
	addTimelinePointTo(json_data, MakesureHistoricalData<TimelineData>(Period::TIMELINE)->data);
}

void STOCK::StockData::addTimelinePointTo(const CString& json_data, std::vector<TimelinePoint>& outPoints)
{
	std::string _json_data = CCommon::UnicodeToStr(json_data);
	yyjson_doc* doc = yyjson_read(_json_data.c_str(), _json_data.size(), 0);
	if (doc != nullptr)
	{
		yyjson_val* root = yyjson_doc_get_root(doc);
		if (root == nullptr)
		{
			yyjson_doc_free(doc);
			return;
		}

		yyjson_val* result = yyjson_obj_get(root, "result");
		if (result == nullptr)
		{
			yyjson_doc_free(doc);
			return;
		}

		yyjson_val* data = yyjson_obj_get(result, "data");
		if (data != nullptr && yyjson_is_arr(data))
		{
			yyjson_val* item;
			yyjson_arr_iter iter;
			yyjson_arr_iter_init(data, &iter);
			while ((item = yyjson_arr_iter_next(&iter)))
			{
				if (item != nullptr)
				{
					TimelinePoint point = TimelinePoint();
					point.time = utilities::JsonHelper::GetJsonString(item, "m");
					point.volume = GetJsonVolume(item, "v");
					point.price = GetJsonPrice(item, "p");
					point.averagePrice = GetJsonPrice(item, "avg_p");
					point.amount = point.price * point.volume;
					outPoints.push_back(point);
				}
			}
		}

		// 解析IOPV时序数据，按最近时间匹配到分时点
		yyjson_val* iopvTimeline = yyjson_obj_get(result, "iopv_timeline");
		if (iopvTimeline && yyjson_is_arr(iopvTimeline) && !outPoints.empty())
		{
			// 收集IOPV时序点
			struct IopvTimePoint { std::string time; Price iopv; };
			std::vector<IopvTimePoint> iopvPoints;

			yyjson_val* iopvItem;
			yyjson_arr_iter iopvIter;
			yyjson_arr_iter_init(iopvTimeline, &iopvIter);
			while ((iopvItem = yyjson_arr_iter_next(&iopvIter)))
			{
				if (!iopvItem || !yyjson_is_obj(iopvItem)) continue;
				IopvTimePoint pt;
				pt.time = utilities::JsonHelper::GetJsonString(iopvItem, "m");
				if (pt.time.empty())
					pt.time = utilities::JsonHelper::GetJsonString(iopvItem, "time");
				pt.iopv = GetJsonPrice(iopvItem, "iopv");
				if (!pt.time.empty() && pt.iopv > 0)
					iopvPoints.push_back(pt);
			}

			// 按最近时间匹配：对每个分时点，找到时间最接近的IOPV点
			if (!iopvPoints.empty())
			{
				// IOPV点按时间排序，用双指针高效匹配
				for (auto& tp : outPoints)
				{
					Price bestIopv = 0;
					int bestDist = INT_MAX;
					for (const auto& ip : iopvPoints)
					{
						// 时间字符串长度不同时跳过
						if (tp.time.size() != ip.time.size())
							continue;
						int dist = 0;
						for (size_t i = 0; i < tp.time.size() && dist == 0; i++)
						{
							if (tp.time[i] != ip.time[i])
								dist = abs(tp.time[i] - ip.time[i]);
						}
						if (dist < bestDist)
						{
							bestDist = dist;
							bestIopv = ip.iopv;
						}
					}
					tp.iopv = bestIopv;
				}
			}
		}

		yyjson_doc_free(doc);
	}
}

void STOCK::StockData::addKLineData(const CString& json_data)
{
	std::string _json_data = CCommon::UnicodeToStr(json_data);
	yyjson_doc* doc = yyjson_read(_json_data.c_str(), _json_data.size(), 0);
	if (doc == nullptr) return;

	yyjson_val* root = yyjson_doc_get_root(doc);
	if (root == nullptr || !yyjson_is_arr(root))
	{
		yyjson_doc_free(doc);
		return;
	}

	clearKLineData();

	yyjson_val* item;
	yyjson_arr_iter iter;
	yyjson_arr_iter_init(root, &iter);
	while ((item = yyjson_arr_iter_next(&iter)))
	{
		if (item != nullptr && yyjson_is_obj(item))
		{
			KLinePoint point;
			point.day = utilities::JsonHelper::GetJsonString(item, "day");
			point.open = GetJsonPrice(item, "open");
			point.high = GetJsonPrice(item, "high");
			point.low = GetJsonPrice(item, "low");
			point.close = GetJsonPrice(item, "close");
			point.volume = GetJsonVolume(item, "volume");
			addKLinePoint(point);
		}
	}
	yyjson_doc_free(doc);
}

void STOCK::StockMarket::LoadKLineDataByJson(std::wstring stock_id, CString* pData)
{
	auto data = g_data.GetStockData(stock_id);
	if (pData)
	{
		// 先将新数据解析到临时向量，避免空响应覆盖已有缓存数据
		std::vector<KLinePoint> newPoints;
		{
			std::string _json_data = CCommon::UnicodeToStr(*pData);
			yyjson_doc* doc = yyjson_read(_json_data.c_str(), _json_data.size(), 0);
			if (doc != nullptr)
			{
				yyjson_val* root = yyjson_doc_get_root(doc);
				if (root != nullptr && yyjson_is_arr(root))
				{
					yyjson_val* item;
					yyjson_arr_iter iter;
					yyjson_arr_iter_init(root, &iter);
					while ((item = yyjson_arr_iter_next(&iter)))
					{
						if (item != nullptr && yyjson_is_obj(item))
						{
							KLinePoint point;
							point.day = utilities::JsonHelper::GetJsonString(item, "day");
							point.open = GetJsonPrice(item, "open");
							point.high = GetJsonPrice(item, "high");
							point.low = GetJsonPrice(item, "low");
							point.close = GetJsonPrice(item, "close");
							point.volume = GetJsonVolume(item, "volume");
							newPoints.push_back(point);
						}
					}
				}
				yyjson_doc_free(doc);
			}
		}
		// 仅当新数据非空时才替换旧数据
		if (!newPoints.empty())
		{
			std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
			data->clearKLineData();
			for (const auto& pt : newPoints)
				data->addKLinePoint(pt);
		}
	}
	// 网络异常时不清空已有数据
	Stock::Instance().UpdateKLine();
}

void STOCK::StockData::addMin5KLineData(const CString& json_data)
{
	std::string _json_data = CCommon::UnicodeToStr(json_data);
	yyjson_doc* doc = yyjson_read(_json_data.c_str(), _json_data.size(), 0);
	if (doc == nullptr) return;

	yyjson_val* root = yyjson_doc_get_root(doc);
	if (root == nullptr || !yyjson_is_arr(root))
	{
		yyjson_doc_free(doc);
		return;
	}

	clearMin5KLineData();

	yyjson_val* item;
	yyjson_arr_iter iter;
	yyjson_arr_iter_init(root, &iter);
	while ((item = yyjson_arr_iter_next(&iter)))
	{
		if (item != nullptr && yyjson_is_obj(item))
		{
			KLinePoint point;
			point.day = utilities::JsonHelper::GetJsonString(item, "day");
			point.open = GetJsonPrice(item, "open");
			point.high = GetJsonPrice(item, "high");
			point.low = GetJsonPrice(item, "low");
			point.close = GetJsonPrice(item, "close");
			point.volume = GetJsonVolume(item, "volume");
			addMin5KLinePoint(point);
		}
	}
	yyjson_doc_free(doc);
}

void STOCK::StockData::addMin30KLineData(const CString& json_data)
{
	std::string _json_data = CCommon::UnicodeToStr(json_data);
	yyjson_doc* doc = yyjson_read(_json_data.c_str(), _json_data.size(), 0);
	if (doc == nullptr) return;

	yyjson_val* root = yyjson_doc_get_root(doc);
	if (root == nullptr || !yyjson_is_arr(root))
	{
		yyjson_doc_free(doc);
		return;
	}

	clearMin30KLineData();

	yyjson_val* item;
	yyjson_arr_iter iter;
	yyjson_arr_iter_init(root, &iter);
	while ((item = yyjson_arr_iter_next(&iter)))
	{
		if (item != nullptr && yyjson_is_obj(item))
		{
			KLinePoint point;
			point.day = utilities::JsonHelper::GetJsonString(item, "day");
			point.open = GetJsonPrice(item, "open");
			point.high = GetJsonPrice(item, "high");
			point.low = GetJsonPrice(item, "low");
			point.close = GetJsonPrice(item, "close");
			point.volume = GetJsonVolume(item, "volume");
			addMin30KLinePoint(point);
		}
	}
	yyjson_doc_free(doc);
}

void STOCK::StockMarket::LoadMin5KLineDataByJson(std::wstring stock_id, CString* pData)
{
	auto data = g_data.GetStockData(stock_id);
	if (pData)
	{
		// 先将新数据解析到临时向量，避免空响应覆盖已有缓存数据
		std::vector<KLinePoint> newPoints;
		{
			std::string _json_data = CCommon::UnicodeToStr(*pData);
			yyjson_doc* doc = yyjson_read(_json_data.c_str(), _json_data.size(), 0);
			if (doc != nullptr)
			{
				yyjson_val* root = yyjson_doc_get_root(doc);
				if (root != nullptr && yyjson_is_arr(root))
				{
					yyjson_val* item;
					yyjson_arr_iter iter;
					yyjson_arr_iter_init(root, &iter);
					while ((item = yyjson_arr_iter_next(&iter)))
					{
						if (item != nullptr && yyjson_is_obj(item))
						{
							KLinePoint point;
							point.day = utilities::JsonHelper::GetJsonString(item, "day");
							point.open = GetJsonPrice(item, "open");
							point.high = GetJsonPrice(item, "high");
							point.low = GetJsonPrice(item, "low");
							point.close = GetJsonPrice(item, "close");
							point.volume = GetJsonVolume(item, "volume");
							newPoints.push_back(point);
						}
					}
				}
				yyjson_doc_free(doc);
			}
		}
		// 仅当新数据非空时才替换旧数据
		if (!newPoints.empty())
		{
			std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
			data->clearMin5KLineData();
			for (const auto& pt : newPoints)
				data->addMin5KLinePoint(pt);
		}
	}
	// 网络异常时不清空已有数据
	Stock::Instance().UpdateKLine();
}

void STOCK::StockMarket::LoadMin30KLineDataByJson(std::wstring stock_id, CString* pData)
{
	auto data = g_data.GetStockData(stock_id);
	if (pData)
	{
		// 先将新数据解析到临时向量，避免空响应覆盖已有缓存数据
		std::vector<KLinePoint> newPoints;
		{
			std::string _json_data = CCommon::UnicodeToStr(*pData);
			yyjson_doc* doc = yyjson_read(_json_data.c_str(), _json_data.size(), 0);
			if (doc != nullptr)
			{
				yyjson_val* root = yyjson_doc_get_root(doc);
				if (root != nullptr && yyjson_is_arr(root))
				{
					yyjson_val* item;
					yyjson_arr_iter iter;
					yyjson_arr_iter_init(root, &iter);
					while ((item = yyjson_arr_iter_next(&iter)))
					{
						if (item != nullptr && yyjson_is_obj(item))
						{
							KLinePoint point;
							point.day = utilities::JsonHelper::GetJsonString(item, "day");
							point.open = GetJsonPrice(item, "open");
							point.high = GetJsonPrice(item, "high");
							point.low = GetJsonPrice(item, "low");
							point.close = GetJsonPrice(item, "close");
							point.volume = GetJsonVolume(item, "volume");
							newPoints.push_back(point);
						}
					}
				}
				yyjson_doc_free(doc);
			}
		}
		// 仅当新数据非空时才替换旧数据
		if (!newPoints.empty())
		{
			std::lock_guard<std::mutex> lock(Stock::Instance().m_stockDataMutex);
			data->clearMin30KLineData();
			for (const auto& pt : newPoints)
				data->addMin30KLinePoint(pt);
		}
	}
	// 网络异常时不清空已有数据
	Stock::Instance().UpdateKLine();
}

// ========== KLineData 计算方法实现 ==========

double STOCK::KLineData::CalculateMA(int period) const
{
	if (data.empty() || period <= 0)
		return 0;

	// 提取收盘价序列，委托统一计算（数据不足时仍计算）
	std::vector<double> closes;
	closes.reserve(data.size());
	for (const auto& pt : data)
		closes.push_back(pt.close);
	return CSignalAnalyzer::CalcMA(closes, period, false);
}

double STOCK::KLineData::CalculateMAPeriod(int days, int totalDays) const
{
	if (data.empty() || days <= 0)
		return 0;

	const int DAYS_PER_YEAR = 250;
	int rangeEnd = static_cast<int>(data.size()) - (days - 1) * DAYS_PER_YEAR;
	int rangeStart = max(0, static_cast<int>(data.size()) - days * DAYS_PER_YEAR);

	if (rangeStart >= rangeEnd)
		return 0;

	double sum = 0;
	int count = 0;
	for (int i = rangeStart; i < rangeEnd; i++)
	{
		sum += data[i].close;
		count++;
	}
	return count > 0 ? sum / count : 0;
}

double STOCK::KLineData::CalculateAverageAmplitude(int days) const
{
	if (data.empty() || days <= 0)
		return 0;

	int klineSize = static_cast<int>(data.size());
	int startIdx = max(1, klineSize - days);
	double totalAmplitude = 0;
	int count = 0;

	for (int i = startIdx; i < klineSize; i++)
	{
		double prevClose = data[i - 1].close;
		if (prevClose <= 0)
			continue;
		double amplitude = (data[i].high - data[i].low) / prevClose * 100;
		totalAmplitude += amplitude;
		count++;
	}
	return count > 0 ? totalAmplitude / count : 0;
}

// ========== StockData 持仓计算方法实现 ==========

STOCK::StockData::PositionInfo STOCK::StockData::CalculatePositionInfo(double costPrice, double holdingCount) const
{
	PositionInfo result;

	if (costPrice <= 0 || holdingCount <= 0 || info.currentPrice <= 0)
		return result;

	result.totalCost = costPrice * holdingCount;
	result.marketValue = info.currentPrice * holdingCount;
	result.profitLoss = result.marketValue - result.totalCost;
	result.profitLossPercent = result.totalCost != 0 ? (result.profitLoss / result.totalCost) * 100 : 0;
	result.isValid = true;

	if (info.prevClosePrice != 0)
	{
		result.todayProfitLoss = (info.currentPrice - info.prevClosePrice) * holdingCount;
		result.todayProfitLossPercent = (info.currentPrice - info.prevClosePrice) / info.prevClosePrice * 100;
	}

	return result;
}

double STOCK::StockData::CalculateAnnualizedReturn(double costPrice, double holdingCount, const std::wstring& buyDate) const
{
	if (costPrice <= 0 || holdingCount <= 0 || info.currentPrice <= 0 || buyDate.empty())
		return 0;

	double totalCost = costPrice * holdingCount;
	double marketValue = info.currentPrice * holdingCount;
	double profitLoss = marketValue - totalCost;
	double profitLossPercent = totalCost != 0 ? (profitLoss / totalCost) * 100 : 0;

	int year = 0, month = 0, day = 0;
	if (swscanf_s(buyDate.c_str(), L"%d-%d-%d", &year, &month, &day) != 3)
		return 0;

	std::tm tm = { 0 };
	tm.tm_year = year - 1900;
	tm.tm_mon = month - 1;
	tm.tm_mday = day;

	std::time_t buyTime = std::mktime(&tm);
	std::time_t now = std::time(nullptr);
	double daysHeld = std::difftime(now, buyTime) / (60 * 60 * 24);

	if (daysHeld <= 0)
		return 0;

	return (profitLossPercent / daysHeld) * 365;
}