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

#include "webui/webui_server.h"

#include "overlay/utf8_utils.h"
#include "civetweb/civetweb.h"
#include "webui/webui_assets.h"

#include "json/json.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <exception>
#include <random>
#include <vector>

using nlohmann::json;

namespace {

constexpr uint16_t kDefaultPort = 0;
constexpr size_t kMaxBodySize = 16 * 1024;
constexpr auto kTokenLifetime = std::chrono::hours(24);
constexpr auto kAuthTimeout = std::chrono::seconds(10);
constexpr auto kTokenCleanupInterval = std::chrono::minutes(1);
constexpr auto kLoginWindow = std::chrono::minutes(5);
constexpr auto kLoginStateTtl = std::chrono::hours(1);
constexpr size_t kMaxTrackedLoginClients = 256;

std::string json_error(const std::string& message)
{
    json j;
    j["error"] = message;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}
} // namespace

WebUI_Server::WebUI_Server(const Config& config, SnapshotFn snapshot_fn, ActionFn action_fn, InfoFn info_fn, IconFn icon_fn)
    : config_(config),
      snapshot_fn_(std::move(snapshot_fn)),
      action_fn_(std::move(action_fn)),
      info_fn_(std::move(info_fn)),
      icon_fn_(std::move(icon_fn))
{
    if (config_.password.empty()) {
        config_.password = generate_password();
    }
}

WebUI_Server::~WebUI_Server()
{
    stop();
}

bool WebUI_Server::running() const
{
    return active_.load(std::memory_order_relaxed);
}

uint16_t WebUI_Server::port() const
{
    return actual_port_.load(std::memory_order_acquire);
}

bool WebUI_Server::bind_lan() const
{
    return config_.bind_lan;
}

const std::string& WebUI_Server::password() const
{
    return config_.password;
}

bool WebUI_Server::used_ephemeral_fallback() const
{
    return ephemeral_fallback_.load(std::memory_order_acquire);
}

void WebUI_Server::notify_state_changed()
{
    {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        wake_requested_ = true;
    }
    wake_cv_.notify_one();
}

std::string WebUI_Server::generate_password()
{
    static const char alphabet[] =
        "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    std::random_device rd;
    std::seed_seq seed{rd(), rd(), rd(), rd(),
                       static_cast<unsigned>(std::chrono::steady_clock::now().time_since_epoch().count())};
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<size_t> dist(0, sizeof(alphabet) - 2);
    std::string password;
    password.reserve(12);
    for (int i = 0; i < 12; ++i) {
        password.push_back(alphabet[dist(rng)]);
    }
    return password;
}

std::string WebUI_Server::create_token()
{
    std::random_device rd;
    std::seed_seq seed{rd(), rd(), rd(), rd(),
                       static_cast<unsigned>(std::chrono::steady_clock::now().time_since_epoch().count())};
    std::mt19937_64 rng(seed);
    static const char hex[] = "0123456789abcdef";
    std::string token;
    token.reserve(48);
    for (int i = 0; i < 48; ++i) {
        token.push_back(hex[rng() & 0xf]);
    }
    return token;
}

bool WebUI_Server::check_password(const std::string& password) const
{
    const std::string& expected = config_.password;
    size_t n = std::max(expected.size(), password.size());
    unsigned char diff = static_cast<unsigned char>(expected.size() ^ password.size());
    for (size_t i = 0; i < n; ++i) {
        unsigned char a = i < expected.size() ? static_cast<unsigned char>(expected[i]) : 0;
        unsigned char b = i < password.size() ? static_cast<unsigned char>(password[i]) : 0;
        diff |= a ^ b;
    }
    return diff == 0;
}

void WebUI_Server::purge_tokens_locked(Clock::time_point now)
{
    for (auto it = tokens_.begin(); it != tokens_.end();) {
        if (it->second <= now) {
            it = tokens_.erase(it);
        } else {
            ++it;
        }
    }
    last_token_cleanup_ = now;
}

bool WebUI_Server::check_token(const std::string& token)
{
    if (token.empty()) return false;
    std::lock_guard<std::mutex> lock(auth_mutex_);
    auto now = Clock::now();
    if (last_token_cleanup_.time_since_epoch().count() == 0 ||
        now - last_token_cleanup_ >= kTokenCleanupInterval ||
        tokens_.size() > 64) {
        purge_tokens_locked(now);
    }
    auto it = tokens_.find(token);
    if (it == tokens_.end()) return false;
    if (it->second <= now) {
        tokens_.erase(it);
        return false;
    }
    return true;
}

void WebUI_Server::revoke_token(const std::string& token)
{
    if (token.empty()) return;
    std::lock_guard<std::mutex> lock(auth_mutex_);
    tokens_.erase(token);
}

bool WebUI_Server::start()
{
    if (ctx_) return true;

    ready_.store(false, std::memory_order_release);
    ephemeral_fallback_.store(false, std::memory_order_release);
    const char* bind_addr = config_.bind_lan ? "0.0.0.0" : "127.0.0.1";
    auto try_start = [this, bind_addr](uint16_t port) -> bool {
        char port_str[64]{};
        snprintf(port_str, sizeof(port_str), "%s:%u", bind_addr, static_cast<unsigned>(port));
        const char* options[] = {
            "listening_ports", port_str,
            "num_threads", "4",
            "enable_websocket_ping_pong", "yes",
            nullptr
        };
        struct mg_callbacks callbacks{};
        mg_context* new_ctx = mg_start(&callbacks, this, options);
        if (!new_ctx) return false;
        ctx_ = new_ctx;

        mg_set_request_handler(ctx_, "/", &WebUI_Server::request_handler, this);
        mg_set_websocket_handler(ctx_, "/ws",
                                 &WebUI_Server::ws_connect_handler,
                                 &WebUI_Server::ws_ready_handler,
                                 &WebUI_Server::ws_data_handler,
                                 &WebUI_Server::ws_close_handler,
                                 this);

        struct mg_server_port ports[4]{};
        int count = mg_get_server_ports(ctx_, 4, ports);
        uint16_t bound_port = 0;
        for (int i = 0; i < count; ++i) {
            if (ports[i].port > 0) {
                bound_port = static_cast<uint16_t>(ports[i].port);
                break;
            }
        }
        if (bound_port == 0) {
            bound_port = port;
        }
        actual_port_.store(bound_port, std::memory_order_release);
        return true;
    };

    std::vector<uint16_t> candidates;
    if (!config_.port_list.empty()) {
        size_t start = 0;
        while (start < config_.port_list.size()) {
            size_t end = config_.port_list.find_first_of(",; ", start);
            if (end == std::string::npos) end = config_.port_list.size();
            std::string token = config_.port_list.substr(start, end - start);
            start = end + 1;
            if (token.empty()) continue;
            size_t dash = token.find('-');
            auto parse_port = [](const std::string& s, unsigned long& out) -> bool {
                if (s.empty()) return false;
                char* endp = nullptr;
                out = strtoul(s.c_str(), &endp, 10);
                return endp && *endp == '\0' && out > 0 && out <= 65535;
            };
            unsigned long first = 0, last = 0;
            if (dash != std::string::npos) {
                if (parse_port(token.substr(0, dash), first) && parse_port(token.substr(dash + 1), last) && first <= last) {
                    for (unsigned long p = first; p <= last; ++p) {
                        candidates.push_back(static_cast<uint16_t>(p));
                    }
                }
            } else if (parse_port(token, first)) {
                candidates.push_back(static_cast<uint16_t>(first));
            }
        }
    } else if (config_.port > 0) {
        for (unsigned p = config_.port; p <= 65535 && p < static_cast<unsigned>(config_.port) + 100; ++p) {
            candidates.push_back(static_cast<uint16_t>(p));
        }
    }
    bool started = false;
    for (uint16_t p : candidates) {
        if (try_start(p)) {
            started = true;
            break;
        }
    }
    if (!started) {
        if (!try_start(kDefaultPort)) {
            return false;
        }
        if (!candidates.empty()) {
            ephemeral_fallback_.store(true, std::memory_order_release);
            fprintf(stderr, "[webui] all configured ports are busy, falling back to an ephemeral port\n");
        }
    }

    stop_.store(false);
    active_.store(true, std::memory_order_relaxed);
    ready_.store(true, std::memory_order_release);
    broadcast_thread_ = std::thread([this]() { broadcast_loop(); });
    fprintf(stderr, "[webui] listening on %s:%u\n", bind_addr, static_cast<unsigned>(port()));
    return true;
}

void WebUI_Server::stop()
{
    if (!ctx_) return;
    ready_.store(false, std::memory_order_release);
    active_.store(false, std::memory_order_relaxed);
    stop_.store(true);
    wake_cv_.notify_all();
    if (broadcast_thread_.joinable()) {
        broadcast_thread_.join();
    }
    mg_stop(ctx_);
    ctx_ = nullptr;
    actual_port_.store(0, std::memory_order_release);
    ephemeral_fallback_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        ws_clients_.clear();
        have_last_snapshot_ = false;
    }
    {
        std::lock_guard<std::mutex> lock(auth_mutex_);
        tokens_.clear();
        login_attempts_.clear();
    }
}


std::string WebUI_Server::read_body(mg_connection* conn)
{
    const struct mg_request_info* ri = mg_get_request_info(conn);
    if (!ri || ri->content_length <= 0 || static_cast<size_t>(ri->content_length) > kMaxBodySize) {
        return {};
    }
    const size_t expected = static_cast<size_t>(ri->content_length);
    std::string body(expected, '\0');
    size_t total = 0;
    while (total < expected) {
        int got = mg_read(conn, body.data() + total, expected - total);
        if (got <= 0) break;
        total += static_cast<size_t>(got);
    }
    body.resize(total);
    return body;
}

void WebUI_Server::send_http(mg_connection* conn, int status, const char* status_text, const std::string& content_type, const std::string& body,
                             const std::string& extra_headers)
{
    const struct mg_request_info* ri = mg_get_request_info(conn);
    const bool is_head = ri && ri->request_method && strcmp(ri->request_method, "HEAD") == 0;
    const bool has_cache_control = extra_headers.find("Cache-Control:") != std::string::npos;
    mg_printf(conn,
              "HTTP/1.1 %d %s\r\n"
              "Content-Type: %s\r\n"
              "Content-Length: %zu\r\n"
              "%s"
              "%s"
              "X-Content-Type-Options: nosniff\r\n"
              "X-Frame-Options: DENY\r\n"
              "Content-Security-Policy: default-src 'self'; script-src 'self' 'unsafe-eval'; img-src 'self' data:; style-src 'self' 'unsafe-inline'; frame-ancestors 'none'\r\n"
              "Connection: close\r\n\r\n",
              status, status_text, content_type.c_str(), body.size(),
              has_cache_control ? "" : "Cache-Control: no-store, no-cache, must-revalidate\r\nPragma: no-cache\r\nExpires: 0\r\n",
              extra_headers.c_str());
    if (!is_head && !body.empty()) {
        mg_write(conn, body.data(), body.size());
    }
}

int WebUI_Server::request_handler(mg_connection* conn, void* cbdata)
{
    auto* self = static_cast<WebUI_Server*>(cbdata);
    if (!self) return 1;
    try {
        return self->handle_request(conn);
    } catch (const std::exception& e) {
        fprintf(stderr, "[webui] request handler exception: %s\n", e.what());
        self->send_http(conn, 500, "Internal Server Error", "application/json", json_error("internal error"));
        return 1;
    } catch (...) {
        fprintf(stderr, "[webui] request handler unknown exception\n");
        self->send_http(conn, 500, "Internal Server Error", "application/json", json_error("internal error"));
        return 1;
    }
}

int WebUI_Server::handle_request(mg_connection* conn)
{
    const struct mg_request_info* ri = mg_get_request_info(conn);
    if (!ri) return 1;
    if (!ready_.load(std::memory_order_acquire)) {
        send_http(conn, 503, "Service Unavailable", "application/json", json_error("server starting"));
        return 1;
    }

    std::string method = ri->request_method ? ri->request_method : "";
    std::string uri = ri->local_uri ? ri->local_uri : (ri->request_uri ? ri->request_uri : "/");

    // Serve embedded static assets.
    for (const WebUiAsset* asset = kWebUiAssets; asset->path; ++asset) {
        if (uri == asset->path) {
            if (method != "GET" && method != "HEAD") {
                send_http(conn, 405, "Method Not Allowed", "application/json", json_error("method not allowed"));
                return 1;
            }
            const bool cacheable = uri.rfind("/vendor/", 0) == 0 || uri.rfind("/i18n/", 0) == 0;
            send_http(conn, 200, "OK", asset->content_type, std::string(asset->data, static_cast<size_t>(asset->size)),
                      cacheable ? "Cache-Control: public, max-age=3600\r\n" : std::string());
            return 1;
        }
    }

    if (uri == "/api/login" && method == "POST") {
        // Read and parse the body before taking auth_mutex_, so a slow client
        // cannot stall token checks for the whole server.
        std::string body = read_body(conn);
        std::string password;
        try {
            auto parsed = json::parse(body);
            if (parsed.contains("password") && parsed["password"].is_string()) {
                password = parsed["password"].get<std::string>();
            }
        } catch (...) {
            send_http(conn, 400, "Bad Request", "application/json", json_error("invalid json"));
            return 1;
        }

        std::string client_ip = ri->remote_addr[0] ? ri->remote_addr : "unknown";
        enum class LoginOutcome { LOCKED_OUT, BAD_PASSWORD, OK };
        LoginOutcome outcome = LoginOutcome::BAD_PASSWORD;
        std::string token;
        {
            std::lock_guard<std::mutex> lock(auth_mutex_);
            auto now = Clock::now();
            if (last_token_cleanup_.time_since_epoch().count() == 0 ||
                now - last_token_cleanup_ >= kTokenCleanupInterval ||
                tokens_.size() > 64) {
                purge_tokens_locked(now);
            }
            if (login_attempts_.size() >= kMaxTrackedLoginClients) {
                for (auto it = login_attempts_.begin(); it != login_attempts_.end();) {
                    if (it->second.lockout_until <= now && now - it->second.last_failure > kLoginStateTtl) {
                        it = login_attempts_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            auto& attempts = login_attempts_[client_ip];
            if (now < attempts.lockout_until) {
                outcome = LoginOutcome::LOCKED_OUT;
            } else if (!check_password(password)) {
                if (now - attempts.last_failure > kLoginWindow) {
                    attempts.failures = 0;
                }
                ++attempts.failures;
                attempts.last_failure = now;
                if (attempts.failures >= 5) {
                    int level = std::min((attempts.failures - 5) / 5, 4);
                    attempts.lockout_until = now + std::chrono::seconds(5 << level);
                }
            } else {
                attempts.failures = 0;
                attempts.lockout_until = {};
                token = create_token();
                tokens_[token] = now + kTokenLifetime;
                outcome = LoginOutcome::OK;
            }
        }

        if (outcome == LoginOutcome::LOCKED_OUT) {
            send_http(conn, 429, "Too Many Requests", "application/json", json_error("too many attempts, try again later"));
            return 1;
        }
        if (outcome == LoginOutcome::BAD_PASSWORD) {
            send_http(conn, 401, "Unauthorized", "application/json", json_error("invalid password"));
            return 1;
        }

        json result;
        result["token"] = token;
        result["expires_in"] = static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(kTokenLifetime).count());
        const std::string cookie = "Set-Cookie: gse_token=" + token + "; Path=/; HttpOnly; SameSite=Strict\r\n";
        send_http(conn, 200, "OK", "application/json", result.dump(), cookie);
        return 1;
    }

    if (uri == "/api/info" && method == "GET") {
        std::string info = info_fn_ ? info_fn_() : std::string("{}");
        send_http(conn, 200, "OK", "application/json", info);
        return 1;
    }

    auto extract_cookie_token = [&]() -> std::string {
        const char* cookie = mg_get_header(conn, "Cookie");
        if (!cookie) return {};
        std::string header(cookie);
        size_t pos = 0;
        while (pos < header.size()) {
            while (pos < header.size() && (header[pos] == ' ' || header[pos] == ';')) ++pos;
            size_t end = header.find(';', pos);
            if (end == std::string::npos) end = header.size();
            const std::string prefix = "gse_token=";
            if (end - pos > prefix.size() && header.compare(pos, prefix.size(), prefix) == 0) {
                return header.substr(pos + prefix.size(), end - pos - prefix.size());
            }
            pos = end + 1;
        }
        return {};
    };
    auto extract_token = [&]() -> std::string {
        const char* auth = mg_get_header(conn, "Authorization");
        if (!auth) return {};
        std::string header(auth);
        const std::string prefix = "Bearer ";
        if (header.compare(0, prefix.size(), prefix) != 0) return {};
        return header.substr(prefix.size());
    };
    auto require_auth = [&]() -> std::string {
        std::string token = extract_token();
        return check_token(token) ? token : std::string();
    };

    if (uri == "/api/logout" && method == "POST") {
        std::string tok = extract_token();
        if (tok.empty()) tok = extract_cookie_token();
        revoke_token(tok);
        send_http(conn, 200, "OK", "application/json", "{\"ok\":true}",
                  "Set-Cookie: gse_token=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict\r\n");
        return 1;
    }

    if (uri == "/api/achievement_icon" && (method == "GET" || method == "HEAD")) {
        std::string tok = extract_token();
        if (tok.empty()) tok = extract_cookie_token();
        if (!check_token(tok)) {
            send_http(conn, 401, "Unauthorized", "application/json", json_error("unauthorized"));
            return 1;
        }
        if (!icon_fn_ || !ri->query_string) {
            send_http(conn, 404, "Not Found", "application/json", json_error("not found"));
            return 1;
        }
        char name_buf[256]{};
        char earned_buf[16]{};
        int name_len = mg_get_var(ri->query_string, strlen(ri->query_string), "name", name_buf, sizeof(name_buf));
        if (name_len <= 0) {
            send_http(conn, 400, "Bad Request", "application/json", json_error("missing name"));
            return 1;
        }
        mg_get_var(ri->query_string, strlen(ri->query_string), "earned", earned_buf, sizeof(earned_buf));
        const bool earned = strcmp(earned_buf, "1") == 0 || strcmp(earned_buf, "true") == 0;
        std::string content_type;
        std::string data;
        if (!icon_fn_(std::string(name_buf, static_cast<size_t>(name_len)), earned, content_type, data) || data.empty()) {
            send_http(conn, 404, "Not Found", "application/json", json_error("not found"));
            return 1;
        }
        send_http(conn, 200, "OK", content_type, data, "Cache-Control: private, max-age=3600\r\n");
        return 1;
    }

    if (uri == "/api/state" && method == "GET") {
        if (require_auth().empty()) {
            send_http(conn, 401, "Unauthorized", "application/json", json_error("unauthorized"));
            return 1;
        }
        std::string snapshot = snapshot_fn_ ? snapshot_fn_() : std::string("{}");
        send_http(conn, 200, "OK", "application/json", snapshot);
        return 1;
    }

    if (uri == "/api/action" && method == "POST") {
        if (require_auth().empty()) {
            send_http(conn, 401, "Unauthorized", "application/json", json_error("unauthorized"));
            return 1;
        }
        std::string error;
        if (!parse_and_post_action(read_body(conn), error)) {
            send_http(conn, 400, "Bad Request", "application/json", json_error(error));
            return 1;
        }
        send_http(conn, 200, "OK", "application/json", "{\"ok\":true}");
        return 1;
    }

    send_http(conn, 404, "Not Found", "application/json", json_error("not found"));
    return 1;
}

bool WebUI_Server::parse_and_post_action(const std::string& body, std::string& error)
{
    json parsed;
    try {
        parsed = json::parse(body);
    } catch (...) {
        error = "invalid json";
        return false;
    }
    if (!parsed.is_object() || !parsed.contains("op") || !parsed["op"].is_string()) {
        error = "missing op";
        return false;
    }

    std::string op = parsed["op"].get<std::string>();
    UiAction action{};
    if (op == "invite_all") {
        action.type = UiActionType::InviteAllFriends;
    } else if (op == "dismiss_warnings") {
        action.type = UiActionType::DismissWarnings;
    } else if (op == "save_settings") {
        if (!parsed.contains("account_name") || !parsed["account_name"].is_string() ||
            !parsed.contains("language") || !parsed["language"].is_string()) {
            error = "missing account_name or language";
            return false;
        }
        action.type = UiActionType::SaveSettings;
        action.message = parsed["account_name"].get<std::string>();
        action.language = parsed["language"].get<std::string>();
    } else if (op == "invite" || op == "join" || op == "accept" || op == "refuse" || op == "chat") {
        if (!parsed.contains("friend_id")) {
            error = "missing friend_id";
            return false;
        }
        const auto& fid = parsed["friend_id"];
        if (fid.is_number_unsigned()) {
            action.friend_id = fid.get<uint64>();
        } else if (fid.is_number_integer()) {
            int64 signed_id = fid.get<int64>();
            if (signed_id < 0) {
                error = "invalid friend_id";
                return false;
            }
            action.friend_id = static_cast<uint64>(signed_id);
        } else if (fid.is_string()) {
            const std::string s = fid.get<std::string>();
            uint64 parsed_id = 0;
            auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed_id);
            if (s.empty() || ec != std::errc{} || ptr != s.data() + s.size()) {
                error = "invalid friend_id";
                return false;
            }
            action.friend_id = parsed_id;
        } else {
            error = "invalid friend_id";
            return false;
        }
        if (op == "invite") {
            action.type = UiActionType::InviteFriend;
        } else if (op == "refuse") {
            action.type = UiActionType::RefuseInvite;
        } else if (op == "chat") {
            if (!parsed.contains("message") || !parsed["message"].is_string()) {
                error = "missing message";
                return false;
            }
            action.type = UiActionType::SendChatMessage;
            action.message = utf8_utils::truncate(parsed["message"].get<std::string>(), max_chat_len - 1);
        } else {
            action.type = UiActionType::JoinFriend;
        }
    } else {
        error = "unknown op";
        return false;
    }

    if (action_fn_) {
        action_fn_(action);
    }
    return true;
}

int WebUI_Server::ws_connect_handler(const mg_connection* conn, void* cbdata)
{
    try {
        auto* self = static_cast<WebUI_Server*>(cbdata);
        if (!self || !self->ready_.load(std::memory_order_acquire)) return 1;
        const struct mg_request_info* ri = mg_get_request_info(conn);
        if (!ri) return 1;
        const char* origin = mg_get_header(conn, "Origin");
        const char* host = mg_get_header(conn, "Host");
        if (!host || !host[0]) return 1;
        if (origin) {
            std::string o(origin);
            std::string h(host);
            // Exact same-origin check: Origin must be scheme://host[:port] equal to the Host header.
            // A suffix check would accept e.g. Origin "http://x127.0.0.1:27860" for Host "127.0.0.1:27860".
            if (o != "http://" + h && o != "https://" + h) {
                return 1;
            }
        }
        return 0;
    } catch (...) {
        return 1;
    }
}

void WebUI_Server::ws_ready_handler(mg_connection* conn, void* cbdata)
{
    auto* self = static_cast<WebUI_Server*>(cbdata);
    if (!self) return;
    try {
        self->handle_ws_ready(conn);
    } catch (...) {
    }
}

void WebUI_Server::handle_ws_ready(mg_connection* conn)
{
    auto slot = std::make_shared<WsClientSlot>();
    slot->conn = conn;
    slot->connected_at = Clock::now();
    std::lock_guard<std::mutex> lock(ws_mutex_);
    ws_clients_[conn] = std::move(slot);
}

int WebUI_Server::ws_data_handler(mg_connection* conn, int bits, char* data, size_t data_len, void* cbdata)
{
    auto* self = static_cast<WebUI_Server*>(cbdata);
    if (!self) return 1;
    try {
        return self->handle_ws_data(conn, bits, data, data_len);
    } catch (...) {
        self->send_ws(conn, "{\"type\":\"error\",\"message\":\"internal error\"}");
        return 0;
    }
}

int WebUI_Server::handle_ws_data(mg_connection* conn, int bits, char* data, size_t data_len)
{
    int opcode = bits & 0x0f;
    if (opcode != MG_WEBSOCKET_OPCODE_TEXT) {
        return 0;
    }
    if (data_len > kMaxBodySize) {
        return 0;
    }

    std::shared_ptr<WsClientSlot> slot;
    bool authed = false;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        auto it = ws_clients_.find(conn);
        if (it == ws_clients_.end()) return 0;
        slot = it->second;
        authed = slot->authed;
    }

    if (!data || data_len == 0) {
        send_ws_slot(slot, "{\"type\":\"error\",\"message\":\"empty message\"}");
        return authed ? 1 : 0;
    }

    json parsed;
    try {
        parsed = json::parse(std::string(data, data_len));
    } catch (...) {
        send_ws_slot(slot, "{\"type\":\"error\",\"message\":\"invalid json\"}");
        return authed ? 1 : 0;
    }

    if (!authed) {
        if (!parsed.is_object() || !parsed.contains("op") || !parsed["op"].is_string() ||
            parsed["op"].get<std::string>() != "auth" ||
            !parsed.contains("token") || !parsed["token"].is_string()) {
            send_ws_slot(slot, "{\"type\":\"auth_error\"}");
            return 0;
        }
        if (!check_token(parsed["token"].get<std::string>())) {
            send_ws_slot(slot, "{\"type\":\"auth_error\"}");
            return 0;
        }
        {
            std::lock_guard<std::mutex> lock(ws_mutex_);
            auto it = ws_clients_.find(conn);
            if (it == ws_clients_.end() || it->second != slot || it->second->closed) return 0;
            it->second->authed = true;
        }
        if (!send_ws_slot(slot, "{\"type\":\"auth_ok\"}")) return 0;
        std::string snapshot = "{}";
        try {
            snapshot = snapshot_fn_ ? snapshot_fn_() : std::string("{}");
        } catch (const std::exception& e) {
            fprintf(stderr, "[webui] snapshot exception: %s\n", e.what());
        }
        {
            std::lock_guard<std::mutex> lock(ws_mutex_);
            last_snapshot_ = snapshot;
            have_last_snapshot_ = true;
        }
        return send_ws_slot(slot, "{\"type\":\"state\",\"state\":" + snapshot + "}") ? 1 : 0;
    }

    std::string error;
    if (!parse_and_post_action(parsed.dump(-1, ' ', false, json::error_handler_t::replace), error)) {
        json err;
        err["type"] = "ack";
        err["ok"] = false;
        err["error"] = error;
        return send_ws_slot(slot, err.dump(-1, ' ', false, json::error_handler_t::replace)) ? 1 : 0;
    }
    return send_ws_slot(slot, "{\"type\":\"ack\",\"ok\":true}") ? 1 : 0;
}

void WebUI_Server::ws_close_handler(const mg_connection* conn, void* cbdata)
{
    auto* self = static_cast<WebUI_Server*>(cbdata);
    if (!self) return;
    try {
        self->handle_ws_close(conn);
    } catch (...) {
    }
}

void WebUI_Server::handle_ws_close(const mg_connection* conn)
{
    std::shared_ptr<WsClientSlot> slot;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        auto it = ws_clients_.find(const_cast<mg_connection*>(conn));
        if (it != ws_clients_.end()) {
            slot = it->second;
            ws_clients_.erase(it);
        }
    }
    if (slot) {
        std::lock_guard<std::mutex> io(slot->io_mutex);
        slot->closed = true;
        slot->conn = nullptr;
    }
}

std::shared_ptr<WebUI_Server::WsClientSlot> WebUI_Server::find_ws_slot(mg_connection* conn)
{
    std::lock_guard<std::mutex> lock(ws_mutex_);
    auto it = ws_clients_.find(conn);
    return it == ws_clients_.end() ? nullptr : it->second;
}

bool WebUI_Server::send_ws_slot(const std::shared_ptr<WsClientSlot>& slot, const std::string& message)
{
    if (!slot) return false;
    std::lock_guard<std::mutex> lock(slot->io_mutex);
    if (slot->closed || !slot->conn) return false;
    int ret = mg_websocket_write(slot->conn, MG_WEBSOCKET_OPCODE_TEXT, message.data(), message.size());
    return ret > 0;
}

bool WebUI_Server::send_ws(mg_connection* conn, const std::string& message)
{
    return send_ws_slot(find_ws_slot(conn), message);
}

void WebUI_Server::broadcast_state_once()
{
    std::vector<std::shared_ptr<WsClientSlot>> targets;
    std::vector<std::shared_ptr<WsClientSlot>> stale;
    auto now = Clock::now();
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        for (auto it = ws_clients_.begin(); it != ws_clients_.end();) {
            const auto& slot = it->second;
            if (!slot->authed) {
                if (now - slot->connected_at >= kAuthTimeout) {
                    stale.push_back(slot);
                    it = ws_clients_.erase(it);
                    continue;
                }
            } else {
                targets.push_back(slot);
            }
            ++it;
        }
    }

    for (const auto& slot : stale) {
        std::lock_guard<std::mutex> io(slot->io_mutex);
        if (!slot->closed && slot->conn) {
            mg_websocket_write(slot->conn, MG_WEBSOCKET_OPCODE_CONNECTION_CLOSE, "", 0);
        }
        slot->closed = true;
        slot->conn = nullptr;
    }
    if (targets.empty()) return;

    std::string snapshot = "{}";
    try {
        snapshot = snapshot_fn_ ? snapshot_fn_() : std::string("{}");
    } catch (const std::exception& e) {
        fprintf(stderr, "[webui] snapshot exception: %s\n", e.what());
        return;
    }

    bool changed = true;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        if (have_last_snapshot_ && snapshot == last_snapshot_) {
            changed = false;
        } else {
            last_snapshot_ = snapshot;
            have_last_snapshot_ = true;
        }
    }
    if (!changed) return;

    std::string message = "{\"type\":\"state\",\"state\":" + snapshot + "}";
    for (const auto& slot : targets) {
        if (send_ws_slot(slot, message)) continue;
        {
            std::lock_guard<std::mutex> io(slot->io_mutex);
            slot->closed = true;
            slot->conn = nullptr;
        }
        std::lock_guard<std::mutex> lock(ws_mutex_);
        for (auto it = ws_clients_.begin(); it != ws_clients_.end(); ++it) {
            if (it->second == slot) {
                ws_clients_.erase(it);
                break;
            }
        }
    }
}

void WebUI_Server::broadcast_loop()
{
    while (!stop_.load()) {
        {
            std::unique_lock<std::mutex> lock(wake_mutex_);
            wake_cv_.wait_for(lock, std::chrono::milliseconds(250), [this]() {
                return stop_.load() || wake_requested_;
            });
            wake_requested_ = false;
        }
        if (stop_.load()) break;
        try {
            broadcast_state_once();
        } catch (const std::exception& e) {
            fprintf(stderr, "[webui] broadcast loop exception: %s\n", e.what());
        } catch (...) {
            fprintf(stderr, "[webui] broadcast loop unknown exception\n");
        }
    }
}

// ---- request_handler is called by CivetWeb worker threads ----
