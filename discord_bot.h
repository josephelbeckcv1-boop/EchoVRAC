#pragma once
#include <string>

class DiscordBot {
public:
    static bool CreatePrivateUserChannel(const std::string& username, const std::string& userId, std::string& outChannelId);
    static bool SendChannelMessage(const std::string& channelId, const std::string& content);
};
