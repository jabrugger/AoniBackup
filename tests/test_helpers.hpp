#pragma once

#include "core/crypto.hpp"
#include "core/models.hpp"
#include "core/notify.hpp"
#include "core/store.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <doctest/doctest.h>

#include <filesystem>
#include <string>

inline std::filesystem::path make_temp_dir(const std::string& tag) {
    namespace fs = std::filesystem;
    fs::path p = fs::temp_directory_path() /
                 aoni::utf8_to_wide("aoni_test_" + tag + "_" + aoni::generate_uuid_v4().substr(0, 8));
    fs::create_directories(p);
    return p;
}

inline std::string http_request_loopback(uint16_t port, const std::string& raw_req) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    REQUIRE(s != INVALID_SOCKET);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    REQUIRE(connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

    size_t sent = 0;
    while (sent < raw_req.size()) {
        int n = send(s, raw_req.data() + sent, static_cast<int>(raw_req.size() - sent), 0);
        REQUIRE(n > 0);
        sent += static_cast<size_t>(n);
    }

    std::string resp;
    char buf[4096];
    for (;;) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, buf + n);
    }
    closesocket(s);
    return resp;
}

inline void disable_test_notifications(aoni::Store& store) {
    aoni::NotificationConfig ncfg;
    ncfg.desktop_toast = false;
    ncfg.level = aoni::NotifyLevel::Never;
    ncfg.webhook_enabled = false;
    ncfg.webhook_url.clear();
    ncfg.webhook_auth_header.clear();
    aoni::save_notification_config(store, ncfg);
    auto check = aoni::load_notification_config(store);
    REQUIRE(!check.desktop_toast);
    REQUIRE(!check.webhook_enabled);
    REQUIRE(check.level == aoni::NotifyLevel::Never);
}
