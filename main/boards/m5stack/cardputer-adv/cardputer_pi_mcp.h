/*
 * @Author: 孙士杰 <static_ssj@outlook.com>
 * @Date: 2026-12-24 18:44:37 +08:00
 * @Description: Cardputer-Adv 小智语音控制树莓派 5 的 MCP 工具桥接客户端接口
 * Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.
 */

#ifndef CARDPUTER_PI_MCP_H
#define CARDPUTER_PI_MCP_H

#include "display/lcd_display.h"
#include "mcp_server.h"

#include <mutex>
#include <string>

class CardputerPiMcp {
public:
    static constexpr const char* kDefaultHost = "192.168.5.15";
    static constexpr int kDefaultPort = 8765;

    explicit CardputerPiMcp(LcdDisplay* display);

    // Load persisted host/port from NVS and register self.pi.* MCP tools
    void Initialize();

private:
    LcdDisplay* display_ = nullptr;
    mutable std::mutex config_mutex_;
    std::string host_;
    int port_ = kDefaultPort;

    std::string BuildUrl(const char* path) const;
    ToolResult RequestJson(const char* method, const char* path, const std::string& body,
                           int timeout_ms);
    void ShowToast(const std::string& text);
};

#endif  // CARDPUTER_PI_MCP_H
