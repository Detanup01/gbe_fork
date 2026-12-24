/* Unit tests for the headless UI shared state.
 * Built via premake: `make config=release_x64 test_ui_shared_state`
 */
#include "overlay/ui_shared_state.h"
#include "overlay/utf8_utils.h"

#include <cassert>
#include <iostream>

static Friend make_friend(uint64 id, const char* name, uint32 appid)
{
    Friend f;
    f.set_id(id);
    f.set_name(name);
    f.set_appid(appid);
    return f;
}

int main()
{
    UiSharedState state;

    Friend alice = make_friend(1001, "Alice", 480);
    Friend bob = make_friend(1002, "Bob", 480);

    {
        std::lock_guard<std::recursive_mutex> lock(state.mutex);
        friend_window_state alice_state{};
        alice_state.id = 1;
        friend_window_state bob_state{};
        bob_state.id = 2;
        state.friends.emplace(alice, alice_state);
        state.friends.emplace(bob, bob_state);
    }

    assert(state.find_friend(alice) != nullptr);
    assert(state.find_friend(alice)->id == 1);
    assert(state.find_friend(bob) != nullptr);
    assert(state.find_friend(bob)->id == 2);
    Friend missing = make_friend(9999, "Missing", 480);
    assert(state.find_friend(missing) == nullptr);

    // pending lobby invite
    auto entry = state.set_lobby_invite(alice, 0x1122334455667788ULL);
    assert(entry != nullptr);
    assert(entry->second.lobby_id == 0x1122334455667788ULL);
    assert((entry->second.window_state & window_state_lobby_invite) != 0);
    assert((entry->second.window_state & window_state_rich_invite) == 0);

    // rich invite replaces lobby invite flag and clears the stale lobby id
    entry = state.set_rich_invite(alice, "+connect 127.0.0.1:27015");
    assert(entry != nullptr);
    assert(entry->second.connect == "+connect 127.0.0.1:27015");
    assert(entry->second.lobby_id == 0);
    assert((entry->second.window_state & window_state_rich_invite) != 0);
    assert((entry->second.window_state & window_state_lobby_invite) == 0);

    assert(state.set_lobby_invite(missing, 1) == nullptr);
    assert(state.set_rich_invite(missing, "x") == nullptr);

    // lobby flags
    state.set_invite_lobby(0xabcdefULL);
    assert(state.get_invite_lobby() == 0xabcdefULL);
    state.set_i_have_lobby(true);
    assert(state.get_i_have_lobby());
    state.set_i_have_lobby(false);
    assert(!state.get_i_have_lobby());

    // structured action queue
    assert(state.take_actions().empty());
    state.request_invite_friend(alice.id());
    state.request_send_chat(alice.id(), "hello world");
    state.request_join_friend(bob.id());
    state.request_invite_all_friends();
    assert(state.invite_all_friends_clicked.load());

    auto actions = state.take_actions();
    assert(actions.size() == 4);
    assert(actions[0].type == UiActionType::InviteFriend);
    assert(actions[0].friend_id == alice.id());
    assert(actions[1].type == UiActionType::SendChatMessage);
    assert(actions[1].friend_id == alice.id());
    assert(actions[1].message == "hello world");
    assert(actions[2].type == UiActionType::JoinFriend);
    assert(actions[2].friend_id == bob.id());
    assert(actions[3].type == UiActionType::InviteAllFriends);
    assert(state.take_actions().empty());

    // friend_connect / friend_disconnect + free window id allocation
    {
        UiSharedState fresh;
        Friend f1 = make_friend(2, "Two", 480);
        Friend f2 = make_friend(3, "Three", 480);
        assert(fresh.friend_connect(f1, "Two"));
        assert(fresh.friend_connect(f1, "Two")); // already connected, no duplicate
        assert(fresh.friend_connect(f2, "Three"));
        assert(fresh.find_friend(f1)->id == 10000);
        assert(fresh.find_friend(f2)->id == 10001);
        assert(fresh.friend_disconnect(f1));
        assert(!fresh.friend_disconnect(f1));
        assert(fresh.find_friend(f1) == nullptr);

        // re-add with a lower steam id so map order puts the 10001 holder before the 10000 holder
        assert(fresh.friend_connect(f1, "Two"));
        assert(fresh.find_friend(f1)->id == 10000);
        Friend f3 = make_friend(1, "One", 480);
        assert(fresh.friend_connect(f3, "One"));
        // window ids 10000 (f3), 10001 (f2) are taken, a naive single-pass scan would reuse 10001
        {
            std::lock_guard<std::recursive_mutex> lock(fresh.mutex);
            fresh.friends[f2].id = 10001;
            fresh.friends[f3].id = 10000;
        }
        Friend f4 = make_friend(4, "Four", 480);
        assert(fresh.friend_connect(f4, "Four"));
        assert(fresh.find_friend(f4)->id == 10002);
    }

    // chat history appends and trims complete leading lines
    {
        std::string history;
        UiSharedState::append_chat_line(history, "Alice: hi");
        assert(history == "Alice: hi\n");
        for (int i = 0; i < 500; ++i) {
            UiSharedState::append_chat_line(history, "Alice: line " + std::to_string(i));
        }
        assert(history.size() <= kMaxChatHistoryBytes);
        assert(history.back() == '\n');
        assert(history.rfind("Alice: line 499\n") != std::string::npos);
        assert(history.find("\n\n") == std::string::npos || history.find("\n\n") + 1 == history.size());
    }

    // UTF-8 safe truncation and chat history trimming
    {
        const std::string chinese = "\xE4\xB8\xAD"; // 中, 3 bytes
        std::string three = chinese + chinese + chinese;
        assert(utf8_utils::safe_truncate_length(three, 4) == 3);
        assert(utf8_utils::truncate(three, 4) == chinese);
        assert(utf8_utils::truncate(three, 3) == chinese);
        assert(utf8_utils::truncate(three, 2).empty());
        assert(utf8_utils::sanitize("A\xE4\xB8" "BC") == "A\xEF\xBF\xBD" "BC");
        assert(utf8_utils::sanitize("ok\xFF!") == "ok\xEF\xBF\xBD!");
        assert(utf8_utils::sanitize("\xF0\x9F\x98\x80") == "\xF0\x9F\x98\x80");

        std::string history;
        std::string huge;
        for (int i = 0; i < 3000; ++i) huge += chinese;
        UiSharedState::append_chat_line(history, huge);
        assert(history.size() <= kMaxChatHistoryBytes);
        assert(utf8_utils::sanitize(history) == history);
        assert(history.size() >= 3 && history.back() == '\n');
        // every remaining byte before the trailing newline belongs to complete code points
        assert(utf8_utils::safe_truncate_length(history, history.size() - 1) == history.size() - 1);
    }

    std::cout << "test_ui_shared_state: PASS\n";
    return 0;
}
