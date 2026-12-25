// standalone self-check for dll/settings_editor.cpp, not part of the normal build
// build from a "x64 Native Tools Command Prompt" in the repo root (deps built with build_win_premake_deps.bat):
//   set D=build\deps\win\vs2022
//   cl /EHsc /std:c++17 /MT /permissive- /utf-8 /Zc:char8_t- /DUTF_CPP_CPLUSPLUS=201703L /D_CRT_SECURE_NO_WARNINGS /DCURL_STATICLIB ^
//      /I dll /I libs /I libs\utfcpp /I helpers /I sdk /I crash_printer /I proto_gen\win ^
//      /I %D%\zlib\install64\include /I %D%\mbedtls\install64\include /I %D%\protobuf\install64\include /I %D%\curl\install64\include /I %D%\libssq\include ^
//      tools\settings_schema\test_settings_editor.cpp dll\settings_editor.cpp helpers\common_helpers.cpp /Fe:test_settings_editor.exe ^
//      /link /LIBPATH:%D%\zlib\install64\lib /LIBPATH:%D%\mbedtls\install64\lib zs.lib mbedcrypto.lib Bcrypt.lib Advapi32.lib Shell32.lib Ole32.lib
// run: test_settings_editor.exe <folder that may be deleted> [x = print the parsed schema]
#include "dll/settings_editor.h"
#include <cassert>
#include <iostream>

static std::string g_root;

Settings_Config_Folders settings_config_folders()
{
    Settings_Config_Folders f{};
    f.local = g_root + "local/";
    f.global = g_root + "global/";
    if (std::getenv("SE_LOCAL_SAVE")) {
        f.local_save = g_root + "local_save/";
        f.global.clear();
    }
    return f;
}

static void write(const std::string &p, const std::string &s)
{
    std::filesystem::create_directories(std::filesystem::u8path(p).parent_path());
    std::ofstream(std::filesystem::u8path(p), std::ios::binary) << s;
}

static std::string slurp(const std::string &p)
{
    std::ifstream f(std::filesystem::u8path(p), std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; return 1; } } while (0)

using namespace gbe_settings;

int main(int argc, char **argv)
{
    g_root = std::string(argv[1]) + "/";
    std::filesystem::remove_all(g_root);

    // ---- schema
    const auto type_of = [](const char *file, const char *sec, const char *key) {
        const Key_Schema *ks = Editor::find_schema({ file, sec, key });
        return ks ? (int)ks->type : -1;
    };
    std::cout << "schema keys: " << Editor::schema().size() << "\n";
    CHECK(type_of("configs.main.ini", "main::general", "new_app_ticket") == (int)Value_Type::Bool);
    CHECK(type_of("configs.main.ini", "main::general", "steam_hardware_type") == (int)Value_Type::Enum);
    CHECK(type_of("configs.main.ini", "main::connectivity", "listen_port") == (int)Value_Type::Int);
    CHECK(type_of("configs.main.ini", "main::general", "enable_voice_chat") == (int)Value_Type::Bool);
    CHECK(type_of("configs.main.ini", "main::stats", "paginated_achievements_icons") == (int)Value_Type::Int);
    CHECK(type_of("configs.overlay.ini", "overlay::appearance", "Font_Size") == (int)Value_Type::Float);
    CHECK(type_of("configs.overlay.ini", "overlay::hotkeys", "key_combo") == (int)Value_Type::String);
    CHECK(type_of("configs.overlay.ini", "overlay::general", "show_button_achievements") == (int)Value_Type::Bool);
    CHECK(type_of("configs.app.ini", "app::dlcs", "unlock_all") == (int)Value_Type::Bool);
    CHECK(type_of("configs.app.ini", "app::dlcs", "1234") == -1); // map section example is not a key
    CHECK(type_of("configs.user.ini", "user::general", "account_steamid") == (int)Value_Type::String);
    CHECK(Editor::find_schema({ "configs.app.ini", "app::dlcs", "unlock_all" })->default_value == "1");
    CHECK(Editor::find_schema({ "configs.overlay.ini", "overlay::appearance", "Font_Override" })->default_value == "");
    CHECK(Editor::find_schema({ "configs.user.ini", "user::general", "alt_steamid" })->optional);
    for (const auto &ks : Editor::schema()) {
        static const char *tn[] = { "bool", "int", "float", "enum", "string" };
        if (argc > 2) std::cout << ks.file << " [" << ks.section << "] " << ks.key << " = '" << ks.default_value << "' " << tn[(int)ks.type] << (ks.optional ? " optional" : "") << "\n";
    }

    // ---- sources and precedence
    write(g_root + "global/configs.main.ini", "[main::connectivity]\nlisten_port=1111\noffline=1\n[main::misc]\nfree_weekend=1\n");
    write(g_root + "local/configs.main.ini", "# my comment\n[main::connectivity]\nlisten_port=2222\n");
    write(g_root + "global/configs.user.ini", "[user::general]\naccount_name=me\naccount_steamid=76561197960287930\nlanguage=german\n");
    write(g_root + "global/custom_broadcasts.txt", "10.0.0.1\n");
    write(g_root + "local/depots.txt", "1\n2\n");
    write(g_root + "local/achievements.json", "[]");

    Editor ed{};
    std::string v{};
    CHECK(ed.effective({ "configs.main.ini", "main::connectivity", "listen_port" }, &v) == Source::Local && v == "2222");
    CHECK(ed.effective({ "configs.main.ini", "main::connectivity", "offline" }, &v) == Source::Global && v == "1");
    CHECK(ed.effective({ "configs.main.ini", "main::general", "gc_token" }, &v) == Source::Default && v == "1");
    std::string content{};
    CHECK(ed.list_content("custom_broadcasts.txt", content) == Source::Global && content == "10.0.0.1\n");
    CHECK(ed.list_content("depots.txt", content) == Source::Local);
    CHECK(ed.list_content("leaderboards.txt", content) == Source::Default);

    std::string err{};
    CHECK(ed.set_local({ "configs.main.ini", "main::connectivity", "offline" }, "0", err));
    CHECK(slurp(g_root + "local/configs.main.ini").find("# my comment") != std::string::npos); // comments kept
    CHECK(ed.effective({ "configs.main.ini", "main::connectivity", "offline" }, &v) == Source::Local && v == "0");
    CHECK(ed.remove_local({ "configs.main.ini", "main::connectivity", "offline" }, err));
    Editor ed_reloaded{};
    CHECK(ed_reloaded.effective({ "configs.main.ini", "main::connectivity", "offline" }, &v) == Source::Global);

    int copied = ed.copy_to_local(Source::Global, err);
    std::cout << "copied " << copied << "\n";
    CHECK(copied == 5); // offline, free_weekend, account_name, account_steamid, language (listen_port already local)
    CHECK(ed.effective({ "configs.main.ini", "main::connectivity", "listen_port" }, &v) == Source::Local && v == "2222");
    CHECK(ed.effective({ "configs.user.ini", "user::general", "language" }, &v) == Source::Local && v == "german");

    // ---- export / import
    std::string zip = g_root + "exports/test.zip";
    CHECK(ed.export_zip(zip, 480, false, err));
    Import_Preview pv = ed.import_preview(zip);
    if (!pv.ok) std::cerr << pv.error << "\n";
    CHECK(pv.ok);
    CHECK(pv.manifest["appid"] == 480);
    for (const auto &c : pv.changes) std::cout << "change in own export: " << c.key.file << " " << c.key.section << " " << c.key.key << "\n";
    CHECK(pv.changes.size() == 0);
    // personal values are not exported
    CHECK(slurp(zip).find("76561197960287930") == std::string::npos);

    // tampered zip: change one byte of a stored file
    std::string z = slurp(zip);
    size_t pos = z.find("listen_port=2222");
    CHECK(pos != std::string::npos);
    z[pos + 12] = '9';
    write(g_root + "exports/bad.zip", z);
    Import_Preview bad = ed.import_preview(g_root + "exports/bad.zip");
    std::cout << "tampered: " << bad.error << "\n";
    CHECK(!bad.ok);

    // import into a clean local folder
    std::filesystem::remove_all(g_root + "local");
    write(g_root + "local/configs.main.ini", "[main::connectivity]\nlisten_port=3333\ndisable_networking=1\n");
    Editor ed2{};
    Import_Preview pv2 = ed2.import_preview(zip);
    CHECK(pv2.ok);
    std::cout << "changes on import: " << pv2.changes.size() << "\n";
    CHECK(ed2.import_apply(zip, g_root + "backup/", err));
    CHECK(ed2.effective({ "configs.main.ini", "main::connectivity", "listen_port" }, &v) == Source::Local && v == "2222");
    CHECK(ed2.effective({ "configs.main.ini", "main::connectivity", "disable_networking" }, &v) == Source::Local && v == "1"); // merged, not replaced
    CHECK(slurp(g_root + "backup/configs.main.ini").find("3333") != std::string::npos);
    CHECK(slurp(g_root + "local/depots.txt") == "1\n2\n");

    // ---- compare
    Editor me{};
    std::string snap = me.snapshot(480);
    CHECK(snap.find("account_name") == std::string::npos);
    std::vector<Diff> none = me.compare(snap, err);
    CHECK(none.empty());

    nlohmann::json friend_snap = nlohmann::json::parse(snap);
    friend_snap["ini"]["configs.main.ini"]["main::connectivity"]["listen_port"] = "4444";
    friend_snap["ini"]["configs.user.ini"]["user::general"]["account_name"] = "friend"; // personal, ignored
    friend_snap["ini"]["configs.main.ini"]["main::general"]["gc_token"] = "1.0"; // same as default
    friend_snap["lists"]["depots.txt"] = "1\r\n2\r\n\r\n"; // same after normalizing
    friend_snap["lists"]["auto_send_invite.txt"] = "";     // empty file = everyone, differs from missing
    friend_snap["data"]["achievements.json"] = "abc";
    std::vector<Diff> diffs = me.compare(friend_snap.dump(), err);
    for (const auto &d : diffs) std::cout << "diff: " << (int)d.kind << " " << d.key.file << " " << d.key.section << " " << d.key.key << " '" << d.mine << "' vs '" << d.theirs << "'\n";
    CHECK(diffs.size() == 3);
    for (const auto &d : diffs) {
        if (d.kind != Diff::Kind::Data) CHECK(me.apply(d, err));
    }
    CHECK(me.effective({ "configs.main.ini", "main::connectivity", "listen_port" }, &v) == Source::Local && v == "4444");
    CHECK(slurp(g_root + "local/auto_send_invite.txt") == "");
    CHECK(std::filesystem::exists(g_root + "local/auto_send_invite.txt"));

    // ---- local_save overrides local
    write(g_root + "local_save/configs.main.ini", "[main::connectivity]\nlisten_port=5555\n");
#if defined(_WIN32)
    _putenv_s("SE_LOCAL_SAVE", "1");
#else
    setenv("SE_LOCAL_SAVE", "1", 1);
#endif
    Editor ls{};
    CHECK(ls.effective({ "configs.main.ini", "main::connectivity", "listen_port" }, &v) == Source::LocalSave && v == "5555");
    CHECK(ls.local_overridden({ "configs.main.ini", "main::connectivity", "listen_port" }));
    CHECK(ls.effective({ "configs.main.ini", "main::misc", "free_weekend" }, &v) == Source::Local); // copied earlier, global now ignored

    std::cout << "ALL OK\n";
    return 0;
}
