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

#ifndef __INCLUDED_STEAM_UI_H__
#define __INCLUDED_STEAM_UI_H__

#include "dll/base.h"

// Interface implemented by any UI front-end that wants to receive
// social/lobby events and act on them (the built-in overlay renderer today,
// a WebUI front-end later).
class ISteamUI
{
public:
    virtual ~ISteamUI() = default;

    virtual bool Ready() const = 0;

    virtual bool NeedPresent() const = 0;

    virtual void SetNotificationPosition(ENotificationPosition eNotificationPosition) = 0;

    virtual void SetNotificationInset(int nHorizontalInset, int nVerticalInset) = 0;
    virtual void SetupOverlay() = 0;
    virtual void UnSetupOverlay() = 0;

    virtual void OpenOverlayInvite(CSteamID lobbyId) = 0;
    virtual void OpenOverlay(const char* pchDialog) = 0;
    virtual void OpenOverlayWebpage(const char* pchURL) = 0;

    virtual bool ShowOverlay() const = 0;
    virtual void ShowOverlay(bool state) = 0;

    virtual void SetLobbyInvite(Friend friendId, uint64 lobbyId) = 0;
    virtual void SetRichInvite(Friend friendId, const char* connect_str) = 0;

    virtual void FriendConnect(Friend _friend) = 0;
    virtual void FriendDisconnect(Friend _friend) = 0;

    virtual void AddAchievementNotification(const std::string &ach_name, nlohmann::json const& ach, bool for_progress) = 0;

    virtual void process_achievement_queue() = 0;
};

#endif // __INCLUDED_STEAM_UI_H__
