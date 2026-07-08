#include "config.h"
#include "process_utils.h"
#include "memory_reader.h"
#include "webhook_sender.h"
#include "discord_auth.h"
#include "discord_bot.h"
#include "admin_panel.h"
#include <iostream>
#include <thread>
#include <chrono>
#include <fstream>
#include <ctime>
#include <cmath>
#include <vector>
#include <algorithm>

static bool g_useBot = false;
static std::string g_channelId;
static PanelStats g_panelStats;

static void PushPanelStats() {
    AdminPanel::UpdateStats(g_panelStats);
}

static bool IsNearZero(float value) {
    return std::fabs(value) <= INIT_ZERO_EPSILON;
}

static bool IsMagsOutOfBounds(float value) {
    return std::fabs(value - MAGS_EXPECTED) > MAGS_EPSILON;
}

static bool IsWristOutOfBounds(float value) {
    return value < WRIST_MIN || value > WRIST_MAX;
}

static bool IsOutsideRange(float value, float minValue, float maxValue) {
    return value < minValue || value > maxValue;
}

static bool IsNotExpected(float value, float expected, float epsilon) {
    return std::fabs(value - expected) > epsilon;
}

static std::string ToLowerCopy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return (char)std::tolower(ch);
    });
    return value;
}

static bool ContainsAllowedDllFragment(const std::string& modulePathLower) {
    for (const std::string& fragment : ALLOWED_EXTERNAL_DLL_PATH_FRAGMENTS) {
        if (fragment.empty()) continue;
        const std::string fragmentLower = ToLowerCopy(fragment);
        if (modulePathLower.find(fragmentLower) != std::string::npos) {
            return true;
        }
    }
    return false;
}

static bool FindSuspiciousModulePath(DWORD pid, std::string& suspiciousPath) {
    const std::vector<std::string> modulePaths = GetProcessModulePaths(pid);
    if (modulePaths.empty()) return false;

    const std::string gameModulePath = ToLowerCopy(modulePaths.front());
    std::string gameDirectory = gameModulePath;
    const size_t slashPos = gameDirectory.find_last_of("\\/");
    if (slashPos != std::string::npos) {
        gameDirectory = gameDirectory.substr(0, slashPos + 1);
    }

    for (size_t i = 1; i < modulePaths.size(); ++i) {
        const std::string modulePathLower = ToLowerCopy(modulePaths[i]);
        if (modulePathLower.rfind(gameDirectory, 0) == 0) continue;
        if (ContainsAllowedDllFragment(modulePathLower)) continue;

        suspiciousPath = modulePaths[i];
        return true;
    }

    return false;
}

static void Log(const std::string& msg, bool allowRemote = true) {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    std::string timeStr = std::ctime(&time);
    timeStr = timeStr.substr(0, timeStr.length() - 1);
    std::string line = "[" + timeStr + "] " + msg;
    std::cout << line << std::endl;
    std::ofstream log("watchdog.log", std::ios::app);
    if (log) log << line << "\n";
    g_panelStats.lastLogLine = line;
    PushPanelStats();

    if (allowRemote && g_useBot && !g_channelId.empty()) {
        DiscordBot::SendChannelMessage(g_channelId, line);
    }
}

int main() {
    const auto startTime = std::chrono::steady_clock::now();
    g_panelStats.processName = PROCESS_NAME;
    g_panelStats.processStatus = "Starting";
    g_panelStats.activeUsers = 0;
    if (AdminPanel::Start(ADMIN_PANEL_PORT)) {
        g_panelStats.panelUrl = AdminPanel::GetPreferredPanelUrl();
        if (g_panelStats.panelUrl.empty()) {
            const std::vector<std::string> urls = AdminPanel::GetPanelUrls();
            if (!urls.empty()) g_panelStats.panelUrl = urls.front();
        }
        PushPanelStats();
    }

    Log("[*] Memory Integrity Watchdog for " + PROCESS_NAME);
    if (!g_panelStats.panelUrl.empty()) {
        Log("[*] Admin panel live at " + g_panelStats.panelUrl, false);
    }

    // --- AUTHENTICATE ---
    g_panelStats.processStatus = "Authenticating with Discord";
    PushPanelStats();
    Log("[*] Authenticating with Discord...");
    DiscordUser user = DiscordAuth::Authenticate(DISCORD_CLIENT_ID, DISCORD_CLIENT_SECRET, DISCORD_AUTH_PORT);
    if (!user.valid) {
        g_panelStats.processStatus = "Discord auth failed";
        PushPanelStats();
        Log("[!] Discord auth failed. Exiting.");
        AdminPanel::Stop();
        return 1;
    }
    g_userId = user.id;
    g_username = user.username;
    g_panelStats.monitoredUserId = g_userId;
    g_panelStats.monitoredUsername = g_username;
    g_panelStats.activeUsers = 1;
    g_panelStats.processStatus = "Discord linked";
    PushPanelStats();
    Log("[*] Linked: " + g_username + " (ID: " + g_userId + ")");

    // --- CREATE BOT CHANNEL ---
    std::string channelId;
    bool useBot = false;
    if (!DISCORD_BOT_TOKEN.empty() && DISCORD_BOT_TOKEN != "PASTE_BOT_TOKEN_HERE" && !GUILD_ID.empty() && GUILD_ID != "PASTE_GUILD_ID_HERE") {
        g_panelStats.processStatus = "Preparing Discord bot channel";
        PushPanelStats();
        Log("[*] Creating bot channel...");
        if (DiscordBot::CreatePrivateUserChannel(g_username, g_userId, channelId)) {
            useBot = true;
            g_useBot = true;
            g_channelId = channelId;
            g_panelStats.botChannelId = channelId;
            g_panelStats.processStatus = "Bot channel ready";
            PushPanelStats();
            Log("[*] Bot channel ready: " + channelId);
            if (!g_panelStats.panelUrl.empty()) {
                DiscordBot::SendChannelMessage(channelId, "Admin panel ready: " + g_panelStats.panelUrl + " (LAN access from this PC/network)");
            }
        }
        else {
            g_panelStats.processStatus = "Bot channel failed, using webhook";
            PushPanelStats();
            Log("[!] Bot channel failed, falling back to webhook.");
        }
    }
    else {
        g_panelStats.processStatus = "Bot not configured, using webhook";
        PushPanelStats();
        Log("[*] Bot not configured, using webhook.");
    }

    // --- WAIT FOR PROCESS ---
    g_panelStats.processStatus = "Waiting for target process";
    PushPanelStats();
    Log("[*] Waiting for " + PROCESS_NAME + "...");
    DWORD pid = 0;
    uintptr_t baseAddress = 0;
    while (true) {
        pid = FindProcessId(PROCESS_NAME);
        if (pid != 0) {
            baseAddress = GetModuleBaseAddress(pid, PROCESS_NAME);
            if (baseAddress != 0) break;
        }
        Log("[*] Not found, retrying in 2s...");
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    g_panelStats.processStatus = "Target process found";
    PushPanelStats();
    Log("[*] PID: " + std::to_string(pid));
    Log("[*] Base: 0x" + std::to_string(baseAddress));

    // --- OPEN PROCESS ---
    g_panelStats.processStatus = "Opening process";
    PushPanelStats();
    Log("[*] Opening process...");
    MemoryReader reader(pid);
    if (!reader.IsValid()) {
        g_panelStats.processStatus = "OpenProcess failed";
        PushPanelStats();
        Log("[!] OpenProcess failed. Error: " + std::to_string(GetLastError()));
        Log("[!] Run as Administrator.");
        AdminPanel::Stop();
        return 1;
    }
    g_panelStats.processStatus = "Process opened";
    g_panelStats.processRunning = true;
    PushPanelStats();
    Log("[*] Process opened.");

    // --- TEST ALERT ---
    Log("[*] Sending test alert...");
    if (!useBot) {
        WebhookSender::SendAlert("Watchdog started - monitoring active", 0.0f);
    }

    // --- MONITOR ---
    g_panelStats.processStatus = "Monitoring";
    PushPanelStats();
    Log("[*] Monitoring...");
    auto lastWristAlert = std::chrono::steady_clock::now();
    auto lastMajorAlert = std::chrono::steady_clock::now();
    auto lastBackBoosterAlert = std::chrono::steady_clock::now();
    auto lastThrusterSingleAlert = std::chrono::steady_clock::now();
    auto lastThrusterDoubleAlert = std::chrono::steady_clock::now();
    auto lastStunRadiusAlert = std::chrono::steady_clock::now();
    auto lastStunRadius2Alert = std::chrono::steady_clock::now();
    const auto COOLDOWN = std::chrono::seconds(30);
    bool wristAlerted = false, majorAlerted = false;
    bool backBoosterAlerted = false, thrusterSingleAlerted = false, thrusterDoubleAlerted = false;
    bool stunRadiusAlerted = false, stunRadius2Alerted = false;
    bool detectionInitialized = false;
    const uintptr_t pnsradBaseAddress = GetModuleBaseAddress(pid, "pnsrad.DLL");
    const uintptr_t threadStackBase = GetPrimaryThreadStackBase(pid);

    while (true) {
        auto now = std::chrono::steady_clock::now();

        float magsValue = 0.0f;
        float wristValue = 0.0f;
        bool hasMags = reader.ReadFloatPointerChain(baseAddress, MAGS_BASE_OFFSET, MAGS_OFFSETS, magsValue);
        bool hasWrist = reader.ReadFloatRelative(baseAddress, ANGLE_OFFSET, wristValue);
        g_panelStats.processRunning = IsProcessRunning(pid);
        g_panelStats.magsValue = magsValue;
        g_panelStats.wristValue = wristValue;
        g_panelStats.uptimeSeconds = (unsigned long long)std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - startTime).count();

        if (!g_panelStats.processRunning) {
            g_panelStats.processStatus = "Target process exited";
            PushPanelStats();
            Log("[!] Target process exited.");
            AdminPanel::Stop();
            return 0;
        }

        if (AdminPanel::ConsumeEndGameRequest()) {
            Log("[!] Admin panel requested game shutdown.");
            if (TerminateProcessById(pid)) {
                g_panelStats.processRunning = false;
                g_panelStats.processStatus = "Game closed by admin panel";
                PushPanelStats();
                Log("[!] Game process terminated by admin panel.");
            }
            else {
                Log("[!] Failed to terminate game process from admin panel.");
            }
            AdminPanel::Stop();
            return 0;
        }

        std::string suspiciousModulePath;
        if (FindSuspiciousModulePath(pid, suspiciousModulePath)) {
            g_panelStats.injectionDetections++;
            g_panelStats.suspiciousModulePath = suspiciousModulePath;
            g_panelStats.processStatus = "Suspicious DLL detected";
            PushPanelStats();
            Log("[🚫] Suspicious module detected: " + suspiciousModulePath);
            if (TerminateProcessById(pid)) {
                g_panelStats.processRunning = false;
                PushPanelStats();
                Log("[🚫] Game closed due to suspicious DLL injection.");
            }
            else {
                Log("[!] Failed to close game after suspicious DLL detection.");
            }
            AdminPanel::Stop();
            return 0;
        }

        float backBoosterCooldown = 0.0f;
        if (threadStackBase != 0 &&
            reader.ReadFloatPointerPath(threadStackBase - THREADSTACK0_BASE_NEG_OFFSET, BACK_BOOSTER_COOLDOWN_OFFSETS, backBoosterCooldown) &&
            !IsNearZero(backBoosterCooldown)) {
            if (IsOutsideRange(backBoosterCooldown, BACK_BOOSTER_MIN, BACK_BOOSTER_MAX)) {
                if (!backBoosterAlerted || (now - lastBackBoosterAlert) > COOLDOWN) {
                    Log("[!] Back Booster Cooldown out of range: " + std::to_string(backBoosterCooldown));
                    lastBackBoosterAlert = now;
                    backBoosterAlerted = true;
                }
            }
            else backBoosterAlerted = false;
        }

        float thrusterSingle = 0.0f;
        if (threadStackBase != 0 &&
            reader.ReadFloatPointerPath(threadStackBase - THREADSTACK0_BASE_NEG_OFFSET, THRUSTER_MULTIPLIER_SINGLE_OFFSETS, thrusterSingle) &&
            !IsNearZero(thrusterSingle)) {
            if (IsNotExpected(thrusterSingle, THRUSTER_SINGLE_EXPECTED, THRUSTER_EPSILON)) {
                if (!thrusterSingleAlerted || (now - lastThrusterSingleAlert) > COOLDOWN) {
                    Log("[!] Thruster Multiplier Individual invalid: " + std::to_string(thrusterSingle));
                    lastThrusterSingleAlert = now;
                    thrusterSingleAlerted = true;
                }
            }
            else thrusterSingleAlerted = false;
        }

        float thrusterDouble = 0.0f;
        if (threadStackBase != 0 &&
            reader.ReadFloatPointerPath(threadStackBase - THREADSTACK0_BASE_NEG_OFFSET, THRUSTER_MULTIPLIER_DOUBLE_OFFSETS, thrusterDouble) &&
            !IsNearZero(thrusterDouble)) {
            if (IsNotExpected(thrusterDouble, THRUSTER_DOUBLE_EXPECTED, THRUSTER_EPSILON)) {
                if (!thrusterDoubleAlerted || (now - lastThrusterDoubleAlert) > COOLDOWN) {
                    Log("[!] Thruster Multiplier Double invalid: " + std::to_string(thrusterDouble));
                    lastThrusterDoubleAlert = now;
                    thrusterDoubleAlerted = true;
                }
            }
            else thrusterDoubleAlerted = false;
        }

        float stunRadius = 0.0f;
        if (pnsradBaseAddress != 0 &&
            reader.ReadFloatPointerChain(pnsradBaseAddress, STUN_RADIUS_MODULE_OFFSET, STUN_RADIUS_OFFSETS, stunRadius) &&
            !IsNearZero(stunRadius)) {
            if (IsOutsideRange(stunRadius, STUN_RADIUS_MIN, STUN_RADIUS_MAX)) {
                if (!stunRadiusAlerted || (now - lastStunRadiusAlert) > COOLDOWN) {
                    Log("[!] Stun Radius out of range: " + std::to_string(stunRadius));
                    lastStunRadiusAlert = now;
                    stunRadiusAlerted = true;
                }
            }
            else stunRadiusAlerted = false;
        }

        float stunRadius2 = 0.0f;
        if (reader.ReadFloatPointerChain(baseAddress, STUN_RADIUS2_OFFSET, { STUN_RADIUS2_INNER_OFFSET }, stunRadius2) &&
            !IsNearZero(stunRadius2)) {
            if (IsOutsideRange(stunRadius2, STUN_RADIUS2_MIN, STUN_RADIUS2_MAX)) {
                if (!stunRadius2Alerted || (now - lastStunRadius2Alert) > COOLDOWN) {
                    Log("[!] Stun Radius #2 out of range: " + std::to_string(stunRadius2));
                    lastStunRadius2Alert = now;
                    stunRadius2Alerted = true;
                }
            }
            else stunRadius2Alerted = false;
        }

        if (!detectionInitialized && hasMags && hasWrist) {
            if (!(IsNearZero(magsValue) && IsNearZero(wristValue))) {
                detectionInitialized = true;
                g_panelStats.detectionInitialized = true;
                PushPanelStats();
                Log("[*] Detection values initialized.");
            }
        }

        if (hasWrist && detectionInitialized) {
            if (IsWristOutOfBounds(wristValue)) {
                if (!wristAlerted || (now - lastWristAlert) > COOLDOWN) {
                    std::string msg = "⚠️ Wrist out of bounds: " + std::to_string(wristValue);
                    if (!useBot) WebhookSender::SendAlert("Wrist out of bounds", wristValue);
                    g_panelStats.wristDetections++;
                    Log("[⚠️] " + msg);
                    lastWristAlert = now; wristAlerted = true;
                }
            }
            else wristAlerted = false;
        }

        if (detectionInitialized && hasMags && hasWrist) {
            const bool magsMajor = IsMagsOutOfBounds(magsValue);
            const bool wristMajor = IsWristOutOfBounds(wristValue);
            g_panelStats.magsMajor = magsMajor;
            g_panelStats.wristOutOfBounds = wristMajor;
            if (magsMajor) {
                if (!majorAlerted || (now - lastMajorAlert) > COOLDOWN) {
                    std::string msg =
                        "🚨 MAJOR DETECTION: mags expected " + std::to_string(MAGS_EXPECTED) +
                        " but got " + std::to_string(magsValue);
                    if (wristMajor) {
                        msg += " | wrist also out of bounds: " + std::to_string(wristValue);
                    }
                    if (!useBot) WebhookSender::SendAlert("Major mags detection", magsValue);
                    g_panelStats.majorDetections++;
                    Log("[🚨] " + msg);
                    lastMajorAlert = now; majorAlerted = true;
                }
            }
            else {
                majorAlerted = false;
            }
        }

        PushPanelStats();

        std::this_thread::sleep_for(std::chrono::milliseconds((int)CHECK_INTERVAL_MS));
    }

    AdminPanel::Stop();
    return 0;
}
