#pragma once
#include <string>
#include <vector>

inline const std::string PROCESS_NAME = "echovr.exe";

// Discord OAuth2
inline const std::string DISCORD_CLIENT_ID = "1524521796391403611";
inline const std::string DISCORD_CLIENT_SECRET = "2jCbbs-SlxHdtd1vnGRet8G9bjRxpTZC";
inline const int DISCORD_AUTH_PORT = 54719;

// Discord Bot Token (from Developer Portal → Bot → Reset Token)
// PASTE YOUR BOT TOKEN HERE
inline const std::string DISCORD_BOT_TOKEN = "MTUyNDUyMTc5NjM5MTQwMzYxMQ.GVVqO7.19NTj6wQ7kat_8o2OY06kbbUDZ9fSvRbQMF8hk";

// Your Discord server (guild) ID where the bot will create channels
// Right-click server name → Copy Server ID (Developer Mode must be on)
inline const std::string GUILD_ID = "1524513523852378132";

// Fallback webhook
inline const std::string WEBHOOK_URL = "https://discord.com/api/webhooks/1524516879769800796/gSTynz2jKgdLpenPa_1TMuV0pYq8HKFHC5swjouLP_pmXf9JxVPa5u5ZDRIuMC5N6tBO";
inline const std::string ADMIN_PANEL_PUBLIC_URL = "https://flagstick-sauciness-enclose.ngrok-free.dev";
inline const std::string DISCORD_AUTH_CACHE_FILE = "discord_auth_cache.txt";
inline const std::vector<std::string> ALLOWED_ADMIN_ROLE_IDS = {
    "1524523199579029524",
    "1524548985485000854"
};

// Runtime globals
inline std::string g_userId;
inline std::string g_username;

// Mags pointer chain
inline const uintptr_t MAGS_BASE_OFFSET = 0x20D2A28;
inline const std::vector<uintptr_t> MAGS_OFFSETS = { 0x78, 0x38, 0x180, 0x3E0, 0xAC0, 0x390, 0x728 };

// Angle
inline const uintptr_t ANGLE_OFFSET = 0x20C84CC;
inline const uintptr_t STUN_RADIUS2_OFFSET = 0x20D3450;
inline const uintptr_t STUN_RADIUS2_INNER_OFFSET = 0x38;
inline const uintptr_t STUN_RADIUS_MODULE_OFFSET = 0x003765F0;

inline const uintptr_t THREADSTACK0_BASE_NEG_OFFSET = 0x2B0;
inline const std::vector<uintptr_t> BACK_BOOSTER_COOLDOWN_OFFSETS = { 0x9B8, 0x270, 0x210, 0x0, 0x8, 0xEF0 };
inline const std::vector<uintptr_t> THRUSTER_MULTIPLIER_SINGLE_OFFSETS = { 0x9B8, 0x270, 0x210, 0x0, 0x10, 0xF18 };
inline const std::vector<uintptr_t> THRUSTER_MULTIPLIER_DOUBLE_OFFSETS = { 0x9B8, 0x270, 0x210, 0x0, 0x20, 0xEA4 };
inline const std::vector<uintptr_t> STUN_RADIUS_OFFSETS = { 0x610, 0x2A0, 0x230, 0xE8, 0x618, 0x108, 0x2DC };

inline const float MAGS_EXPECTED = 0.25f;
inline const float MAGS_EPSILON = 0.0001f;
inline const float WRIST_MIN = -45.0f;
inline const float WRIST_MAX = 45.0f;
inline const float BACK_BOOSTER_MIN = 48.0f;
inline const float BACK_BOOSTER_MAX = 52.0f;
inline const float THRUSTER_SINGLE_EXPECTED = 1.5f;
inline const float THRUSTER_DOUBLE_EXPECTED = 2.0f;
inline const float THRUSTER_EPSILON = 0.0001f;
inline const float STUN_RADIUS_MIN = 0.05f;
inline const float STUN_RADIUS_MAX = 0.06f;
inline const float STUN_RADIUS2_MIN = 0.145f;
inline const float STUN_RADIUS2_MAX = 0.155f;
inline const float INIT_ZERO_EPSILON = 0.0001f;
inline const unsigned short ADMIN_PANEL_PORT = 8080;
inline const std::vector<std::string> ALLOWED_EXTERNAL_DLL_PATH_FRAGMENTS = {
    "\\windows\\",
    "\\program files\\echovr\\",
    "\\echovr\\",
    "\\program files\\meta horizon\\",
    "\\oculus-runtime\\",
    "\\oculus\\",
    "\\appdata\\local\\medal\\",
    "\\medal\\hookdll\\"
};
inline const double CHECK_INTERVAL_MS = 500.0;
