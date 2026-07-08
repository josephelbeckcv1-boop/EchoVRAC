#include "webhook_sender.h"
#include "config.h"
#include <Windows.h>
#include <winhttp.h>
#include <sstream>
#include <iomanip>
#include <ctime>
#include <string>
#include <iostream>

#pragma comment(lib, "winhttp.lib")

static std::string BuildJsonPayload(const std::string& reason, float value) {
    time_t now = time(nullptr);
    struct tm timeinfo;
    localtime_s(&timeinfo, &now);
    char timeBuf[64];
    strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M:%S", &timeinfo);

    std::ostringstream json;
    json << "{\"content\": \"**Suspected Cheating Alert**\\n"
        << "User: <@" << g_userId << "> (" << g_username << ")\\n"
        << "Time: " << timeBuf << "\\n"
        << "Reason: " << reason << "\\n"
        << "Value: " << std::fixed << std::setprecision(6) << value << "\"}";
    return json.str();
}

bool WebhookSender::SendAlert(const std::string& reason, float value) {
    std::cout << "[Webhook] Sending: " << reason << std::endl;

    std::string payload = BuildJsonPayload(reason, value);

    std::wstring wurl(WEBHOOK_URL.begin(), WEBHOOK_URL.end());
    URL_COMPONENTS urlComp = {};
    urlComp.dwStructSize = sizeof(urlComp);
    urlComp.dwHostNameLength = (DWORD)-1;
    urlComp.dwUrlPathLength = (DWORD)-1;
    urlComp.dwSchemeLength = (DWORD)-1;

    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &urlComp)) {
        std::cerr << "[Webhook] URL parse failed." << std::endl;
        return false;
    }

    std::wstring host(urlComp.lpszHostName, urlComp.dwHostNameLength);
    std::wstring path(urlComp.lpszUrlPath, urlComp.dwUrlPathLength);
    DWORD port = urlComp.nPort;

    HINTERNET session = WinHttpOpen(L"MemoryWatchdog/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (!session) return false;

    HINTERNET connect = WinHttpConnect(session, host.c_str(), port, 0);
    if (!connect) { WinHttpCloseHandle(session); return false; }

    HINTERNET request = WinHttpOpenRequest(connect, L"POST", path.c_str(), NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    if (!request) { WinHttpCloseHandle(connect); WinHttpCloseHandle(session); return false; }

    std::wstring headers = L"Content-Type: application/json\r\n";
    if (!WinHttpSendRequest(request, headers.c_str(), (DWORD)-1,
        (LPVOID)payload.c_str(), (DWORD)payload.size(), (DWORD)payload.size(), 0)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
        return false;
    }

    if (!WinHttpReceiveResponse(request, NULL)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
        return false;
    }

    DWORD statusCode = 0, statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &statusCode, &statusSize, NULL);

    WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);

    std::cout << "[Webhook] Status: " << statusCode << std::endl;
    return (statusCode >= 200 && statusCode < 300);
}