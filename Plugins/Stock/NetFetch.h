#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

// 网络抓取模块：封装通过 WinINet（CInternetSession）直连发起 HTTP GET 请求
// WinINet 使用系统 SChannel TLS 栈，指纹与浏览器一致，避免部分行情站点拦截。
class CNetFetch
{
public:
	// 发起 GET 请求（直连），成功时 result 写入响应体（原始字节）
	static bool GetURL(const std::wstring& url, std::string& result,
		LPCTSTR user_agent, LPCTSTR headers);

	// 程序退出时调用：置位中止标志，并关闭所有在途 WinINet 会话，
	// 使阻塞在 GetHttpConnection / SendRequest / Read 上的线程立即返回
	static void SetAbort(bool abort);
	static bool IsAbort() { return State().abort.load(); }

	// 仅供 FetchOnce 中的 RAII 守卫调用：注册在途会话；中止期间返回 false，避免新请求漏过取消
	static bool RegisterSession(void* hSession);
	static void UnregisterSession(void* hSession);

private:
	// 常驻堆状态：避免 DLL 卸载时静态成员析构与尚未收尾的工作线程竞争
	struct CState
	{
		std::atomic<bool> abort{ false };
		std::mutex sessions_mutex;
		std::vector<void*> active_sessions;
	};
	static CState& State();

	static bool FetchOnce(const std::wstring& url, std::string& result,
		LPCTSTR user_agent, LPCTSTR headers, int connect_timeout);
};
