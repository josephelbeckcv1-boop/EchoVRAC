#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <sstream>
#include <iostream>
#include <unordered_map>
#include <ctime>
#include <algorithm>
#include <iomanip>
#include <cctype>

#pragma comment(lib, "ws2_32.lib")

#include "admin_panel.h"
#include "config.h"

namespace {
    std::mutex g_statsMutex;
    PanelStats g_stats;
    std::atomic<bool> g_running{ false };
    std::thread g_serverThread;
    SOCKET g_listenSocket = INVALID_SOCKET;
    unsigned short g_port = 0;
    std::vector<std::string> g_panelUrls;
    std::mutex g_authMutex;
    std::atomic<bool> g_endGameRequested{ false };

    struct SessionInfo {
        std::string userId;
        std::string username;
        time_t expiresAt = 0;
    };

    struct PendingState {
        time_t expiresAt = 0;
    };

    std::unordered_map<std::string, SessionInfo> g_sessions;
    std::unordered_map<std::string, PendingState> g_pendingStates;

    const char* SESSION_COOKIE_NAME = "watchdog_admin_session";
    const int SESSION_LIFETIME_SECONDS = 60 * 60 * 12;
    const int STATE_LIFETIME_SECONDS = 60 * 10;
    std::atomic<unsigned long long> g_tokenCounter{ 0 };

    std::string HtmlEscape(const std::string& input) {
        std::string output;
        output.reserve(input.size());

        for (char ch : input) {
            switch (ch) {
            case '&': output += "&amp;"; break;
            case '<': output += "&lt;"; break;
            case '>': output += "&gt;"; break;
            case '"': output += "&quot;"; break;
            default: output += ch; break;
            }
        }

        return output;
    }

    std::string JsonEscape(const std::string& input) {
        std::string output;
        output.reserve(input.size());

        for (char ch : input) {
            switch (ch) {
            case '\\': output += "\\\\"; break;
            case '"': output += "\\\""; break;
            case '\n': output += "\\n"; break;
            case '\r': output += "\\r"; break;
            case '\t': output += "\\t"; break;
            default: output += ch; break;
            }
        }

        return output;
    }

    std::string UrlEncode(const std::string& input) {
        std::ostringstream encoded;
        encoded.fill('0');
        encoded << std::hex << std::uppercase;

        for (unsigned char ch : input) {
            if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
                encoded << ch;
            }
            else {
                encoded << '%' << std::setw(2) << (int)ch;
            }
        }

        return encoded.str();
    }

    std::string UrlDecode(const std::string& input) {
        std::string output;
        output.reserve(input.size());

        for (size_t i = 0; i < input.size(); ++i) {
            if (input[i] == '%' && i + 2 < input.size()) {
                const std::string hex = input.substr(i + 1, 2);
                char ch = (char)strtol(hex.c_str(), nullptr, 16);
                output += ch;
                i += 2;
            }
            else if (input[i] == '+') {
                output += ' ';
            }
            else {
                output += input[i];
            }
        }

        return output;
    }

    std::string GenerateToken() {
        std::ostringstream token;
        LARGE_INTEGER perfCounter = {};
        QueryPerformanceCounter(&perfCounter);
        const unsigned long long counter = ++g_tokenCounter;
        const unsigned long long tick = GetTickCount64();
        token << std::hex << std::setw(16) << std::setfill('0') << perfCounter.QuadPart;
        token << std::setw(16) << std::setfill('0') << tick;
        token << std::setw(8) << std::setfill('0') << GetCurrentProcessId();
        token << std::setw(8) << std::setfill('0') << GetCurrentThreadId();
        token << std::setw(16) << std::setfill('0') << counter;
        return token.str();
    }

    std::string GetDiscordRedirectUri() {
        return ADMIN_PANEL_PUBLIC_URL + "/discord/callback";
    }

    bool ReadHttpResponseBody(HINTERNET request, std::string& response) {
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

    std::string JsonExtractString(const std::string& json, const std::string& key) {
        const std::string search = "\"" + key + "\"";
        const size_t pos0 = json.find(search);
        if (pos0 == std::string::npos) return "";
        size_t pos = pos0 + search.length();
        while (pos < json.length() && (json[pos] == ' ' || json[pos] == ':')) pos++;
        if (pos >= json.length() || json[pos] != '"') return "";
        ++pos;
        size_t end = pos;
        while (end < json.length()) {
            if (json[end] == '"' && json[end - 1] != '\\') break;
            ++end;
        }
        if (end >= json.length()) return "";
        return json.substr(pos, end - pos);
    }

    std::vector<std::string> JsonExtractStringArray(const std::string& json, const std::string& key) {
        std::vector<std::string> values;
        const std::string search = "\"" + key + "\"";
        size_t pos = json.find(search);
        if (pos == std::string::npos) return values;
        pos = json.find('[', pos);
        if (pos == std::string::npos) return values;
        ++pos;

        while (pos < json.length()) {
            while (pos < json.length() && (json[pos] == ' ' || json[pos] == ',')) ++pos;
            if (pos >= json.length() || json[pos] == ']') break;
            if (json[pos] != '"') break;
            ++pos;
            size_t end = pos;
            while (end < json.length()) {
                if (json[end] == '"' && json[end - 1] != '\\') break;
                ++end;
            }
            if (end >= json.length()) break;
            values.push_back(json.substr(pos, end - pos));
            pos = end + 1;
        }

        return values;
    }

    bool DiscordApiRequest(const std::wstring& method, const std::wstring& path, const std::wstring& headers,
        const std::string& body, std::string& response, DWORD& statusCode) {

        HINTERNET session = WinHttpOpen(L"WatchdogAdminPanel/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
        if (!session) return false;

        HINTERNET connect = WinHttpConnect(session, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!connect) {
            WinHttpCloseHandle(session);
            return false;
        }

        HINTERNET request = WinHttpOpenRequest(connect, method.c_str(), path.c_str(), NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
        if (!request) {
            WinHttpCloseHandle(connect);
            WinHttpCloseHandle(session);
            return false;
        }

        if (!WinHttpSendRequest(request, headers.c_str(), (DWORD)-1,
            body.empty() ? nullptr : (LPVOID)body.c_str(), (DWORD)body.size(), (DWORD)body.size(), 0)) {
            WinHttpCloseHandle(request);
            WinHttpCloseHandle(connect);
            WinHttpCloseHandle(session);
            return false;
        }

        if (!WinHttpReceiveResponse(request, NULL)) {
            WinHttpCloseHandle(request);
            WinHttpCloseHandle(connect);
            WinHttpCloseHandle(session);
            return false;
        }

        DWORD statusSize = sizeof(statusCode);
        statusCode = 0;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &statusCode, &statusSize, NULL);
        const bool readOk = ReadHttpResponseBody(request, response);

        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return readOk;
    }

    bool ExchangeCodeForAccessToken(const std::string& code, std::string& accessToken) {
        const std::string body =
            "client_id=" + UrlEncode(DISCORD_CLIENT_ID) +
            "&client_secret=" + UrlEncode(DISCORD_CLIENT_SECRET) +
            "&grant_type=authorization_code" +
            "&code=" + UrlEncode(code) +
            "&redirect_uri=" + UrlEncode(GetDiscordRedirectUri());

        std::string response;
        DWORD statusCode = 0;
        const std::wstring headers = L"Content-Type: application/x-www-form-urlencoded\r\n";
        if (!DiscordApiRequest(L"POST", L"/api/oauth2/token", headers, body, response, statusCode)) return false;
        if (statusCode < 200 || statusCode >= 300) return false;

        accessToken = JsonExtractString(response, "access_token");
        return !accessToken.empty();
    }

    bool FetchDiscordIdentity(const std::string& accessToken, std::string& userId, std::string& username) {
        std::string response;
        DWORD statusCode = 0;
        const std::wstring headers =
            L"Authorization: Bearer " + std::wstring(accessToken.begin(), accessToken.end()) + L"\r\n";
        if (!DiscordApiRequest(L"GET", L"/api/users/@me", headers, "", response, statusCode)) return false;
        if (statusCode < 200 || statusCode >= 300) return false;

        userId = JsonExtractString(response, "id");
        username = JsonExtractString(response, "global_name");
        if (username.empty()) username = JsonExtractString(response, "username");
        return !userId.empty();
    }

    bool FetchDiscordMemberRoles(const std::string& accessToken, std::vector<std::string>& roles) {
        std::wstring path = L"/api/users/@me/guilds/" + std::wstring(GUILD_ID.begin(), GUILD_ID.end()) + L"/member";
        std::wstring headers =
            L"Authorization: Bearer " + std::wstring(accessToken.begin(), accessToken.end()) + L"\r\n";
        std::string response;
        DWORD statusCode = 0;
        if (!DiscordApiRequest(L"GET", path, headers, "", response, statusCode)) return false;
        if (statusCode < 200 || statusCode >= 300) return false;

        roles = JsonExtractStringArray(response, "roles");
        return true;
    }

    bool IsAuthorizedRole(const std::vector<std::string>& userRoles) {
        if (ALLOWED_ADMIN_ROLE_IDS.empty()) return true;
        for (const std::string& allowedRole : ALLOWED_ADMIN_ROLE_IDS) {
            if (allowedRole.empty() || allowedRole == "PUT_ALLOWED_ROLE_ID_HERE") continue;
            for (const std::string& userRole : userRoles) {
                if (userRole == allowedRole) return true;
            }
        }
        return false;
    }

    void PruneExpiredAuthData() {
        const time_t now = time(nullptr);
        for (auto it = g_pendingStates.begin(); it != g_pendingStates.end();) {
            if (it->second.expiresAt <= now) it = g_pendingStates.erase(it);
            else ++it;
        }
        for (auto it = g_sessions.begin(); it != g_sessions.end();) {
            if (it->second.expiresAt <= now) it = g_sessions.erase(it);
            else ++it;
        }
    }

    bool IsAuthenticated(const std::string& cookieHeader, SessionInfo& sessionOut) {
        const std::string needle = std::string(SESSION_COOKIE_NAME) + "=";
        size_t pos = cookieHeader.find(needle);
        if (pos == std::string::npos) return false;
        pos += needle.length();
        size_t end = cookieHeader.find(';', pos);
        std::string sessionId = cookieHeader.substr(pos, end == std::string::npos ? std::string::npos : end - pos);

        std::lock_guard<std::mutex> lock(g_authMutex);
        PruneExpiredAuthData();
        auto it = g_sessions.find(sessionId);
        if (it == g_sessions.end()) return false;
        sessionOut = it->second;
        return true;
    }

    std::unordered_map<std::string, std::string> ParseHeaders(const std::string& request) {
        std::unordered_map<std::string, std::string> headers;
        size_t pos = request.find("\r\n");
        while (pos != std::string::npos) {
            size_t next = request.find("\r\n", pos + 2);
            if (next == std::string::npos || next == pos + 2) break;
            std::string line = request.substr(pos + 2, next - pos - 2);
            size_t colon = line.find(':');
            if (colon != std::string::npos) {
                std::string key = line.substr(0, colon);
                std::string value = line.substr(colon + 1);
                while (!value.empty() && value.front() == ' ') value.erase(value.begin());
                std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return (char)std::tolower(c); });
                headers[key] = value;
            }
            pos = next;
        }
        return headers;
    }

    std::unordered_map<std::string, std::string> ParseQueryParams(const std::string& path) {
        std::unordered_map<std::string, std::string> params;
        size_t q = path.find('?');
        if (q == std::string::npos) return params;
        std::string query = path.substr(q + 1);
        std::stringstream ss(query);
        std::string item;
        while (std::getline(ss, item, '&')) {
            size_t eq = item.find('=');
            if (eq == std::string::npos) continue;
            params[UrlDecode(item.substr(0, eq))] = UrlDecode(item.substr(eq + 1));
        }
        return params;
    }

    bool SendResponse(SOCKET clientSocket, const std::string& status, const std::string& contentType,
        const std::string& body, const std::vector<std::string>& extraHeaders = {}) {
        std::ostringstream response;
        response
            << "HTTP/1.1 " << status << "\r\n"
            << "Content-Type: " << contentType << "\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Connection: close\r\n";
        for (const std::string& header : extraHeaders) {
            response << header << "\r\n";
        }
        response << "\r\n" << body;

        const std::string wire = response.str();
        int totalSent = 0;
        while (totalSent < (int)wire.size()) {
            int sent = send(clientSocket, wire.c_str() + totalSent, (int)wire.size() - totalSent, 0);
            if (sent == SOCKET_ERROR) return false;
            totalSent += sent;
        }
        return true;
    }

    bool SendRedirect(SOCKET clientSocket, const std::string& location, const std::vector<std::string>& extraHeaders = {}) {
        std::vector<std::string> headers = extraHeaders;
        headers.push_back("Location: " + location);
        return SendResponse(clientSocket, "302 Found", "text/plain; charset=utf-8", "Redirecting...", headers);
    }

    std::string BuildStatsJson(const PanelStats& stats) {
        std::ostringstream json;
        json
            << "{"
            << "\"monitoredUserId\":\"" << JsonEscape(stats.monitoredUserId) << "\","
            << "\"monitoredUsername\":\"" << JsonEscape(stats.monitoredUsername) << "\","
            << "\"processName\":\"" << JsonEscape(stats.processName) << "\","
            << "\"processStatus\":\"" << JsonEscape(stats.processStatus) << "\","
            << "\"botChannelId\":\"" << JsonEscape(stats.botChannelId) << "\","
            << "\"panelUrl\":\"" << JsonEscape(stats.panelUrl) << "\","
            << "\"lastLogLine\":\"" << JsonEscape(stats.lastLogLine) << "\","
            << "\"magsValue\":" << stats.magsValue << ","
            << "\"wristValue\":" << stats.wristValue << ","
            << "\"detectionInitialized\":" << (stats.detectionInitialized ? "true" : "false") << ","
            << "\"magsMajor\":" << (stats.magsMajor ? "true" : "false") << ","
            << "\"wristOutOfBounds\":" << (stats.wristOutOfBounds ? "true" : "false") << ","
            << "\"processRunning\":" << (stats.processRunning ? "true" : "false") << ","
            << "\"uptimeSeconds\":" << stats.uptimeSeconds << ","
            << "\"activeUsers\":" << stats.activeUsers << ","
            << "\"wristDetections\":" << stats.wristDetections << ","
            << "\"majorDetections\":" << stats.majorDetections << ","
            << "\"injectionDetections\":" << stats.injectionDetections << ","
            << "\"suspiciousModulePath\":\"" << JsonEscape(stats.suspiciousModulePath) << "\""
            << "}";
        return json.str();
    }

    std::string BuildLoginHtml() {
        std::ostringstream html;
        html
            << "<!doctype html><html><head><meta charset=\"utf-8\">"
            << "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
            << "<title>Watchdog Admin Login</title>"
            << "<style>"
            << "body{margin:0;min-height:100vh;display:grid;place-items:center;background:radial-gradient(circle at top,#213547,#0f1419 65%);font-family:Segoe UI,Arial,sans-serif;color:#edf3f8;}"
            << ".card{width:min(92vw,520px);padding:32px;border-radius:24px;background:rgba(18,24,31,.92);border:1px solid rgba(255,255,255,.08);box-shadow:0 30px 80px rgba(0,0,0,.32);}"
            << "h1{margin:0 0 12px;font-size:34px;}p{color:#97aabd;line-height:1.6;}a.button{display:inline-block;margin-top:18px;padding:14px 18px;border-radius:14px;background:#5865f2;color:white;text-decoration:none;font-weight:700;}"
            << ".note{margin-top:18px;font-size:13px;color:#7d8d9d;}"
            << "</style></head><body><div class=\"card\">"
            << "<h1>Watchdog Admin Panel</h1>"
            << "<p>Sign in with Discord to view the dashboard. Access is limited to members with an allowed server role.</p>"
            << "<a class=\"button\" href=\"/login\">Sign in with Discord</a>"
            << "<div class=\"note\">Server: " << HtmlEscape(GUILD_ID) << "</div>"
            << "</div></body></html>";
        return html.str();
    }

    std::string BuildForbiddenHtml() {
        return "<!doctype html><html><body style=\"font-family:Segoe UI,Arial,sans-serif;background:#111827;color:#f9fafb;padding:40px;\">"
            "<h1>Access denied</h1><p>Your Discord account is not in an allowed role for this admin panel.</p>"
            "<p><a href=\"/logout\" style=\"color:#93c5fd;\">Sign out</a></p></body></html>";
    }

    std::string BuildDashboardHtml(const PanelStats& stats) {
        const std::string accent = stats.magsMajor ? "#ff3b30" : (stats.wristOutOfBounds ? "#ff9500" : "#2ecc71");
        std::ostringstream html;
        html
            << "<!doctype html><html><head><meta charset=\"utf-8\">"
            << "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
            << "<meta http-equiv=\"refresh\" content=\"1\">"
            << "<title>Watchdog Admin Panel</title>"
            << "<style>"
            << ":root{--bg:#0f1419;--card:#182028;--card2:#1f2a35;--text:#ecf2f8;--muted:#8da0b3;--accent:" << accent << ";}"
            << "body{margin:0;font-family:Segoe UI,Arial,sans-serif;background:radial-gradient(circle at top,#1b2735,#0f1419 60%);color:var(--text);}"
            << ".wrap{max-width:1100px;margin:0 auto;padding:24px;}"
            << ".hero{display:flex;justify-content:space-between;gap:20px;align-items:flex-start;margin-bottom:20px;}"
            << ".title{font-size:34px;font-weight:800;letter-spacing:.02em;}"
            << ".subtitle{color:var(--muted);margin-top:6px;}"
            << ".status{padding:10px 14px;border-radius:999px;background:rgba(255,255,255,.06);border:1px solid rgba(255,255,255,.08);}"
            << ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:16px;margin-bottom:20px;}"
            << ".card{background:linear-gradient(180deg,var(--card),var(--card2));border:1px solid rgba(255,255,255,.08);border-radius:18px;padding:18px;box-shadow:0 18px 40px rgba(0,0,0,.22);}"
            << ".label{color:var(--muted);font-size:12px;text-transform:uppercase;letter-spacing:.12em;}"
            << ".value{font-size:30px;font-weight:800;margin-top:10px;}"
            << ".small{font-size:15px;line-height:1.45;word-break:break-word;}"
            << ".alert{border-left:4px solid var(--accent);}"
            << ".ok{color:#7be495;}.warn{color:#ffd166;}.bad{color:#ff6b6b;}"
            << ".log{font-family:Consolas,monospace;font-size:14px;white-space:pre-wrap;background:#0c1117;border-radius:14px;padding:16px;border:1px solid rgba(255,255,255,.06);}"
            << ".toplink{color:#8fd3ff;float:right;font-size:14px;}"
            << ".actions{display:flex;gap:12px;flex-wrap:wrap;margin:18px 0 20px;}"
            << ".btn{display:inline-block;padding:12px 16px;border-radius:14px;border:none;font-weight:700;cursor:pointer;}"
            << ".btn-danger{background:#c0392b;color:white;}"
            << "a{color:#8fd3ff;text-decoration:none;}"
            << "</style></head><body><div class=\"wrap\">"
            << "<div class=\"hero\"><div><div class=\"title\">Watchdog Admin Panel</div>"
            << "<div class=\"subtitle\">Refreshes every second. Hosted on this PC for admin review.</div></div>"
            << "<div class=\"status\">" << HtmlEscape(stats.processStatus) << "</div></div>"
            << "<a class=\"toplink\" href=\"/logout\">Sign out</a>"
            << "<div class=\"grid\">"
            << "<div class=\"card\"><div class=\"label\">Current User</div><div class=\"value\">" << HtmlEscape(stats.monitoredUsername.empty() ? "Unknown" : stats.monitoredUsername) << "</div><div class=\"small\">ID: " << HtmlEscape(stats.monitoredUserId) << "</div></div>"
            << "<div class=\"card\"><div class=\"label\">Current Users</div><div class=\"value\">" << stats.activeUsers << "</div><div class=\"small\">Tracked by this watchdog instance</div></div>"
            << "<div class=\"card\"><div class=\"label\">Major Detections</div><div class=\"value\">" << stats.majorDetections << "</div><div class=\"small\">Mags expected 0.25 exactly</div></div>"
            << "<div class=\"card\"><div class=\"label\">Wrist Detections</div><div class=\"value\">" << stats.wristDetections << "</div><div class=\"small\">Out of configured wrist bounds</div></div>"
            << "</div>"
            << "<div class=\"grid\">"
            << "<div class=\"card alert\"><div class=\"label\">Live Mags</div><div class=\"value\">" << stats.magsValue << "</div><div class=\"small " << (stats.magsMajor ? "bad" : "ok") << "\">" << (stats.magsMajor ? "Major flag active" : "Normal") << "</div></div>"
            << "<div class=\"card alert\"><div class=\"label\">Live Wrist</div><div class=\"value\">" << stats.wristValue << "</div><div class=\"small " << (stats.wristOutOfBounds ? "warn" : "ok") << "\">" << (stats.wristOutOfBounds ? "Out of bounds" : "Normal") << "</div></div>"
            << "<div class=\"card\"><div class=\"label\">Bot Channel</div><div class=\"value small\">" << HtmlEscape(stats.botChannelId.empty() ? "Webhook fallback" : stats.botChannelId) << "</div><div class=\"small\">Panel URL: <a href=\"" << HtmlEscape(stats.panelUrl) << "\">" << HtmlEscape(stats.panelUrl) << "</a></div></div>"
            << "<div class=\"card\"><div class=\"label\">Uptime</div><div class=\"value\">" << stats.uptimeSeconds << "s</div><div class=\"small\">" << (stats.detectionInitialized ? "Detection initialized" : "Waiting for initialization") << "</div></div>"
            << "</div>"
            << "<div class=\"grid\">"
            << "<div class=\"card\"><div class=\"label\">Process State</div><div class=\"value\">" << (stats.processRunning ? "ONLINE" : "OFFLINE") << "</div><div class=\"small\">Target process status</div></div>"
            << "<div class=\"card\"><div class=\"label\">DLL Injection Detections</div><div class=\"value\">" << stats.injectionDetections << "</div><div class=\"small\">Suspicious external modules found</div></div>"
            << "<div class=\"card\"><div class=\"label\">Last Suspicious Module</div><div class=\"value small\">" << HtmlEscape(stats.suspiciousModulePath.empty() ? "None" : stats.suspiciousModulePath) << "</div><div class=\"small\">Game will be closed when triggered</div></div>"
            << "</div>"
            << "<div class=\"actions\">"
            << "<form method=\"POST\" action=\"/action/end-game\"><button class=\"btn btn-danger\" type=\"submit\">End Game Process</button></form>"
            << "</div>"
            << "<div class=\"card\"><div class=\"label\">Latest Log</div><div class=\"log\">" << HtmlEscape(stats.lastLogLine) << "</div></div>"
            << "</div></body></html>";
        return html.str();
    }

    std::vector<std::string> DiscoverPanelUrls(unsigned short port) {
        std::vector<std::string> urls;
        urls.push_back("http://127.0.0.1:" + std::to_string(port));

        char hostname[256] = {};
        if (gethostname(hostname, sizeof(hostname)) == SOCKET_ERROR) return urls;

        addrinfo hints = {};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;

        addrinfo* results = nullptr;
        if (getaddrinfo(hostname, nullptr, &hints, &results) != 0) return urls;

        for (addrinfo* ptr = results; ptr != nullptr; ptr = ptr->ai_next) {
            sockaddr_in* ipv4 = (sockaddr_in*)ptr->ai_addr;
            char ipString[INET_ADDRSTRLEN] = {};
            if (inet_ntop(AF_INET, &ipv4->sin_addr, ipString, sizeof(ipString))) {
                std::string url = "http://" + std::string(ipString) + ":" + std::to_string(port);
                bool exists = false;
                for (const std::string& existing : urls) {
                    if (existing == url) { exists = true; break; }
                }
                if (!exists) urls.push_back(url);
            }
        }

        freeaddrinfo(results);
        return urls;
    }

    void ServerLoop() {
        while (g_running.load()) {
            SOCKET clientSocket = accept(g_listenSocket, nullptr, nullptr);
            if (clientSocket == INVALID_SOCKET) {
                if (!g_running.load()) break;
                continue;
            }

            char buffer[4096] = {};
            int received = recv(clientSocket, buffer, sizeof(buffer) - 1, 0);
            if (received <= 0) {
                closesocket(clientSocket);
                continue;
            }

            std::string request(buffer, received);
            std::string method = "GET";
            std::string path = "/";
            const size_t firstSpace = request.find(' ');
            if (firstSpace != std::string::npos) {
                method = request.substr(0, firstSpace);
                const size_t secondSpace = request.find(' ', firstSpace + 1);
                if (secondSpace != std::string::npos) {
                    path = request.substr(firstSpace + 1, secondSpace - firstSpace - 1);
                }
            }

            const std::unordered_map<std::string, std::string> headers = ParseHeaders(request);
            const std::string cookieHeader = headers.count("cookie") ? headers.at("cookie") : "";

            if (path.rfind("/login", 0) == 0) {
                const std::string state = GenerateToken();
                {
                    std::lock_guard<std::mutex> lock(g_authMutex);
                    PruneExpiredAuthData();
                    g_pendingStates[state] = { time(nullptr) + STATE_LIFETIME_SECONDS };
                }

                const std::string authorizeUrl =
                    "https://discord.com/oauth2/authorize?client_id=" + UrlEncode(DISCORD_CLIENT_ID) +
                    "&response_type=code&redirect_uri=" + UrlEncode(GetDiscordRedirectUri()) +
                    "&scope=" + UrlEncode("identify guilds.members.read") +
                    "&state=" + UrlEncode(state);
                SendRedirect(clientSocket, authorizeUrl);
                closesocket(clientSocket);
                continue;
            }

            if (path.rfind("/logout", 0) == 0) {
                SendRedirect(clientSocket, "/", { std::string("Set-Cookie: ") + SESSION_COOKIE_NAME + "=; Path=/; Max-Age=0; HttpOnly; SameSite=Lax" });
                closesocket(clientSocket);
                continue;
            }

            if (path.rfind("/discord/callback", 0) == 0) {
                const std::unordered_map<std::string, std::string> params = ParseQueryParams(path);
                const std::string code = params.count("code") ? params.at("code") : "";
                const std::string state = params.count("state") ? params.at("state") : "";

                bool validState = false;
                {
                    std::lock_guard<std::mutex> lock(g_authMutex);
                    PruneExpiredAuthData();
                    auto it = g_pendingStates.find(state);
                    if (it != g_pendingStates.end()) {
                        validState = true;
                        g_pendingStates.erase(it);
                    }
                }

                if (!validState || code.empty()) {
                    SendResponse(clientSocket, "400 Bad Request", "text/html; charset=utf-8", "<html><body>Invalid Discord OAuth state.</body></html>");
                    closesocket(clientSocket);
                    continue;
                }

                std::string accessToken;
                std::string userId;
                std::string username;
                std::vector<std::string> roles;
                const bool tokenOk = ExchangeCodeForAccessToken(code, accessToken);
                const bool userOk = tokenOk && FetchDiscordIdentity(accessToken, userId, username);
                const bool memberOk = userOk && FetchDiscordMemberRoles(accessToken, roles);
                const bool allowed = memberOk && IsAuthorizedRole(roles);

                if (!allowed) {
                    SendResponse(clientSocket, "403 Forbidden", "text/html; charset=utf-8", BuildForbiddenHtml());
                    closesocket(clientSocket);
                    continue;
                }

                const std::string sessionId = GenerateToken();
                {
                    std::lock_guard<std::mutex> lock(g_authMutex);
                    g_sessions[sessionId] = { userId, username, time(nullptr) + SESSION_LIFETIME_SECONDS };
                }
                SendRedirect(clientSocket, "/", {
                    std::string("Set-Cookie: ") + SESSION_COOKIE_NAME + "=" + sessionId + "; Path=/; Max-Age=" + std::to_string(SESSION_LIFETIME_SECONDS) + "; HttpOnly; SameSite=Lax"
                });
                closesocket(clientSocket);
                continue;
            }

            SessionInfo session;
            if (!IsAuthenticated(cookieHeader, session)) {
                SendResponse(clientSocket, "200 OK", "text/html; charset=utf-8", BuildLoginHtml());
                closesocket(clientSocket);
                continue;
            }

            if (path == "/action/end-game" && method == "POST") {
                g_endGameRequested = true;
                SendRedirect(clientSocket, "/");
                closesocket(clientSocket);
                continue;
            }

            PanelStats snapshot;
            {
                std::lock_guard<std::mutex> lock(g_statsMutex);
                snapshot = g_stats;
            }

            if (path == "/stats") {
                SendResponse(clientSocket, "200 OK", "application/json; charset=utf-8", BuildStatsJson(snapshot));
            }
            else {
                SendResponse(clientSocket, "200 OK", "text/html; charset=utf-8", BuildDashboardHtml(snapshot));
            }

            closesocket(clientSocket);
        }
    }
}

bool AdminPanel::Start(unsigned short port) {
    if (g_running.load()) return true;

    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) return false;

    SOCKET serverSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (serverSocket == INVALID_SOCKET) {
        WSACleanup();
        return false;
    }

    const char yes = 1;
    setsockopt(serverSocket, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(serverSocket, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        closesocket(serverSocket);
        WSACleanup();
        return false;
    }

    if (listen(serverSocket, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(serverSocket);
        WSACleanup();
        return false;
    }

    g_listenSocket = serverSocket;
    g_port = port;
    g_panelUrls = DiscoverPanelUrls(port);
    g_running = true;
    g_serverThread = std::thread(ServerLoop);
    return true;
}

void AdminPanel::Stop() {
    if (!g_running.load()) return;

    g_running = false;
    if (g_listenSocket != INVALID_SOCKET) {
        closesocket(g_listenSocket);
        g_listenSocket = INVALID_SOCKET;
    }
    if (g_serverThread.joinable()) g_serverThread.join();
    WSACleanup();
}

void AdminPanel::UpdateStats(const PanelStats& stats) {
    std::lock_guard<std::mutex> lock(g_statsMutex);
    g_stats = stats;
}

std::vector<std::string> AdminPanel::GetPanelUrls() {
    return g_panelUrls;
}

std::string AdminPanel::GetPreferredPanelUrl() {
    if (!ADMIN_PANEL_PUBLIC_URL.empty()) return ADMIN_PANEL_PUBLIC_URL;
    if (!g_panelUrls.empty()) return g_panelUrls.front();
    return "";
}

bool AdminPanel::ConsumeEndGameRequest() {
    return g_endGameRequested.exchange(false);
}
