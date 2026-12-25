/* Copyright (C) 2019 Mr Goldberg
   This file is part of the Goldberg Emulator

   The Goldberg Emulator is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 3 of the License, or (at your option) any later version.

   The Goldberg Emulator is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the Goldberg Emulator; if not, see
   <http://www.gnu.org/licenses/>.  */

#ifndef __INCLUDED_WEBUI_SERVER_H__
#define __INCLUDED_WEBUI_SERVER_H__

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include "overlay/ui_shared_state.h"

struct mg_context;
struct mg_connection;

// Self-contained embedded web UI server (HTTP + WebSocket).
// It only talks to the rest of the emulator through the two callbacks below.
class WebUI_Server
{
public:
    struct Config
    {
        uint16_t port = 27860;
        bool bind_lan = false;
        std::string password{};
        std::string port_list{};
    };

    using SnapshotFn = std::function<std::string()>;
    using ActionFn = std::function<void(const UiAction&)>;
    using InfoFn = std::function<std::string()>;
    using IconFn = std::function<bool(const std::string& ach_name, bool earned, std::string& content_type, std::string& data)>;

    WebUI_Server(const Config& config, SnapshotFn snapshot_fn, ActionFn action_fn, InfoFn info_fn = nullptr, IconFn icon_fn = nullptr);
    ~WebUI_Server();

    WebUI_Server(const WebUI_Server&) = delete;
    WebUI_Server& operator=(const WebUI_Server&) = delete;

    bool start();
    void stop();
    bool running() const;
    uint16_t port() const;
    bool bind_lan() const;
    const std::string& password() const;
    bool used_ephemeral_fallback() const;
    // Wakes the broadcast loop immediately when shared UI state changed.
    void notify_state_changed();

private:
    using Clock = std::chrono::steady_clock;

    struct WsClientSlot
    {
        std::mutex io_mutex;
        mg_connection* conn{nullptr};
        bool authed{false};
        bool closed{false};
        Clock::time_point connected_at{};
    };

    struct LoginAttemptState
    {
        int failures{0};
        Clock::time_point lockout_until{};
        Clock::time_point last_failure{};
    };

    static int request_handler(mg_connection* conn, void* cbdata);
    static int ws_connect_handler(const mg_connection* conn, void* cbdata);
    static void ws_ready_handler(mg_connection* conn, void* cbdata);
    static int ws_data_handler(mg_connection* conn, int bits, char* data, size_t data_len, void* cbdata);
    static void ws_close_handler(const mg_connection* conn, void* cbdata);

    int handle_request(mg_connection* conn);
    void handle_ws_ready(mg_connection* conn);
    int handle_ws_data(mg_connection* conn, int bits, char* data, size_t data_len);
    void handle_ws_close(const mg_connection* conn);
    void broadcast_loop();
    void broadcast_state_once();
    bool send_ws(mg_connection* conn, const std::string& message);
    bool send_ws_slot(const std::shared_ptr<WsClientSlot>& slot, const std::string& message);
    std::shared_ptr<WsClientSlot> find_ws_slot(mg_connection* conn);
    bool check_token(const std::string& token);
    void revoke_token(const std::string& token);
    void purge_tokens_locked(Clock::time_point now);
    std::string create_token();
    bool check_password(const std::string& password) const;
    std::string generate_password();
    void send_http(mg_connection* conn, int status, const char* status_text, const std::string& content_type, const std::string& body,
                   const std::string& extra_headers = {});
    bool parse_and_post_action(const std::string& body, std::string& error);
    static std::string read_body(mg_connection* conn);

    Config config_;
    SnapshotFn snapshot_fn_;
    ActionFn action_fn_;
    InfoFn info_fn_;
    IconFn icon_fn_;

    mg_context* ctx_{};
    std::atomic<bool> active_{false};
    std::atomic<bool> ready_{false};
    std::atomic<uint16_t> actual_port_{0};
    std::atomic<bool> ephemeral_fallback_{false};
    std::thread broadcast_thread_;
    std::atomic<bool> stop_{false};
    std::mutex wake_mutex_;
    std::condition_variable wake_cv_;
    bool wake_requested_{false};

    mutable std::mutex auth_mutex_;
    std::unordered_map<std::string, Clock::time_point> tokens_;
    Clock::time_point last_token_cleanup_{};
    std::unordered_map<std::string, LoginAttemptState> login_attempts_;

    std::mutex ws_mutex_;
    std::unordered_map<mg_connection*, std::shared_ptr<WsClientSlot>> ws_clients_;
    std::string last_snapshot_{};
    bool have_last_snapshot_{false};
};

#endif // __INCLUDED_WEBUI_SERVER_H__
