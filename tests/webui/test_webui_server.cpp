/* Manual/integration test harness for WebUI_Server.
 * Build:
 *   ./third-party/common/linux/premake/premake5 --file=premake5.lua gmake
 *   make -C build/project/gmake/linux config=release_x64 test_webui_server
 * Run (prints "PORT <n>", then waits 30s):
 *   build/linux/gmake/release/tests/webui/test_webui_server_x64 &
 *   python3 tests/webui/test_webui_server.py <n>   # requires the `websockets` module
 */
#include "overlay/ui_shared_state.h"
#include "webui/webui_server.h"
#include "json/json.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

static std::string build_state(UiSharedState& state)
{
    nlohmann::json root;
    nlohmann::json self;
    self["name"] = "Tester";
    self["steamid"] = 123456789ULL;
    self["steamid_str"] = "123456789";
    self["appid"] = 480;
    self["lobby_id"] = state.get_invite_lobby();
    self["lobby_id_str"] = std::to_string((uint64)state.get_invite_lobby());
    root["self"] = self;
    root["has_lobby"] = state.get_i_have_lobby();
    root["invite_lobby_id"] = state.get_invite_lobby();
    nlohmann::json friends = nlohmann::json::array();
    {
        std::lock_guard<std::recursive_mutex> lock(state.mutex);
        for (const auto& item : state.friends) {
            nlohmann::json jf;
            jf["id"] = item.first.id();
            jf["id_str"] = std::to_string((uint64)item.first.id());
            jf["name"] = item.first.name();
            jf["appid"] = item.first.appid();
            jf["lobby_id"] = item.second.lobby_id;
            jf["lobby_id_str"] = std::to_string(item.second.lobby_id);
            jf["lobby_invite"] = (item.second.window_state & window_state_lobby_invite) != 0;
            jf["rich_invite"] = (item.second.window_state & window_state_rich_invite) != 0;
            jf["joinable"] = item.second.joinable;
            jf["chat_history"] = item.second.chat_history;
            friends.push_back(std::move(jf));
        }
    }
    root["friends"] = friends;
    return root.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}
int main()
{
    UiSharedState state;
    Friend bob;
    bob.set_id(1002);
    bob.set_name("Bob");
    bob.set_appid(480);
    {
        std::lock_guard<std::recursive_mutex> lock(state.mutex);
        friend_window_state st{};
        st.id = 1;
        st.lobby_id = 555;
        st.window_state = window_state_lobby_invite;
        state.friends.emplace(bob, st);
    }
    state.set_invite_lobby(777);
    state.set_i_have_lobby(true);

    std::mutex action_mutex;
    std::vector<UiAction> actions;
    WebUI_Server::Config cfg;
    cfg.port = 0;
    cfg.bind_lan = false;
    cfg.password = "testpass";
    WebUI_Server* server_ptr = nullptr;
    WebUI_Server server(cfg,
        [&]() { return build_state(state); },
        [&](const UiAction& action) {
            {
                std::lock_guard<std::mutex> lock(action_mutex);
                actions.push_back(action);
            }
            if (action.type == UiActionType::SendChatMessage) {
                std::lock_guard<std::recursive_mutex> lock(state.mutex);
                auto it = state.friends.find(bob);
                if (it != state.friends.end()) {
                    UiSharedState::append_chat_line(it->second.chat_history, "Tester: " + action.message);
                }
            }
        },
        [&]() {
            // same shape as Steam_UI_Hub::make_webui_info_json()
            nlohmann::json info;
            info["service"] = "gbe-webui";
            info["port"] = server_ptr ? static_cast<unsigned>(server_ptr->port()) : 0;
            info["requires_auth"] = true;
            return info.dump();
        });
    server_ptr = &server;
    if (!server.start()) {
        fprintf(stderr, "server start failed\n");
        return 1;
    }

    // Verify port_list selection and conflict increment.
    {
        WebUI_Server::Config pcfg;
        pcfg.port_list = "45120-45130";
        pcfg.password = "x";
        WebUI_Server s1(pcfg, [&]() { return build_state(state); }, [](const UiAction&) {});
        WebUI_Server s2(pcfg, [&]() { return build_state(state); }, [](const UiAction&) {});
        if (!s1.start() || !s2.start()) {
            fprintf(stderr, "port_list servers failed to start\n");
            return 2;
        }
        if (s1.port() < 45120 || s1.port() > 45130 || s2.port() < 45120 || s2.port() > 45130 || s1.port() == s2.port()) {
            fprintf(stderr, "port_list selection failed: %u %u\n", (unsigned)s1.port(), (unsigned)s2.port());
            return 3;
        }
        printf("PORT_LIST_OK %u %u\n", (unsigned)s1.port(), (unsigned)s2.port());
        s2.stop();
        s1.stop();
    }
    printf("PORT %u\n", static_cast<unsigned>(server.port()));
    fflush(stdout);

    std::thread actions_checker([&]() {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lock(action_mutex);
                if (actions.size() >= 3) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::lock_guard<std::mutex> lock(action_mutex);
        if (actions.size() >= 3) {
            std::string expected;
            for (int i = 0; i < 255; ++i) expected += "\xE4\xB8\xAD";
            bool ok = actions[0].type == UiActionType::InviteFriend &&
                actions[0].friend_id == 1002 &&
                actions[1].type == UiActionType::SendChatMessage &&
                actions[1].friend_id == 1002 &&
                actions[1].message == expected &&
                actions[2].type == UiActionType::JoinFriend &&
                actions[2].friend_id == 1002;
            if (!ok) {
                fprintf(stderr, "unexpected actions collected: types=%d,%d,%d ids=%llu,%llu,%llu msg_size=%zu expected_size=%zu\n",
                        (int)actions[0].type, (int)actions[1].type, (int)actions[2].type,
                        (unsigned long long)actions[0].friend_id,
                        (unsigned long long)actions[1].friend_id,
                        (unsigned long long)actions[2].friend_id,
                        actions[1].message.size(), expected.size());
            } else {
                printf("ACTIONS_OK\n");
                fflush(stdout);
            }
        }
    });
    actions_checker.detach();

    // Keep running until killed; tests connect from the host.
    std::this_thread::sleep_for(std::chrono::seconds(30));
    return 0;
}
