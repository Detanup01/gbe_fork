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

#ifndef __INCLUDED_STEAM_UI_HUB_H__
#define __INCLUDED_STEAM_UI_HUB_H__

#include "overlay/steam_ui.h"
#include "overlay/ui_shared_state.h"

#include <deque>

class Settings;
class Local_Storage;
class SteamCallResults;
class SteamCallBacks;
class RunEveryRunCB;
class Networking;
class PlaytimeCounter;
class WebUI_Server;
class Steam_Overlay;

class Steam_UI_Hub : public ISteamUI
{
public:
    Steam_UI_Hub(Settings* settings, Local_Storage* local_storage, SteamCallResults* callback_results, SteamCallBacks* callbacks, RunEveryRunCB* run_every_runcb, Networking* network, PlaytimeCounter* playtime_counter);
    ~Steam_UI_Hub() override;

    bool Ready() const override;
    bool NeedPresent() const override;
    void SetNotificationPosition(ENotificationPosition eNotificationPosition) override;
    void SetNotificationInset(int nHorizontalInset, int nVerticalInset) override;
    void SetupOverlay() override;
    void UnSetupOverlay() override;
    void OpenOverlayInvite(CSteamID lobbyId) override;
    void OpenOverlay(const char* pchDialog) override;
    void OpenOverlayWebpage(const char* pchURL) override;
    bool ShowOverlay() const override;
    void ShowOverlay(bool state) override;
    void SetLobbyInvite(Friend friendId, uint64 lobbyId) override;
    void SetRichInvite(Friend friendId, const char* connect_str) override;
    void FriendConnect(Friend _friend) override;
    void FriendDisconnect(Friend _friend) override;
    void AddAchievementNotification(const std::string &ach_name, nlohmann::json const& ach, bool for_progress) override;
    void process_achievement_queue() override;

private:
    struct WebAchievement
    {
        std::string name{};
        std::string title{};
        std::string description{};
        std::string icon_path{};
        std::string icon_gray_path{};
        uint32 progress{};
        uint32 max_progress{};
        bool hidden{};
        bool achieved{};
        uint32 unlock_time{};
        float unlock_percentage{-1.0f};
    };

    struct WebNotification
    {
        uint64 id{};
        int64 timestamp_ms{};
        std::string type{};
        std::string message{};
        std::string url{};
        uint64 friend_id{};
        std::string friend_name{};
        std::string invite_kind{};
    };

    static void run_every_callback(void* object);
    static void networking_callback(void* object, Common_Message* msg);

    void tick();
    bool process_actions_locked(std::vector<std::pair<uint64, std::string>>& pending_chat_saves);
    void handle_network_message(Common_Message* msg);
    std::string load_chat_history_from_disk(uint64 friend_id);
    void save_chat_line(uint64 friend_id, const std::string& line);
    void ensure_achievements_loaded();
    void push_notification(const std::string& type, const std::string& message, const std::string& url = {},
                           uint64 friend_id = 0, const std::string& friend_name = {}, const std::string& invite_kind = {});
    bool is_friend_joinable(std::pair<const Friend, friend_window_state>& f);
    void invite_friend(uint64 friend_id, class Steam_Friends* steamFriends, class Steam_Matchmaking* steamMatchmaking);
    std::string make_webui_state_json();
    std::string make_webui_info_json();
    bool load_webui_achievement_icon(const std::string& ach_name, bool earned, std::string& content_type, std::string& data);

    Settings* settings{};
    Local_Storage* local_storage{};
    SteamCallResults* callback_results{};
    SteamCallBacks* callbacks{};
    RunEveryRunCB* run_every_runcb{};
    Networking* network{};
    PlaytimeCounter* playtime_counter{};

    UiSharedState* ui_state{};
    WebUI_Server* webui{};
    Steam_Overlay* renderer{};
    bool callbacks_registered{false};

    bool warn_local_save_{false};
    bool warn_bad_appid_{false};
    bool achievements_loaded_{false};
    std::vector<WebAchievement> web_achievements_{};
    std::deque<WebNotification> web_notifications_{};
    uint64 next_notification_id_{1};
    std::string latest_webpage_url_{};
    uint64 latest_webpage_seq_{0};
};

#endif // __INCLUDED_STEAM_UI_HUB_H__
