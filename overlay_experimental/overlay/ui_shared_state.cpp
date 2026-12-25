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

#include "overlay/ui_shared_state.h"
#include "overlay/utf8_utils.h"

#include <algorithm>
friend_window_state* UiSharedState::find_friend(const Friend& friend_id)
{
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto it = friends.find(friend_id);
    return it == friends.end() ? nullptr : &it->second;
}

const friend_window_state* UiSharedState::find_friend(const Friend& friend_id) const
{
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto it = friends.find(friend_id);
    return it == friends.end() ? nullptr : &it->second;
}

bool UiSharedState::friend_connect(const Friend& friend_id, const std::string& window_title)
{
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if (friends.find(friend_id) != friends.end()) return true;

    const int base_id = 10000;
    const int max_id = 20000;
    int id = base_id;
    while (id <= max_id) {
        bool used = false;
        for (const auto& item : friends) {
            if (item.second.id == id) {
                used = true;
                break;
            }
        }
        if (!used) break;
        ++id;
    }
    if (id > max_id) return false;

    friend_window_state state{};
    state.id = id;
    state.window_title = window_title;
    state.window_state = window_state_none;
    state.joinable = false;
    friends.emplace(friend_id, std::move(state));
    return true;
}

bool UiSharedState::friend_disconnect(const Friend& friend_id)
{
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto it = friends.find(friend_id);
    if (it == friends.end()) return false;
    friends.erase(it);
    return true;
}

void UiSharedState::append_chat_line(std::string& history, const std::string& line)
{
    std::string entry = utf8_utils::truncate(line, kMaxChatHistoryBytes - 1);
    history.append(entry).append("\n", 1);
    if (history.size() <= kMaxChatHistoryBytes) return;

    // Drop complete leading lines until the history fits within the cap.
    while (history.size() > kMaxChatHistoryBytes) {
        size_t next_line = history.find('\n');
        if (next_line == std::string::npos || next_line + 1 >= history.size()) {
            break;
        }
        history.erase(0, next_line + 1);
    }
    if (history.size() > kMaxChatHistoryBytes) {
        // Only the newest line remains and it still exceeds the cap.
        history = entry;
        history.append("\n", 1);
    }
}

std::pair<const Friend, friend_window_state>* UiSharedState::set_lobby_invite(const Friend& friend_id, uint64 lobby_id)
{
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto it = friends.find(friend_id);
    if (it == friends.end()) return nullptr;

    auto& frd = it->second;
    frd.lobby_id = lobby_id;
    frd.window_state |= window_state_lobby_invite;
    frd.window_state &= ~window_state_rich_invite;
    return &(*it);
}

std::pair<const Friend, friend_window_state>* UiSharedState::set_rich_invite(const Friend& friend_id, const char* connect_str)
{
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto it = friends.find(friend_id);
    if (it == friends.end()) return nullptr;

    auto& frd = it->second;
    frd.connect = connect_str ? utf8_utils::sanitize(connect_str) : "";
    frd.lobby_id = 0;
    frd.window_state |= window_state_rich_invite;
    frd.window_state &= ~window_state_lobby_invite;
    return &(*it);
}

void UiSharedState::post_action(const UiAction& action)
{
    std::lock_guard<std::recursive_mutex> lock(mutex);
    actions.push(action);
}

void UiSharedState::request_invite_friend(uint64 friend_id)
{
    UiAction action{};
    action.type = UiActionType::InviteFriend;
    action.friend_id = friend_id;
    post_action(action);
}

void UiSharedState::request_invite_all_friends()
{
    invite_all_friends_clicked.store(true, std::memory_order_relaxed);
    UiAction action{};
    action.type = UiActionType::InviteAllFriends;
    post_action(action);
}

void UiSharedState::request_join_friend(uint64 friend_id)
{
    UiAction action{};
    action.type = UiActionType::JoinFriend;
    action.friend_id = friend_id;
    post_action(action);
}

void UiSharedState::request_send_chat(uint64 friend_id, const std::string& message)
{
    UiAction action{};
    action.type = UiActionType::SendChatMessage;
    action.friend_id = friend_id;
    action.message = message;
    post_action(action);
}

std::vector<UiAction> UiSharedState::take_actions()
{
    std::lock_guard<std::recursive_mutex> lock(mutex);
    std::vector<UiAction> result;
    result.reserve(actions.size());
    while (!actions.empty()) {
        result.push_back(std::move(actions.front()));
        actions.pop();
    }
    return result;
}

void UiSharedState::set_invite_lobby(uint64 lobby_id)
{
    invite_lobby_id.store(lobby_id, std::memory_order_relaxed);
}

uint64 UiSharedState::get_invite_lobby() const
{
    return invite_lobby_id.load(std::memory_order_relaxed);
}

void UiSharedState::set_i_have_lobby(bool value)
{
    i_have_lobby.store(value, std::memory_order_relaxed);
}

bool UiSharedState::get_i_have_lobby() const
{
    return i_have_lobby.load(std::memory_order_relaxed);
}
