#include "discord_bot.h"
#include "config.h"
#include <Windows.h>
#include <winhttp.h>
#include <string>
#include <iostream>
#include <regex>
#include <cctype>
#include <chrono>
#include <thread>

#pragma comment(lib, "winhttp.lib")

static bool DiscordApiRequest(const std::wstring& method, const std::wstring& path,
    const std::string& body, std::string& response);

static std::chrono::steady_clock::time_point g_lastBotRequestTime;

static bool ReadHttpResponseBody(HINTERNET request, std::string& response) {
    response.clear();

    while (true) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request, &avail)) return false;
        if (avail == 0) break;

        std::string chunk(avail, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), avail, &read)) return false;
        chunk.resize(read);
        response += chunk;
    }

    return true;
}

static void ThrottleDiscordRequests() {
    const auto now = std::chrono::steady_clock::now();
    if (g_lastBotRequestTime.time_since_epoch().count() != 0) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_lastBotRequestTime);
        if (elapsed.count() < 1100) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1100 - elapsed.count()));
        }
    }
    g_lastBotRequestTime = std::chrono::steady_clock::now();
}

static int ParseRetryAfterMilliseconds(const std::string& response) {
    std::regex retryRegex("\"retry_after\"\\s*:\\s*([0-9]+(?:\\.[0-9]+)?)");
    std::smatch match;
    if (!std::regex_search(response, match, retryRegex) || match.size() < 2) return 0;

    const double retrySeconds = std::stod(match[1].str());
    return (int)(retrySeconds * 1000.0) + 250;
}

static std::string JsonEscape(const std::string& input) {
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

static std::string SanitizeChannelName(const std::string& username, const std::string& userId) {
    std::string sanitized;
    sanitized.reserve(username.size());

    for (unsigned char ch : username) {
        if (std::isalnum(ch)) {
            sanitized += (char)std::tolower(ch);
        }
        else if (ch == ' ' || ch == '-' || ch == '_') {
            if (sanitized.empty() || sanitized.back() != '-') sanitized += '-';
        }
    }

    while (!sanitized.empty() && sanitized.back() == '-') sanitized.pop_back();
    if (sanitized.empty()) sanitized = "user-" + userId;
    if (sanitized.size() > 90) sanitized.resize(90);
    return sanitized;
}

static bool TryFindExistingChannel(const std::string& channelName, std::string& outChannelId) {
    std::wstring path = L"/api/v10/guilds/" + std::wstring(GUILD_ID.begin(), GUILD_ID.end()) + L"/channels";
    std::string response;
    if (!DiscordApiRequest(L"GET", path, "", response)) return false;

    const std::string nameNeedle = "\"name\":\"" + channelName + "\"";
    size_t namePos = response.find(nameNeedle);
    while (namePos != std::string::npos) {
        const size_t objectStart = response.rfind('{', namePos);
        const size_t objectEnd = response.find('}', namePos);
        if (objectStart != std::string::npos && objectEnd != std::string::npos && objectEnd > objectStart) {
            const std::string objectText = response.substr(objectStart, objectEnd - objectStart + 1);
            std::regex idRegex("\"id\":\"(\\d+)\"");
            std::smatch match;
            if (std::regex_search(objectText, match, idRegex) && match.size() > 1) {
                outChannelId = match[1].str();
                std::cout << "[Bot] Reusing existing channel: " << channelName << " (ID: " << outChannelId << ")" << std::endl;
                return true;
            }
        }

        namePos = response.find(nameNeedle, namePos + nameNeedle.size());
    }

    return false;
}

static bool DiscordApiRequest(const std::wstring& method, const std::wstring& path,
    const std::string& body, std::string& response) {
    ThrottleDiscordRequests();

    HINTERNET session = WinHttpOpen(L"MemoryWatchdog/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (!session) return false;

    HINTERNET connect = WinHttpConnect(session, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connect) { WinHttpCloseHandle(session); return false; }

    HINTERNET request = WinHttpOpenRequest(connect, method.c_str(), path.c_str(), NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    if (!request) { WinHttpCloseHandle(connect); WinHttpCloseHandle(session); return false; }

    std::wstring authHeader = L"Authorization: Bot " + std::wstring(DISCORD_BOT_TOKEN.begin(), DISCORD_BOT_TOKEN.end()) + L"\r\n";
    std::wstring headers = authHeader + L"Content-Type: application/json\r\n";

    if (!WinHttpSendRequest(request, headers.c_str(), (DWORD)-1,
        (LPVOID)body.c_str(), (DWORD)body.size(), (DWORD)body.size(), 0)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
        return false;
    }

    if (!WinHttpReceiveResponse(request, NULL)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
        return false;
    }

    DWORD statusCode = 0, statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &statusCode, &statusSize, NULL);

    if (!ReadHttpResponseBody(request, response)) {
        WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
        return false;
    }

    WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);

    if (statusCode == 429) {
        const int retryMs = ParseRetryAfterMilliseconds(response);
        if (retryMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(retryMs));
            return DiscordApiRequest(method, path, body, response);
        }
    }

    if (statusCode < 200 || statusCode >= 300) {
        std::cerr << "[Bot] HTTP " << statusCode << " | " << response << std::endl;
        return false;
    }
    return true;
}

bool DiscordBot::CreatePrivateUserChannel(const std::string& username, const std::string& userId, std::string& outChannelId) {
    const std::string channelName = SanitizeChannelName(username, userId);
    if (TryFindExistingChannel(channelName, outChannelId)) return true;

    const unsigned long long allowMask = 1024ull + 2048ull + 65536ull; // VIEW_CHANNEL, SEND_MESSAGES, READ_MESSAGE_HISTORY
    const unsigned long long denyMask = 1024ull; // VIEW_CHANNEL

    std::string body =
        "{\"name\":\"" + JsonEscape(channelName) + "\","
        "\"type\":0,"
        "\"topic\":\"" + JsonEscape("Watchdog logs for " + username + " (" + userId + ")") + "\","
        "\"permission_overwrites\":["
        "{\"id\":\"" + JsonEscape(GUILD_ID) + "\",\"type\":0,\"deny\":\"" + std::to_string(denyMask) + "\"},"
        "{\"id\":\"" + JsonEscape(userId) + "\",\"type\":1,\"allow\":\"" + std::to_string(allowMask) + "\"}"
        "]}";
    std::wstring path = L"/api/v10/guilds/" + std::wstring(GUILD_ID.begin(), GUILD_ID.end()) + L"/channels";
    std::string response;

    if (!DiscordApiRequest(L"POST", path, body, response)) {
        std::cerr << "[Bot] Failed to create private channel." << std::endl;
        return false;
    }

    std::regex idRegex("\"id\":\"(\\d+)\"");
    std::smatch match;
    if (std::regex_search(response, match, idRegex) && match.size() > 1) {
        outChannelId = match[1].str();
        std::cout << "[Bot] Created locked channel: " << channelName << " (ID: " << outChannelId << ")" << std::endl;
        return true;
    }
    std::cerr << "[Bot] Could not parse channel ID: " << response << std::endl;
    return false;
}

bool DiscordBot::SendChannelMessage(const std::string& channelId, const std::string& content) {
    std::string body = "{\"content\":\"" + JsonEscape(content) + "\"}";
    std::wstring path = L"/api/v10/channels/" + std::wstring(channelId.begin(), channelId.end()) + L"/messages";
    std::string response;
    return DiscordApiRequest(L"POST", path, body, response);
}
