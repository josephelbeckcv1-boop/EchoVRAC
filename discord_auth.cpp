#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#include <string>
#include <sstream>
#include <iostream>
#include <thread>
#include <atomic>
#include <vector>
#include <fstream>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ws2_32.lib")

#include "discord_auth.h"
#include "config.h"

static std::string g_authCode;
static std::atomic<bool> g_hasCode{ false };

static DiscordUser LoadSavedDiscordUser() {
    DiscordUser user;
    std::ifstream cache(DISCORD_AUTH_CACHE_FILE);
    if (!cache) return user;

    std::getline(cache, user.id);
    std::getline(cache, user.username);
    user.valid = !user.id.empty();
    return user;
}

static void SaveDiscordUser(const DiscordUser& user) {
    if (!user.valid || user.id.empty()) return;

    std::ofstream cache(DISCORD_AUTH_CACHE_FILE, std::ios::trunc);
    if (!cache) return;

    cache << user.id << "\n" << user.username << "\n";
}

static bool ReadHttpResponseBody(HINTERNET request, std::string& response) {
    response.clear();

    while (true) {
        DWORD size = 0;
        if (!WinHttpQueryDataAvailable(request, &size)) return false;
        if (size == 0) break;

        std::string chunk(size, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), size, &read)) return false;
        chunk.resize(read);
        response += chunk;
    }

    return true;
}

static void StartCallbackServer(int port) {
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);

    SOCKET listenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSocket == INVALID_SOCKET) { WSACleanup(); return; }

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    if (bind(listenSocket, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        closesocket(listenSocket); WSACleanup(); return;
    }

    listen(listenSocket, 1);
    std::cout << "[Auth] Waiting for redirect on http://127.0.0.1:" << port << "/callback ..." << std::endl;

    SOCKET clientSocket = accept(listenSocket, nullptr, nullptr);
    if (clientSocket != INVALID_SOCKET) {
        char buffer[4096] = {};
        recv(clientSocket, buffer, sizeof(buffer) - 1, 0);

        std::string request(buffer);
        size_t codePos = request.find("code=");
        if (codePos != std::string::npos) {
            codePos += 5;
            size_t codeEnd = request.find_first_of(" &\r\n", codePos);
            g_authCode = request.substr(codePos, codeEnd - codePos);
            g_hasCode = true;
            std::cout << "[Auth] Got code." << std::endl;
        }

        const char* response =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/html\r\n"
            "Connection: close\r\n\r\n"
            "<html><body><h2>Auth complete! Close this tab.</h2></body></html>";
        send(clientSocket, response, (int)strlen(response), 0);
        closesocket(clientSocket);
    }

    closesocket(listenSocket);
    WSACleanup();
}

static std::string JsonExtractString(const std::string& json, const std::string& key) {
    std::string search = "\"" + key + "\"";
    size_t pos = json.find(search);
    if (pos == std::string::npos) return "";
    pos += search.length();
    while (pos < json.length() && (json[pos] == ' ' || json[pos] == ':')) pos++;
    if (pos >= json.length() || json[pos] != '"') return "";
    pos++;
    size_t end = json.find('"', pos);
    if (end == std::string::npos) return "";
    return json.substr(pos, end - pos);
}

static DiscordUser ExchangeCodeAndGetUser(const std::string& clientId, const std::string& clientSecret,
    const std::string& code, int port) {

    DiscordUser user;

    std::ostringstream body;
    body << "grant_type=authorization_code"
        << "&code=" << code
        << "&redirect_uri=http://127.0.0.1:" << port << "/callback"
        << "&client_id=" << clientId
        << "&client_secret=" << clientSecret;

    std::string bodyStr = body.str();

    HINTERNET session = WinHttpOpen(L"MemoryWatchdog/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (!session) return user;

    HINTERNET connect = WinHttpConnect(session, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connect) { WinHttpCloseHandle(session); return user; }

    HINTERNET request = WinHttpOpenRequest(connect, L"POST", L"/api/oauth2/token", NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    if (!request) { WinHttpCloseHandle(connect); WinHttpCloseHandle(session); return user; }

    std::wstring headers = L"Content-Type: application/x-www-form-urlencoded\r\n";
    if (!WinHttpSendRequest(request, headers.c_str(), (DWORD)-1,
        (LPVOID)bodyStr.c_str(), (DWORD)bodyStr.size(), (DWORD)bodyStr.size(), 0)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session); return user;
    }

    if (!WinHttpReceiveResponse(request, NULL)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session); return user;
    }

    std::string tokenJson;
    if (!ReadHttpResponseBody(request, tokenJson)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
        return user;
    }
    WinHttpCloseHandle(request);

    std::string accessToken = JsonExtractString(tokenJson, "access_token");
    if (accessToken.empty()) {
        WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
        std::cerr << "[Auth] Token exchange failed: " << tokenJson << std::endl;
        return user;
    }

    request = WinHttpOpenRequest(connect, L"GET", L"/api/users/@me", NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    if (!request) { WinHttpCloseHandle(connect); WinHttpCloseHandle(session); return user; }

    std::wstring authHeader = L"Authorization: Bearer " + std::wstring(accessToken.begin(), accessToken.end()) + L"\r\n";
    if (!WinHttpSendRequest(request, authHeader.c_str(), (DWORD)-1, NULL, 0, 0, 0)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session); return user;
    }

    if (!WinHttpReceiveResponse(request, NULL)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session); return user;
    }

    std::string userJson;
    if (!ReadHttpResponseBody(request, userJson)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
        return user;
    }

    WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);

    user.id = JsonExtractString(userJson, "id");
    user.username = JsonExtractString(userJson, "username");
    if (user.username.empty()) user.username = JsonExtractString(userJson, "global_name");
    user.valid = !user.id.empty();

    return user;
}

DiscordUser DiscordAuth::Authenticate(const std::string& clientId, const std::string& clientSecret, int port) {
    DiscordUser savedUser = LoadSavedDiscordUser();
    if (savedUser.valid) {
        std::cout << "[Auth] Loaded saved Discord user: " << savedUser.username
            << " (ID: " << savedUser.id << ")" << std::endl;
        return savedUser;
    }

    g_authCode.clear(); g_hasCode = false;

    std::ostringstream url;
    url << "https://discord.com/oauth2/authorize"
        << "?client_id=" << clientId
        << "&redirect_uri=http%3A%2F%2F127.0.0.1%3A" << port << "%2Fcallback"
        << "&response_type=code"
        << "&scope=identify";

    const std::string authUrl = url.str();
    const std::wstring wurl(authUrl.begin(), authUrl.end());
    std::cout << "[Auth] Opening browser..." << std::endl;
    HINSTANCE openResult = ShellExecuteW(NULL, L"open", wurl.c_str(), NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)openResult <= 32) {
        std::cerr << "[Auth] Failed to open browser. ShellExecuteW error: " << (INT_PTR)openResult << std::endl;
        std::cerr << "[Auth] Open this URL manually: " << authUrl << std::endl;
    }

    std::thread server(StartCallbackServer, port);
    server.detach();

    int attempts = 0;
    while (!g_hasCode.load() && attempts < 120) { Sleep(1000); attempts++; }

    if (!g_hasCode.load()) {
        std::cerr << "[Auth] Timeout." << std::endl;
        return DiscordUser();
    }

    std::cout << "[Auth] Exchanging code..." << std::endl;
    DiscordUser user = ExchangeCodeAndGetUser(clientId, clientSecret, g_authCode, port);
    if (user.valid) {
        SaveDiscordUser(user);
    }
    return user;
}
