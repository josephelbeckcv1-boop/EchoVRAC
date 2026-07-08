#pragma once

#include <string>
#include <vector>

struct PanelStats {
    std::string monitoredUserId;
    std::string monitoredUsername;
    std::string processName;
    std::string processStatus;
    std::string botChannelId;
    std::string panelUrl;
    std::string lastLogLine;
    float magsValue = 0.0f;
    float wristValue = 0.0f;
    bool detectionInitialized = false;
    bool magsMajor = false;
    bool wristOutOfBounds = false;
    bool processRunning = false;
    unsigned long long uptimeSeconds = 0;
    int activeUsers = 0;
    int wristDetections = 0;
    int majorDetections = 0;
    int injectionDetections = 0;
    std::string suspiciousModulePath;
};

class AdminPanel {
public:
    static bool Start(unsigned short port);
    static void Stop();
    static void UpdateStats(const PanelStats& stats);
    static std::vector<std::string> GetPanelUrls();
    static std::string GetPreferredPanelUrl();
    static bool ConsumeEndGameRequest();
};
