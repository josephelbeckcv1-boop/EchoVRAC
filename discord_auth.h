#pragma once
#include <string>

struct DiscordUser {
    std::string id;
    std::string username;
    bool valid = false;
};

class DiscordAuth {
public:
    static DiscordUser Authenticate(const std::string& clientId, const std::string& clientSecret, int port);
};