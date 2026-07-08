#pragma once
#include <string>

class WebhookSender {
public:
    static bool SendAlert(const std::string& reason, float value);
};