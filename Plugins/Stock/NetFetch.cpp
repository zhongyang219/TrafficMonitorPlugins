#include "pch.h"
#include "NetFetch.h"
#include "Common.h"
#include <afxinet.h>
#include <algorithm>

CNetFetch::CState& CNetFetch::State()
{
	static CState* state = new CState;
	return *state;
}

void CNetFetch::SetAbort(bool abort)
{
	CState& st = State();
	std::vector<void*> sessions;
	{
		std::lock_guard<std::mutex> lock(st.sessions_mutex);
		st.abort.store(abort);
		if (abort)
			sessions = st.active_sessions;
	}
	// MSDN: 另一线程对阻塞中的 WinINet 句柄调用 InternetCloseHandle 可解除阻塞；
	// 工作线程随后遇到的 WinINet 错误会被 abort 标志识别并直接返回。
	for (void* p : sessions)
		InternetCloseHandle(reinterpret_cast<HINTERNET>(p));
}

bool CNetFetch::RegisterSession(void* hSession)
{
	CState& st = State();
	std::lock_guard<std::mutex> lock(st.sessions_mutex);
	if (st.abort.load())
		return false;
	st.active_sessions.push_back(hSession);
	return true;
}

void CNetFetch::UnregisterSession(void* hSession)
{
	CState& st = State();
	std::lock_guard<std::mutex> lock(st.sessions_mutex);
	auto it = std::find(st.active_sessions.begin(), st.active_sessions.end(), hSession);
	if (it != st.active_sessions.end())
		st.active_sessions.erase(it);
}

namespace
{
	// 保证 CInternetSession 析构前完成注销，避免悬空句柄被后续 SetAbort 使用
	class CActiveSessionGuard
	{
	public:
		explicit CActiveSessionGuard(CInternetSession& session)
			: m_hSession(static_cast<HINTERNET>(session))
			, m_active(CNetFetch::RegisterSession(m_hSession))
		{
		}
		~CActiveSessionGuard()
		{
			CNetFetch::UnregisterSession(m_hSession);
		}
		bool IsActive() const { return m_active; }
	private:
		HINTERNET m_hSession;
		bool m_active;
	};

}

// 解析 URL：scheme://host:port/path?query
// 成功时 isHttps、host、port、path 被赋值
static bool ParseURL(const std::wstring& url, bool& isHttps, std::wstring& host, int& port, std::wstring& path)
{
	isHttps = false;
	port = 80;
	host.clear();
	path = L"/";

	std::wstring rest;
	if (url.find(L"https://") == 0)
	{
		isHttps = true;
		port = 443;
		rest = url.substr(8);
	}
	else if (url.find(L"http://") == 0)
	{
		isHttps = false;
		port = 80;
		rest = url.substr(7);
	}
	else
	{
		return false;  // 不支持的协议
	}

	// 分离 host:port 和 path
	size_t slashPos = rest.find(L'/');
	std::wstring hostPort = (slashPos != std::wstring::npos) ? rest.substr(0, slashPos) : rest;
	if (slashPos != std::wstring::npos)
		path = rest.substr(slashPos);
	else
		path = L"/";

	// 分离 host 和 port
	size_t colonPos = hostPort.find(L':');
	if (colonPos != std::wstring::npos)
	{
		host = hostPort.substr(0, colonPos);
		try {
			port = std::stoi(hostPort.substr(colonPos + 1));
		} catch (...) {
			return false;
		}
	}
	else
	{
		host = hostPort;
	}

	return !host.empty();
}

// 统一的 URL 获取入口（直连）
bool CNetFetch::GetURL(const std::wstring& url, std::string& result,
	LPCTSTR user_agent, LPCTSTR headers)
{
	result.clear();
	return FetchOnce(url, result, user_agent, headers, 8);
}

// 单次直连 HTTP GET 请求
bool CNetFetch::FetchOnce(const std::wstring& url, std::string& result,
	LPCTSTR user_agent, LPCTSTR headers, int connect_timeout)
{
	result.clear();

	// 解析 URL
	bool isHttps = false;
	std::wstring host, path;
	int port = 80;
	if (!ParseURL(url, isHttps, host, port, path))
		return false;
	if (CNetFetch::IsAbort())
		return false;

	CString agent = (user_agent != nullptr && user_agent[0] != _T('\0')) ? user_agent : _T("Mozilla/5.0");

	CInternetSession session(agent, 1, INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
	CActiveSessionGuard activeSessionGuard(session);
	if (!activeSessionGuard.IsActive())
		return false;

	// 设置超时（缩短超时避免线程退出时长时间阻塞）
	session.SetOption(INTERNET_OPTION_CONNECT_TIMEOUT, connect_timeout * 1000);
	session.SetOption(INTERNET_OPTION_SEND_TIMEOUT, 5000);
	session.SetOption(INTERNET_OPTION_RECEIVE_TIMEOUT, 5000);

	DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_KEEP_CONNECTION;
	if (isHttps)
		flags |= INTERNET_FLAG_SECURE;

	CHttpConnection* pConn = NULL;
	CHttpFile* pFile = NULL;

	try
	{
		pConn = session.GetHttpConnection(host.c_str(), (INTERNET_PORT)port);
		if (pConn == NULL)
			return false;

		pFile = pConn->OpenRequest(CHttpConnection::HTTP_VERB_GET, path.c_str(),
			NULL, 1, NULL, NULL, flags);
		if (pFile == NULL)
		{
			pConn->Close();
			delete pConn;
			return false;
		}

		// 添加请求头
		if (headers != nullptr && headers[0] != _T('\0'))
		{
			CString strHeaders(headers);
			strHeaders += _T("\r\n");
			pFile->AddRequestHeaders(strHeaders);
		}

		pFile->SendRequest();

		// 检查 HTTP 状态码
		DWORD statusCode = 0;
		pFile->QueryInfoStatusCode(statusCode);

		// 读取响应体
		char buf[8192];
		UINT nRead;
		bool aborted = false;
		while ((nRead = pFile->Read(buf, sizeof(buf))) > 0)
		{
			if (CNetFetch::IsAbort())
			{
				aborted = true;
				break;
			}
			result.append(buf, nRead);
		}

		pFile->Close();
		delete pFile;
		pFile = NULL;
		pConn->Close();
		delete pConn;
		pConn = NULL;

		if (aborted)
			return false;

		if (!CNetFetch::IsAbort() && (statusCode != 200 || result.empty()))
		{
			CString logText;
			logText.Format(_T("HTTP 状态异常(%u): %s"), statusCode, url.c_str());
			CCommon::WriteLog(logText.GetString());
			return false;
		}

		return !CNetFetch::IsAbort();
	}
	catch (CInternetException* e)
	{
		if (!CNetFetch::IsAbort())
		{
			CString logText;
			logText.Format(_T("HTTP 请求失败(错误码 %u): %s"), e->m_dwError, url.c_str());
			CCommon::WriteLog(logText.GetString());
		}
		e->Delete();
	}
	catch (...)
	{
	}

	if (pFile) { try { pFile->Close(); } catch (...) {} delete pFile; }
	if (pConn) { try { pConn->Close(); } catch (...) {} delete pConn; }
	return false;
}
