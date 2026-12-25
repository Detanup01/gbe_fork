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

#ifndef __INCLUDED_UI_SHARED_STATE_H__
#define __INCLUDED_UI_SHARED_STATE_H__

#include "dll/base.h"

#include <map>
#include <queue>
#include <mutex>
#include <atomic>
#include <string>
#include <vector>

static constexpr size_t max_chat_len = 768;
static constexpr size_t kMaxChatHistoryBytes = 8192;

enum window_state
{
    window_state_none           = 0,
    window_state_show           = 1<<0,
    window_state_invite         = 1<<1,
    window_state_join           = 1<<2,
    window_state_lobby_invite   = 1<<3,
    window_state_rich_invite    = 1<<4,
    window_state_send_message   = 1<<5,
    window_state_need_attention = 1<<6,
};

struct friend_window_state
{
    int id{};
    uint8 window_state{};
    std::string window_title;
    uint64 lobby_id{};
    std::string connect;
    std::string chat_history;
    char chat_input[max_chat_len]{};
    bool joinable{};
};

struct Friend_Less
{
    bool operator()(const Friend& lhs, const Friend& rhs) const
    {
        return lhs.id() < rhs.id();
    }
};

enum class UiActionType
{
    InviteFriend,
    InviteAllFriends,
    JoinFriend,
    RefuseInvite,
    SendChatMessage,
    SaveSettings,
    DismissWarnings,
};

struct UiAction
{
    UiActionType type{};
    uint64 friend_id{};
    std::string message{};
    std::string language{};
};

// Headless social/lobby state shared by all UI front-ends.
// It must not depend on ImGui or any renderer-specific types.
class UiSharedState
{
public:
    mutable std::recursive_mutex mutex{};

    std::map<Friend, friend_window_state, Friend_Less> friends{};
    std::queue<UiAction> actions{};
    std::atomic<uint64> invite_lobby_id{};
    std::atomic<bool> invite_all_friends_clicked{false};
    std::atomic<bool> i_have_lobby{false};

    friend_window_state* find_friend(const Friend& friend_id);
    const friend_window_state* find_friend(const Friend& friend_id) const;
    bool friend_connect(const Friend& friend_id, const std::string& window_title);
    bool friend_disconnect(const Friend& friend_id);
    // appends a chat line and trims the oldest lines to keep the history bounded
    static void append_chat_line(std::string& history, const std::string& line);

    // returns the updated map entry, or nullptr when the friend is unknown
    std::pair<const Friend, friend_window_state>* set_lobby_invite(const Friend& friend_id, uint64 lobby_id);
    std::pair<const Friend, friend_window_state>* set_rich_invite(const Friend& friend_id, const char* connect_str);

    void post_action(const UiAction& action);
    void request_invite_friend(uint64 friend_id);
    void request_invite_all_friends();
    void request_join_friend(uint64 friend_id);
    void request_send_chat(uint64 friend_id, const std::string& message);
    std::vector<UiAction> take_actions();

    void set_invite_lobby(uint64 lobby_id);
    uint64 get_invite_lobby() const;

    void set_i_have_lobby(bool value);
    bool get_i_have_lobby() const;
};

#endif // __INCLUDED_UI_SHARED_STATE_H__
