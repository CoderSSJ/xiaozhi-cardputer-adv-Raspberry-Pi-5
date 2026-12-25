/*
 * @Author: 孙士杰 <static_ssj@outlook.com>
 * @Date: 2026-12-24 18:44:37 +08:00
 * @Description: Cardputer-Adv 小智语音控制树莓派 5 的 MCP 工具实现（局域网 HTTP JSON 桥接）
 * Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.
 */

#include "cardputer_pi_mcp.h"

#include "application.h"
#include "board.h"
#include "settings.h"

#include <esp_log.h>
#include <sdkconfig.h>

#include <algorithm>
#include <cstdio>

#define TAG "CardputerPiMcp"

namespace {
constexpr size_t kMaxResponseBytes = 2048;

bool IsSafeHostString(const std::string& host) {
    if (host.empty() || host.size() > 64) {
        return false;
    }
    return std::all_of(host.begin(), host.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               c == '.' || c == '-';
    });
}
}  // namespace

CardputerPiMcp::CardputerPiMcp(LcdDisplay* display) : display_(display), host_(kDefaultHost) {}

std::string CardputerPiMcp::BuildUrl(const char* path) const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return "http://" + host_ + ":" + std::to_string(port_) + path;
}

void CardputerPiMcp::ShowToast(const std::string& text) {
    if (display_ == nullptr) {
        return;
    }
    Application::GetInstance().Schedule([this, text]() {
        if (display_ != nullptr) {
            display_->ShowNotification(text, 1800);
        }
    });
}

ToolResult CardputerPiMcp::RequestJson(const char* method, const char* path,
                                       const std::string& body, int timeout_ms) {
    auto network = Board::GetInstance().GetNetwork();
    auto http = network ? network->CreateHttp(3) : nullptr;
    if (!http) {
        return std::unexpected("Network unavailable on Cardputer-Adv");
    }

    const std::string url = BuildUrl(path);
    http->SetTimeout(timeout_ms);
    if (!body.empty()) {
        http->SetHeader("Content-Type", "application/json");
        http->SetContent(std::string(body));
    }

    if (auto opened = http->Open(method, url); !opened) {
        ESP_LOGW(TAG, "HTTP %s %s open failed: %s", method, url.c_str(),
                 opened.error().ToString().c_str());
        return std::unexpected("Cannot reach Raspberry Pi at " + url + ": " +
                               opened.error().ToString());
    }

    auto status = http->GetStatusCode();
    if (!status) {
        http->Close();
        return std::unexpected("Failed to read Raspberry Pi HTTP status: " +
                               status.error().ToString());
    }

    std::string response = http->ReadAll();
    http->Close();

    if (response.size() > kMaxResponseBytes) {
        response.resize(kMaxResponseBytes);
    }
    if (*status < 200 || *status >= 300) {
        return std::unexpected("Raspberry Pi HTTP " + std::to_string(*status) + ": " + response);
    }

    cJSON* parsed = cJSON_Parse(response.c_str());
    if (parsed != nullptr) {
        return parsed;
    }
    return response;
}

void CardputerPiMcp::Initialize() {
    {
        Settings settings("cardputer");
        std::lock_guard<std::mutex> lock(config_mutex_);
        std::string saved_host = settings.GetString("pi_host", kDefaultHost);
        host_ = IsSafeHostString(saved_host) ? saved_host : kDefaultHost;
        int saved_port = settings.GetInt("pi_port", kDefaultPort);
        port_ = (saved_port >= 1 && saved_port <= 65535) ? saved_port : kDefaultPort;
    }

    auto& mcp = McpServer::GetInstance();

    // 1. Raspberry Pi live hardware/system status
    mcp.AddTool(
        "self.pi.get_status",
        "Get real-time status of the paired Raspberry Pi 5: CPU temperature, load average, "
        "memory usage, disk usage, uptime, hostname, IP address, and Wi-Fi signal.",
        PropertyList(),
        [this](const PropertyList&) -> ToolResult {
#ifdef CONFIG_LANGUAGE_ZH_CN
            ShowToast("树莓派: 查询状态");
#else
            ShowToast("Pi: Checking status");
#endif
            return RequestJson("GET", "/api/status", "", 5000);
        });

    // 2. Execute shell command on Raspberry Pi 5
    mcp.AddTool(
        "self.pi.run_command",
        "Run a shell command on the paired Raspberry Pi 5 and return exit code, stdout, and "
        "stderr. Use for checking files, services, docker, network, or running user scripts.",
        PropertyList({
            Property("command", kPropertyTypeString),
            Property("timeout_sec", kPropertyTypeInteger, 10, 1, 30),
        }),
        [this](const PropertyList& props) -> ToolResult {
            std::string cmd = props["command"].value<std::string>();
            int timeout_sec = props["timeout_sec"].value<int>();
            if (cmd.empty()) {
                return std::unexpected("command must not be empty");
            }

            CJsonUniquePtr req(cJSON_CreateObject());
            if (!req) {
                return std::unexpected("Out of memory");
            }
            cJSON_AddStringToObject(req.get(), "command", cmd.c_str());
            cJSON_AddNumberToObject(req.get(), "timeout_sec", timeout_sec);
            CJsonStringUniquePtr payload(cJSON_PrintUnformatted(req.get()));
            if (!payload) {
                return std::unexpected("Failed to serialize JSON");
            }

#ifdef CONFIG_LANGUAGE_ZH_CN
            ShowToast("树莓派: 执行命令");
#else
            ShowToast("Pi: Running cmd");
#endif
            return RequestJson("POST", "/api/command", payload.get(), (timeout_sec + 4) * 1000);
        });

    // 3. Raspberry Pi local Markdown notes / memo manager
    mcp.AddTool(
        "self.pi.notes",
        "Manage personal Markdown notes stored on the Raspberry Pi 5 (~/xiaozhi_notes.md). "
        "action must be 'add', 'list', 'search', or 'clear'. Provide 'content' for 'add' or "
        "'search'.",
        PropertyList({
            Property("action", kPropertyTypeString),
            Property("content", kPropertyTypeString, std::string("")),
        }),
        [this](const PropertyList& props) -> ToolResult {
            std::string action = props["action"].value<std::string>();
            std::string content = props["content"].value<std::string>();
            if (action != "add" && action != "list" && action != "search" && action != "clear") {
                return std::unexpected("Invalid action. Use 'add', 'list', 'search', or 'clear'.");
            }

            CJsonUniquePtr req(cJSON_CreateObject());
            if (!req) {
                return std::unexpected("Out of memory");
            }
            cJSON_AddStringToObject(req.get(), "action", action.c_str());
            cJSON_AddStringToObject(req.get(), "content", content.c_str());
            CJsonStringUniquePtr payload(cJSON_PrintUnformatted(req.get()));
            if (!payload) {
                return std::unexpected("Failed to serialize JSON");
            }

#ifdef CONFIG_LANGUAGE_ZH_CN
            ShowToast("树莓派: 备忘录");
#else
            ShowToast("Pi: Notes");
#endif
            return RequestJson("POST", "/api/notes", payload.get(), 5000);
        });

    // 4. Power & systemd service control
    mcp.AddTool(
        "self.pi.power",
        "Control Raspberry Pi 5 power or restart a systemd service. action must be "
        "'service_restart', 'reboot', or 'shutdown'. When action is 'service_restart', pass "
        "'service' name.",
        PropertyList({
            Property("action", kPropertyTypeString),
            Property("service", kPropertyTypeString, std::string("")),
        }),
        [this](const PropertyList& props) -> ToolResult {
            std::string action = props["action"].value<std::string>();
            std::string service = props["service"].value<std::string>();
            if (action != "service_restart" && action != "reboot" && action != "shutdown") {
                return std::unexpected(
                    "Invalid action. Use 'service_restart', 'reboot', or 'shutdown'.");
            }
            if (action == "service_restart" && service.empty()) {
                return std::unexpected("service name is required for service_restart");
            }

            CJsonUniquePtr req(cJSON_CreateObject());
            if (!req) {
                return std::unexpected("Out of memory");
            }
            cJSON_AddStringToObject(req.get(), "action", action.c_str());
            cJSON_AddStringToObject(req.get(), "service", service.c_str());
            CJsonStringUniquePtr payload(cJSON_PrintUnformatted(req.get()));
            if (!payload) {
                return std::unexpected("Failed to serialize JSON");
            }

#ifdef CONFIG_LANGUAGE_ZH_CN
            ShowToast("树莓派: 系统控制");
#else
            ShowToast("Pi: Power ctrl");
#endif
            return RequestJson("POST", "/api/power", payload.get(), 8000);
        });

    // 5. Configure or query Raspberry Pi IP/port (persisted in NVS)
    mcp.AddTool(
        "self.pi.set_host",
        "Update or inspect the paired Raspberry Pi 5 IP address and port (saved across reboots). "
        "Leave 'host' empty to query current configuration.",
        PropertyList({
            Property("host", kPropertyTypeString, std::string("")),
            Property("port", kPropertyTypeInteger, 0, 0, 65535),
        }),
        [this](const PropertyList& props) -> ToolResult {
            std::string new_host = props["host"].value<std::string>();
            int new_port = props["port"].value<int>();

            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                if (!new_host.empty()) {
                    if (!IsSafeHostString(new_host)) {
                        return std::unexpected("Invalid host/IP format: " + new_host);
                    }
                    host_ = new_host;
                }
                if (new_port > 0) {
                    port_ = new_port;
                }
                if (!new_host.empty() || new_port > 0) {
                    Settings settings("cardputer", true);
                    settings.SetString("pi_host", host_);
                    settings.SetInt("pi_port", port_);
                }
            }

            cJSON* root = cJSON_CreateObject();
            if (!root) {
                return std::unexpected("Out of memory");
            }
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                cJSON_AddStringToObject(root, "host", host_.c_str());
                cJSON_AddNumberToObject(root, "port", port_);
                std::string url = "http://" + host_ + ":" + std::to_string(port_);
                cJSON_AddStringToObject(root, "endpoint", url.c_str());
            }
            return root;
        });

    ESP_LOGI(TAG, "Registered Raspberry Pi MCP tools (endpoint=%s)", BuildUrl("").c_str());
}
