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

#include "overlay/steam_ui_hub.h"

#include "overlay/steam_overlay.h"
#include "overlay/utf8_utils.h"
#include "webui/webui_server.h"
#include "dll/dll.h"
#include "dll/settings_parser.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>

using nlohmann::json;

Steam_UI_Hub::Steam_UI_Hub(Settings* settings, Local_Storage* local_storage, SteamCallResults* callback_results, SteamCallBacks* callbacks, RunEveryRunCB* run_every_runcb, Networking* network, PlaytimeCounter* playtime_counter)
    : settings(settings),
      local_storage(local_storage),
      callback_results(callback_results),
      callbacks(callbacks),
      run_every_runcb(run_every_runcb),
      network(network),
      playtime_counter(playtime_counter)
{
    ui_state = new UiSharedState();
    warn_local_save_ =
        !settings->disable_overlay_warning_any && !settings->disable_overlay_warning_local_save && settings->overlay_warn_local_save;
    warn_bad_appid_ =
        !settings->disable_overlay_warning_any && !settings->disable_overlay_warning_bad_appid && settings->get_local_game_id().AppID() == 0;
    if (settings->enable_webui) {
        WebUI_Server::Config cfg;
        cfg.port = settings->webui_port;
        cfg.port_list = settings->webui_port_list;
        cfg.bind_lan = settings->webui_bind_lan;
        cfg.password = settings->webui_password;
        const bool password_was_empty = settings->webui_password.empty();
        webui = new WebUI_Server(cfg,
            [this]() { return make_webui_state_json(); },
            [this](const UiAction& action) {
                if (action.type == UiActionType::InviteAllFriends) {
                    ui_state->request_invite_all_friends();
                } else {
                    ui_state->post_action(action);
                }
            },
            [this]() { return make_webui_info_json(); },
            [this](const std::string& ach_name, bool earned, std::string& content_type, std::string& data) {
                return load_webui_achievement_icon(ach_name, earned, content_type, data);
            });
        if (!webui->start()) {
            delete webui;
            webui = nullptr;
        } else {
            PRINT_DEBUG("WebUI listening on port %u", (unsigned)webui->port());
            settings->webui_port = webui->port();
            settings->webui_password = webui->password();
            const bool persist_port = settings->webui_config_from_global &&
                settings->webui_port_configured &&
                settings->webui_port > 0 &&
                settings->webui_port_list.empty() &&
                !webui->used_ephemeral_fallback();
            const bool persist_password = settings->webui_config_from_global && password_was_empty;
            if (persist_port || persist_password) {
                save_webui_settings(local_storage, webui->port(), webui->password(), persist_port, persist_password);
            }
            try {
                std::string dir = local_storage->get_path("webui");
                std::ofstream ofs(std::filesystem::u8path(dir + PATH_SEPARATOR + "info.txt"));
                if (ofs.is_open()) {
                    ofs << "URL: http://127.0.0.1:" << webui->port() << "/\n";
                    if (webui->bind_lan()) {
                        ofs << "LAN: http://<machine-ip>:" << webui->port() << "/\n";
                    }
                    ofs << "Password: " << webui->password() << "\n";
                }
            } catch (...) {
            }
        }
    }

    if (!settings->disable_overlay) {
        renderer = new Steam_Overlay(settings, local_storage, callback_results, callbacks, run_every_runcb, network, playtime_counter, ui_state);
    }

    if (renderer || webui) {
        network->setCallback(CALLBACK_ID_STEAM_MESSAGES, settings->get_local_steam_id(), &Steam_UI_Hub::networking_callback, this);
        run_every_runcb->add(&Steam_UI_Hub::run_every_callback, this);
        callbacks_registered = true;
    }
}

Steam_UI_Hub::~Steam_UI_Hub()
{
    if (callbacks_registered) {
        network->rmCallback(CALLBACK_ID_STEAM_MESSAGES, settings->get_local_steam_id(), &Steam_UI_Hub::networking_callback, this);
        run_every_runcb->remove(&Steam_UI_Hub::run_every_callback, this);
        callbacks_registered = false;
    }

    delete webui;
    webui = nullptr;
    delete renderer;
    renderer = nullptr;
    delete ui_state;
    ui_state = nullptr;
}

bool Steam_UI_Hub::Ready() const
{
    if (webui && webui->running()) return true;
    return renderer && renderer->Ready();
}

bool Steam_UI_Hub::NeedPresent() const
{
    return renderer && renderer->NeedPresent();
}

void Steam_UI_Hub::SetNotificationPosition(ENotificationPosition eNotificationPosition)
{
    if (renderer) renderer->SetNotificationPosition(eNotificationPosition);
}

void Steam_UI_Hub::SetNotificationInset(int nHorizontalInset, int nVerticalInset)
{
    if (renderer) renderer->SetNotificationInset(nHorizontalInset, nVerticalInset);
}

void Steam_UI_Hub::SetupOverlay()
{
    if (renderer) renderer->SetupOverlay();
}

void Steam_UI_Hub::UnSetupOverlay()
{
    if (renderer) renderer->UnSetupOverlay();
}

void Steam_UI_Hub::OpenOverlayInvite(CSteamID lobbyId)
{
    if (lobbyId.IsValid()) {
        ui_state->set_invite_lobby(lobbyId.ConvertToUint64());
        if (webui) webui->notify_state_changed();
    }
    if (renderer) renderer->OpenOverlayInvite(lobbyId);
}

void Steam_UI_Hub::OpenOverlay(const char* pchDialog)
{
    if (pchDialog && strncmp(pchDialog, "Friends", sizeof("Friends") - 1) == 0 && settings->overlayAutoAcceptInvitesCount() > 0) {
        push_notification("auto_accept_invite", "Auto-accepting game invites from configured friends");
        if (webui) webui->notify_state_changed();
    }
    if (renderer) renderer->OpenOverlay(pchDialog);
}

void Steam_UI_Hub::OpenOverlayWebpage(const char* pchURL)
{
    if (pchURL && pchURL[0]) {
        std::string url = utf8_utils::sanitize(pchURL);
        {
            std::lock_guard<std::recursive_mutex> lock(ui_state->mutex);
            latest_webpage_url_ = url;
            ++latest_webpage_seq_;
        }
        push_notification("webpage", url, url);
        if (webui) webui->notify_state_changed();
    }
    if (renderer) renderer->OpenOverlayWebpage(pchURL);
}

bool Steam_UI_Hub::ShowOverlay() const
{
    return renderer ? renderer->ShowOverlay() : false;
}

void Steam_UI_Hub::ShowOverlay(bool state)
{
    if (renderer) renderer->ShowOverlay(state);
}

void Steam_UI_Hub::SetLobbyInvite(Friend friendId, uint64 lobbyId)
{
    std::string friend_name = friendId.name();
    if (renderer) {
        renderer->SetLobbyInvite(friendId, lobbyId);
        std::lock_guard<std::recursive_mutex> lock(ui_state->mutex);
        auto it = ui_state->friends.find(friendId);
        if (it != ui_state->friends.end() && !it->first.name().empty()) {
            friend_name = it->first.name();
        }
    } else {
        auto* entry = ui_state->set_lobby_invite(friendId, lobbyId);
        if (entry && !entry->first.name().empty()) friend_name = entry->first.name();
    }
    if (friend_name.empty()) friend_name = std::to_string((uint64)friendId.id());
    push_notification("invite", friend_name + " invited you to join lobby " + std::to_string(lobbyId),
                      {}, (uint64)friendId.id(), friend_name, "lobby");
    if (webui) webui->notify_state_changed();
}

void Steam_UI_Hub::SetRichInvite(Friend friendId, const char* connect_str)
{
    std::string friend_name = friendId.name();
    if (renderer) {
        renderer->SetRichInvite(friendId, connect_str);
        std::lock_guard<std::recursive_mutex> lock(ui_state->mutex);
        auto it = ui_state->friends.find(friendId);
        if (it != ui_state->friends.end() && !it->first.name().empty()) {
            friend_name = it->first.name();
        }
    } else {
        auto* entry = ui_state->set_rich_invite(friendId, connect_str);
        if (entry && !entry->first.name().empty()) friend_name = entry->first.name();
    }
    if (friend_name.empty()) friend_name = std::to_string((uint64)friendId.id());
    push_notification("invite", friend_name + " invited you to join the game",
                      {}, (uint64)friendId.id(), friend_name, "rich");
    if (webui) webui->notify_state_changed();
}

void Steam_UI_Hub::FriendConnect(Friend _friend)
{
    const bool known = ui_state->find_friend(_friend) != nullptr;
    if (renderer) {
        renderer->FriendConnect(_friend);
    } else {
        ui_state->friend_connect(_friend, _friend.name() + " " + std::to_string(_friend.appid()));
    }
    if (!known) {
        std::string history = load_chat_history_from_disk(_friend.id());
        if (!history.empty()) {
            std::lock_guard<std::recursive_mutex> lock(ui_state->mutex);
            auto it = ui_state->friends.find(_friend);
            if (it != ui_state->friends.end() && it->second.chat_history.empty()) {
                it->second.chat_history = std::move(history);
            }
        }
        if (webui) webui->notify_state_changed();
    }
}

void Steam_UI_Hub::FriendDisconnect(Friend _friend)
{
    if (renderer) {
        renderer->FriendDisconnect(_friend);
    } else {
        ui_state->friend_disconnect(_friend);
    }
    if (webui) webui->notify_state_changed();
}

void Steam_UI_Hub::AddAchievementNotification(const std::string &ach_name, nlohmann::json const& ach, bool for_progress)
{
    ensure_achievements_loaded();
    {
        std::lock_guard<std::recursive_mutex> lock(ui_state->mutex);
        for (auto& a : web_achievements_) {
            if (a.name == ach_name) {
                try {
                    a.achieved = ach.value("earned", false);
                    a.unlock_time = ach.value("earned_time", static_cast<uint32>(0));
                    a.progress = ach.value("progress", static_cast<uint32>(0));
                    a.max_progress = ach.value("max_progress", static_cast<uint32>(0));
                } catch (...) {}

                std::string label = a.title.empty() ? a.name : a.title;
                if (a.achieved && !for_progress && !settings->disable_overlay_achievement_notification) {
                    push_notification("achievement", label);
                } else if (for_progress && !settings->disable_overlay_achievement_progress && !settings->disable_overlay_achievement_notification) {
                    push_notification("achievement_progress", label + " (" + std::to_string(a.progress) + "/" + std::to_string(a.max_progress) + ")");
                }
                break;
            }
        }
    }
    if (webui) webui->notify_state_changed();
    if (renderer) renderer->AddAchievementNotification(ach_name, ach, for_progress);
}

void Steam_UI_Hub::process_achievement_queue()
{
    if (renderer) renderer->process_achievement_queue();
}

void Steam_UI_Hub::run_every_callback(void* object)
{
    auto* self = static_cast<Steam_UI_Hub*>(object);
    if (self) self->tick();
}

void Steam_UI_Hub::networking_callback(void* object, Common_Message* msg)
{
    auto* self = static_cast<Steam_UI_Hub*>(object);
    if (self) self->handle_network_message(msg);
}

bool Steam_UI_Hub::is_friend_joinable(std::pair<const Friend, friend_window_state>& f)
{
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Friends* steamFriends = get_steam_client()->steam_friends;
    if (!steamFriends) return false;

    if (std::string(steamFriends->get_friend_rich_presence_silent((uint64)f.first.id(), "connect")).length() > 0) {
        return true;
    }

    FriendGameInfo_t friend_game_info{};
    steamFriends->GetFriendGamePlayed((uint64)f.first.id(), &friend_game_info);
    if (friend_game_info.m_steamIDLobby.IsValid() && (f.second.window_state & window_state_lobby_invite)) {
        return true;
    }
    return false;
}

void Steam_UI_Hub::invite_friend(uint64 friend_id, Steam_Friends* steamFriends, Steam_Matchmaking* steamMatchmaking)
{
    if (!steamFriends || !steamMatchmaking) return;
    std::string connect_str = steamFriends->get_friend_rich_presence_silent(settings->get_local_steam_id(), "connect");
    if (connect_str.length() > 0) {
        steamFriends->InviteUserToGame(friend_id, connect_str.c_str());
    } else {
        CSteamID lobby_id(ui_state->get_invite_lobby());
        if (!lobby_id.IsValid()) {
            lobby_id = settings->get_lobby();
        }
        if (lobby_id.IsValid()) {
            steamMatchmaking->InviteUserToLobby(lobby_id, friend_id);
        }
    }
}

bool Steam_UI_Hub::process_actions_locked(std::vector<std::pair<uint64, std::string>>& pending_chat_saves)
{
    Steam_Friends* steamFriends = get_steam_client()->steam_friends;
    Steam_Matchmaking* steamMatchmaking = get_steam_client()->steam_matchmaking;
    bool changed = false;

    std::for_each(ui_state->friends.begin(), ui_state->friends.end(), [this, &changed](std::pair<const Friend, friend_window_state>& i) {
        bool joinable = is_friend_joinable(i);
        if (i.second.joinable != joinable) {
            i.second.joinable = joinable;
            changed = true;
        }
    });

    auto find_friend = [this](uint64 friend_id) -> std::pair<const Friend, friend_window_state>* {
        auto it = std::find_if(ui_state->friends.begin(), ui_state->friends.end(), [friend_id](std::pair<const Friend, friend_window_state> const& item) {
            return (uint64)item.first.id() == friend_id;
        });
        return it == ui_state->friends.end() ? nullptr : &(*it);
    };

    auto actions = ui_state->take_actions();
    if (!actions.empty()) changed = true;
    for (auto& action : actions) {
        switch (action.type) {
        case UiActionType::InviteAllFriends: {
            ui_state->invite_all_friends_clicked.store(false, std::memory_order_relaxed);
            uint32 current_appid = settings->get_local_game_id().AppID();
            for (auto& fr : ui_state->friends) {
                if (fr.first.appid() == current_appid) {
                    invite_friend((uint64)fr.first.id(), steamFriends, steamMatchmaking);
                }
            }
        }
        break;

        case UiActionType::SendChatMessage: {
            auto friend_info = find_friend(action.friend_id);
            if (friend_info) {
                utf8_utils::sanitize_inplace(action.message);
                utf8_utils::truncate_inplace(action.message, max_chat_len - 1);
                char* begin = action.message.empty() ? nullptr : &action.message[0];
                char* end_input = begin ? begin + action.message.size() : nullptr;
                char* printable_char = begin ? std::find_if(begin, end_input, [](char c) {
                    unsigned char uc = static_cast<unsigned char>(c);
                    return uc >= 0x80 || std::isgraph(uc);
                }) : nullptr;
                if (printable_char && printable_char != end_input) {
                    Common_Message msg;
                    Steam_Messages* steam_messages = new Steam_Messages;
                    steam_messages->set_type(Steam_Messages::FRIEND_CHAT);
                    steam_messages->set_message(action.message);
                    msg.set_allocated_steam_messages(steam_messages);
                    msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
                    msg.set_dest_id(action.friend_id);
                    network->sendTo(&msg, true);

                    std::string chat_line = std::string(get_steam_client()->settings_client->get_local_name()) + ": " + action.message;
                    UiSharedState::append_chat_line(friend_info->second.chat_history, chat_line);
                    pending_chat_saves.emplace_back(action.friend_id, std::move(chat_line));
                }
            }
        }
        break;

        case UiActionType::InviteFriend: {
            invite_friend(action.friend_id, steamFriends, steamMatchmaking);
        }
        break;

        case UiActionType::JoinFriend: {
            auto friend_info = find_friend(action.friend_id);
            if (!friend_info || !steamFriends) break;

            uint64 friend_id = action.friend_id;
            std::string connect = steamFriends->get_friend_rich_presence_silent(friend_id, "connect");
            if (friend_info->second.window_state & window_state_lobby_invite) {
                GameLobbyJoinRequested_t data;
                data.m_steamIDLobby.SetFromUint64(friend_info->second.lobby_id);
                data.m_steamIDFriend.SetFromUint64(friend_id);
                callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));

                friend_info->second.window_state &= ~window_state_lobby_invite;
                friend_info->second.lobby_id = 0;
            } else {
                if (friend_info->second.window_state & window_state_rich_invite) {
                    GameRichPresenceJoinRequested_t data = {};
                    data.m_steamIDFriend.SetFromUint64(friend_id);
                    strncpy(data.m_rgchConnect, friend_info->second.connect.c_str(), k_cchMaxRichPresenceValueLength - 1);
                    callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));

                    friend_info->second.window_state &= ~window_state_rich_invite;
                } else if (connect.length() > 0) {
                    GameRichPresenceJoinRequested_t data = {};
                    data.m_steamIDFriend.SetFromUint64(friend_id);
                    strncpy(data.m_rgchConnect, connect.c_str(), k_cchMaxRichPresenceValueLength - 1);
                    callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
                }

                FriendGameInfo_t friend_game_info = {};
                steamFriends->GetFriendGamePlayed(friend_id, &friend_game_info);
                uint64 lobby_id = friend_game_info.m_steamIDLobby.ConvertToUint64();
                if (lobby_id) {
                    GameLobbyJoinRequested_t data;
                    data.m_steamIDLobby.SetFromUint64(lobby_id);
                    data.m_steamIDFriend.SetFromUint64(friend_id);
                    callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
                }
            }
        }
        break;

        case UiActionType::RefuseInvite: {
            auto friend_info = find_friend(action.friend_id);
            if (friend_info) {
                friend_info->second.window_state &= ~(window_state_lobby_invite | window_state_rich_invite);
                friend_info->second.lobby_id = 0;
                friend_info->second.connect.clear();
            }
        }
        break;

        case UiActionType::SaveSettings: {
            static const char* const kValidLanguages[] = {
                "english", "arabic", "bulgarian", "schinese", "tchinese", "czech",
                "danish", "dutch", "finnish", "french", "german", "greek",
                "hungarian", "italian", "japanese", "koreana", "norwegian", "polish",
                "portuguese", "brazilian", "romanian", "russian", "spanish", "latam",
                "swedish", "thai", "turkish", "ukrainian", "vietnamese", "croatian",
                "indonesian",
            };
            std::string new_name = utf8_utils::truncate(action.message, 255);
            std::string new_lang = "english";
            for (const char* valid : kValidLanguages) {
                if (common_helpers::str_cmp_insensitive(valid, action.language)) {
                    new_lang = valid;
                    break;
                }
            }
            if (new_name.empty()) {
                const char* cur = settings->get_local_name();
                new_name = cur ? cur : "";
            }
            save_global_settings(local_storage, new_name.c_str(), new_lang.c_str());
            if (auto* client = get_steam_client()) {
                if (client->settings_client) {
                    client->settings_client->set_local_name(new_name.c_str());
                    client->settings_client->set_language(new_lang.c_str());
                }
                if (client->settings_server) {
                    client->settings_server->set_local_name(new_name.c_str());
                    client->settings_server->set_language(new_lang.c_str());
                }
            }
            if (steamFriends) {
                steamFriends->resend_friend_data();
            }
            achievements_loaded_ = false;
        }
        break;

        case UiActionType::DismissWarnings: {
            warn_local_save_ = false;
            warn_bad_appid_ = false;
        }
        break;
        }
    }
    return changed;
}

void Steam_UI_Hub::tick()
{
    // Lock order: global_mutex -> ui_state->mutex.
    // The global mutex is recursive, so callers that already hold it are fine.
    std::lock_guard<std::recursive_mutex> global_lock(global_mutex);
    Steam_Friends* steamFriends = get_steam_client()->steam_friends;
    if (steamFriends) {
        bool has_lobby = settings->get_lobby().IsValid() ||
            std::string(steamFriends->get_friend_rich_presence_silent(settings->get_local_steam_id(), "connect")).length() > 0;
        ui_state->set_i_have_lobby(has_lobby);
    }

    std::vector<std::pair<uint64, std::string>> pending_chat_saves;
    bool changed = false;
    {
        std::unique_lock<std::recursive_mutex> state_lock(ui_state->mutex, std::try_to_lock);
        if (!state_lock.owns_lock()) return;
        changed = process_actions_locked(pending_chat_saves);
    }
    for (const auto& entry : pending_chat_saves) {
        save_chat_line(entry.first, entry.second);
    }
    if (changed && webui) {
        webui->notify_state_changed();
    }
}

std::string Steam_UI_Hub::load_chat_history_from_disk(uint64 friend_id)
{
    if (!local_storage) return {};
    std::string dir = local_storage->get_path("webui_chat");
    if (dir.empty()) return {};
    std::string path = dir + PATH_SEPARATOR + std::to_string(friend_id) + ".jsonl";
    std::ifstream ifs(std::filesystem::u8path(path), std::ios::binary);
    if (!ifs.is_open()) return {};

    std::string history;
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty()) continue;
        try {
            auto parsed = nlohmann::json::parse(line);
            if (parsed.is_object() && parsed.contains("line") && parsed["line"].is_string()) {
                UiSharedState::append_chat_line(history, parsed["line"].get<std::string>());
            }
        } catch (...) {
            UiSharedState::append_chat_line(history, line);
        }
    }
    return history;
}

void Steam_UI_Hub::save_chat_line(uint64 friend_id, const std::string& line)
{
    if (!local_storage) return;
    try {
        std::string dir = local_storage->get_path("webui_chat");
        if (dir.empty()) return;
        std::string path = dir + PATH_SEPARATOR + std::to_string(friend_id) + ".jsonl";
        auto fs_path = std::filesystem::u8path(path);

        std::error_code ec;
        if (std::filesystem::exists(fs_path, ec) && !ec &&
            std::filesystem::file_size(fs_path, ec) > 512 * 1024 && !ec) {
            std::ifstream ifs(fs_path, std::ios::binary);
            std::vector<std::string> lines;
            std::string existing;
            while (std::getline(ifs, existing)) {
                if (!existing.empty()) lines.push_back(std::move(existing));
            }
            ifs.close();
            const size_t keep = 400;
            auto tmp_path = std::filesystem::u8path(path + ".tmp");
            {
                std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
                if (ofs.is_open()) {
                    size_t start = lines.size() > keep ? lines.size() - keep : 0;
                    for (size_t i = start; i < lines.size(); ++i) {
                        ofs << lines[i] << "\n";
                    }
                }
            }
            std::filesystem::rename(tmp_path, fs_path, ec);
        }

        nlohmann::json record;
        record["ts"] = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        record["line"] = line;
        std::ofstream ofs(fs_path, std::ios::binary | std::ios::app);
        if (!ofs.is_open()) return;
        ofs << record.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << "\n";
    } catch (...) {
    }
}

void Steam_UI_Hub::handle_network_message(Common_Message* msg)
{
    if (!msg || !msg->has_steam_messages()) return;

    std::string chat_line;
    std::string friend_name;
    friend_window_state* friend_state = nullptr;
    uint64 friend_id = 0;
    bool received = false;
    {
        std::lock_guard<std::recursive_mutex> lock(ui_state->mutex);
        Friend frd;
        frd.set_id(msg->source_id());
        auto friend_info = ui_state->friends.find(frd);
        if (friend_info == ui_state->friends.end()) return;

        Steam_Messages const& steam_message = msg->steam_messages();
        friend_name = friend_info->first.name();
        chat_line = friend_name + ": " + steam_message.message();
        UiSharedState::append_chat_line(friend_info->second.chat_history, chat_line);
        friend_id = friend_info->first.id();
        received = true;
        if (!(friend_info->second.window_state & window_state_show)) {
            friend_info->second.window_state |= window_state_need_attention;
        }
        friend_state = &friend_info->second;
    }

    if (renderer && friend_state) {
        renderer->OnChatMessage(chat_line, *friend_state);
    }
    if (received) {
        push_notification("message", chat_line, {}, friend_id, friend_name);
        save_chat_line(friend_id, chat_line);
        if (webui) webui->notify_state_changed();
    }
}

void Steam_UI_Hub::ensure_achievements_loaded()
{
    std::lock_guard<std::recursive_mutex> global_lock(global_mutex);
    {
        std::lock_guard<std::recursive_mutex> state_lock(ui_state->mutex);
        if (achievements_loaded_) return;
    }
    auto* client = get_steam_client();
    Steam_User_Stats* steamUserStats = client ? client->steam_user_stats : nullptr;
    if (!steamUserStats) return;

    auto resolve_icon_path = [](const std::string& icon_rel) -> std::string {
        if (icon_rel.empty()) return {};
        // Reject absolute paths and parent traversal for safety.
        if (icon_rel.find("..") != std::string::npos || icon_rel[0] == '/' || icon_rel[0] == '\\') return {};
        const std::string base = Local_Storage::get_game_settings_path();
        std::error_code ec;
        std::string direct = base + icon_rel;
        if (std::filesystem::is_regular_file(std::filesystem::u8path(direct), ec) && !ec) {
            return direct;
        }
        std::string subdir = base + "achievement_images" + PATH_SEPARATOR + icon_rel;
        if (std::filesystem::is_regular_file(std::filesystem::u8path(subdir), ec) && !ec) {
            return subdir;
        }
        return {};
    };

    std::vector<WebAchievement> loaded;
    uint32 count = steamUserStats->GetNumAchievements();
    loaded.reserve(count);
    for (uint32 i = 0; i < count; ++i) {
        WebAchievement ach{};
        ach.name = steamUserStats->GetAchievementName(i);
        ach.title = steamUserStats->GetAchievementDisplayAttribute(ach.name.c_str(), "name");
        ach.description = steamUserStats->GetAchievementDisplayAttribute(ach.name.c_str(), "desc");
        ach.icon_path = resolve_icon_path(steamUserStats->get_achievement_icon_name(ach.name.c_str(), true));
        ach.icon_gray_path = resolve_icon_path(steamUserStats->get_achievement_icon_name(ach.name.c_str(), false));
        const char* hidden = steamUserStats->GetAchievementDisplayAttribute(ach.name.c_str(), "hidden");
        ach.hidden = hidden && hidden[0] == '1';
        ach.unlock_percentage = static_cast<float>(steamUserStats->GetAchievementUnlockPercentage(ach.name.c_str()));

        bool achieved = false;
        uint32 unlock_time = 0;
        if (steamUserStats->GetAchievementAndUnlockTime(ach.name.c_str(), &achieved, &unlock_time)) {
            ach.achieved = achieved;
            ach.unlock_time = unlock_time;
        }
        float min_prog = 0, max_prog = 0;
        if (steamUserStats->GetAchievementProgressLimits(ach.name.c_str(), &min_prog, &max_prog)) {
            ach.progress = static_cast<uint32>(min_prog);
            ach.max_progress = static_cast<uint32>(max_prog);
        }
        loaded.push_back(std::move(ach));
    }

    std::lock_guard<std::recursive_mutex> state_lock(ui_state->mutex);
    if (!achievements_loaded_) {
        web_achievements_ = std::move(loaded);
        achievements_loaded_ = true;
    }
}

void Steam_UI_Hub::push_notification(const std::string& type, const std::string& message, const std::string& url,
                                     uint64 friend_id, const std::string& friend_name, const std::string& invite_kind)
{
    static constexpr size_t kMaxNotifications = 50;
    std::lock_guard<std::recursive_mutex> lock(ui_state->mutex);
    WebNotification entry{};
    entry.id = next_notification_id_++;
    entry.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    entry.type = type;
    entry.message = utf8_utils::sanitize(message);
    entry.url = url;
    entry.friend_id = friend_id;
    entry.friend_name = utf8_utils::sanitize(friend_name);
    entry.invite_kind = invite_kind;
    web_notifications_.push_front(std::move(entry));
    while (web_notifications_.size() > kMaxNotifications) {
        web_notifications_.pop_back();
    }
}

std::string Steam_UI_Hub::make_webui_state_json()
{
    // lock order: global_mutex -> ui_state->mutex (see overlay_render_proc for the full hierarchy)
    std::lock_guard<std::recursive_mutex> global_lock(global_mutex);
    ensure_achievements_loaded();
    nlohmann::json root;
    nlohmann::json self;
    const char* name = settings->get_local_name();
    const char* lang = settings->get_language();
    self["name"] = name ? name : "";
    self["language"] = lang ? lang : "english";
    self["steamid"] = settings->get_local_steam_id().ConvertToUint64();
    self["steamid_str"] = std::to_string(settings->get_local_steam_id().ConvertToUint64());
    self["appid"] = settings->get_local_game_id().AppID();
    self["lobby_id"] = settings->get_lobby().ConvertToUint64();
    self["lobby_id_str"] = std::to_string(settings->get_lobby().ConvertToUint64());
    root["self"] = std::move(self);
    root["has_lobby"] = ui_state->get_i_have_lobby();
    root["invite_lobby_id"] = ui_state->get_invite_lobby();

    nlohmann::json friends = nlohmann::json::array();
    nlohmann::json achievements = nlohmann::json::array();
    nlohmann::json notifications = nlohmann::json::array();
    {
        std::lock_guard<std::recursive_mutex> lock(ui_state->mutex);
        root["warnings"] = {
            {"local_save", warn_local_save_},
            {"bad_appid", warn_bad_appid_},
        };
        if (!latest_webpage_url_.empty()) {
            root["open_url"] = {
                {"url", latest_webpage_url_},
                {"seq", latest_webpage_seq_},
            };
        }

        for (const auto& item : ui_state->friends) {
            const Friend& f = item.first;
            const friend_window_state& st = item.second;
            nlohmann::json jf;
            jf["id"] = f.id();
            jf["id_str"] = std::to_string((uint64)f.id());
            jf["name"] = f.name();
            jf["appid"] = f.appid();
            jf["lobby_id"] = st.lobby_id;
            jf["lobby_id_str"] = std::to_string(st.lobby_id);
            jf["lobby_invite"] = (st.window_state & window_state_lobby_invite) != 0;
            jf["rich_invite"] = (st.window_state & window_state_rich_invite) != 0;
            jf["joinable"] = st.joinable;
            if (st.window_state & window_state_rich_invite) {
                jf["connect"] = st.connect;
            }
            jf["chat_history"] = st.chat_history;
            friends.push_back(std::move(jf));
        }

        for (const auto& a : web_achievements_) {
            nlohmann::json ja;
            ja["name"] = a.name;
            ja["title"] = a.title;
            ja["description"] = a.description;
            ja["progress"] = a.progress;
            ja["max_progress"] = a.max_progress;
            ja["hidden"] = a.hidden;
            ja["achieved"] = a.achieved;
            ja["unlock_time"] = a.unlock_time;
            ja["unlock_percentage"] = a.unlock_percentage;
            ja["has_icon"] = !a.icon_path.empty();
            ja["has_icon_gray"] = !a.icon_gray_path.empty();
            achievements.push_back(std::move(ja));
        }

        for (const auto& n : web_notifications_) {
            nlohmann::json jn;
            jn["id"] = n.id;
            jn["ts"] = n.timestamp_ms;
            jn["type"] = n.type;
            jn["message"] = n.message;
            if (!n.url.empty()) jn["url"] = n.url;
            if (n.friend_id != 0) jn["friend_id_str"] = std::to_string(n.friend_id);
            if (!n.friend_name.empty()) jn["friend_name"] = n.friend_name;
            if (!n.invite_kind.empty()) jn["invite_kind"] = n.invite_kind;
            notifications.push_back(std::move(jn));
        }
    }
    root["friends"] = std::move(friends);
    root["achievements"] = std::move(achievements);
    root["notifications"] = std::move(notifications);
    return root.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string Steam_UI_Hub::make_webui_info_json()
{
    std::lock_guard<std::recursive_mutex> global_lock(global_mutex);
    // this endpoint is served without authentication, so only expose non-identifying fields
    nlohmann::json info;
    info["service"] = "gbe-webui";
    info["port"] = webui ? webui->port() : 0;
    info["requires_auth"] = true;
    return info.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

bool Steam_UI_Hub::load_webui_achievement_icon(const std::string& ach_name, bool earned, std::string& content_type, std::string& data)
{
    static constexpr size_t kMaxIconBytes = 2 * 1024 * 1024;
    ensure_achievements_loaded();
    std::string chosen_path;
    {
        std::lock_guard<std::recursive_mutex> lock(ui_state->mutex);
        for (const auto& a : web_achievements_) {
            if (a.name == ach_name) {
                if (a.hidden && !a.achieved) {
                    chosen_path = a.icon_gray_path;
                } else if (earned) {
                    chosen_path = !a.icon_path.empty() ? a.icon_path : a.icon_gray_path;
                } else {
                    chosen_path = !a.icon_gray_path.empty() ? a.icon_gray_path : a.icon_path;
                }
                break;
            }
        }
    }
    if (chosen_path.empty()) return false;

    try {
        auto fs_path = std::filesystem::u8path(chosen_path);
        std::error_code ec;
        auto sz = std::filesystem::file_size(fs_path, ec);
        if (ec || sz == 0 || sz > kMaxIconBytes) return false;
        std::ifstream ifs(fs_path, std::ios::binary);
        if (!ifs.is_open()) return false;
        data.resize(static_cast<size_t>(sz));
        ifs.read(data.data(), static_cast<std::streamsize>(sz));
        if (!ifs) return false;

        if (data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xFF &&
            static_cast<unsigned char>(data[1]) == 0xD8 && static_cast<unsigned char>(data[2]) == 0xFF) {
            content_type = "image/jpeg";
        } else if (data.size() >= 8 && static_cast<unsigned char>(data[0]) == 0x89 &&
                   data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
            content_type = "image/png";
        } else if (data.size() >= 12 && data.compare(0, 4, "RIFF") == 0 && data.compare(8, 4, "WEBP") == 0) {
            content_type = "image/webp";
        } else if (data.size() >= 6 && (data.compare(0, 6, "GIF87a") == 0 || data.compare(0, 6, "GIF89a") == 0)) {
            content_type = "image/gif";
        } else {
            content_type = "application/octet-stream";
        }
        return true;
    } catch (...) {
        return false;
    }
}
