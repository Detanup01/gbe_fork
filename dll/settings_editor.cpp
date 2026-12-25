/* This file is part of the Goldberg Emulator

   The Goldberg Emulator is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 3 of the License, or (at your option) any later version.

   The Goldberg Emulator is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the Goldberg Emulator; if not, see
   <http://www.gnu.org/licenses/>.  */

#include "dll/settings_editor.h"
#include "dll/local_storage.h"
#include "settings_schema_data.hpp"

#include "simpleini/SimpleIni.h"
#include <zlib.h>
#include <functional>
#include <tuple>
#include <ctime>

#if defined(__WINDOWS__)
    #pragma warning(push, 0)
    #include "mbedtls/sha256.h"
    #pragma warning(pop)
#else
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wall"
    #include "mbedtls/sha256.h"
    #pragma GCC diagnostic pop
#endif

namespace gbe_settings {

static constexpr const char MANIFEST_NAME[] = "manifest.json";
static constexpr const char MANIFEST_FORMAT[] = "gbe_settings";
static constexpr int MANIFEST_VERSION = 1;
static constexpr int SNAPSHOT_VERSION = 1;

// zip reader limits, imported zips are untrusted
static constexpr size_t MAX_ZIP_SIZE = 64 * 1024 * 1024;
static constexpr size_t MAX_ZIP_ENTRY_SIZE = 32 * 1024 * 1024;
static constexpr size_t MAX_ZIP_ENTRIES = 512;

// ---------------------------------------------------------------- helpers

static std::string trim(std::string_view s)
{
    return common_helpers::string_strip(s);
}

static bool parse_long(const std::string &s, long long *out = nullptr)
{
    if (s.empty()) return false;
    size_t i = (s[0] == '-' || s[0] == '+') ? 1 : 0;
    if (i >= s.size()) return false;
    for (size_t j = i; j < s.size(); ++j) {
        if (!std::isdigit((unsigned char)s[j])) return false;
    }
    if (out) {
        try { *out = std::stoll(s); } catch (...) { return false; }
    }
    return true;
}

static bool parse_double(const std::string &s, double *out = nullptr)
{
    if (s.empty()) return false;
    try {
        size_t used = 0;
        double d = std::stod(s, &used);
        if (used != s.size()) return false;
        if (out) *out = d;
        return true;
    } catch (...) {
        return false;
    }
}

static std::string read_file(const std::string &path, bool *exists = nullptr)
{
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary | std::ios::in);
    if (exists) *exists = f.is_open();
    if (!f.is_open()) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static bool write_whole_file(const std::string &path, const std::string &content, std::string &error)
{
    std::error_code ec{};
    auto p = std::filesystem::u8path(path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::out | std::ios::trunc);
    if (!f.is_open()) {
        error = "cannot write '" + path + "'";
        return false;
    }
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
    f.close();
    if (!f) {
        error = "cannot write '" + path + "'";
        return false;
    }
    return true;
}

static std::string sha256_hex(const std::string &data)
{
    unsigned char hash[32]{};
    mbedtls_sha256((const unsigned char *)data.data(), data.size(), hash, 0);
    static const char hex[] = "0123456789abcdef";
    std::string out(64, '0');
    for (int i = 0; i < 32; ++i) {
        out[i * 2] = hex[hash[i] >> 4];
        out[i * 2 + 1] = hex[hash[i] & 0x0F];
    }
    return out;
}

// line endings and trailing whitespace don't matter for list files
static std::string normalize_list(const std::string &content)
{
    std::string out{};
    std::istringstream in(content);
    std::string line{};
    std::vector<std::string> lines{};
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        lines.push_back(line);
    }
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    for (const auto &l : lines) out.append(l).append("\n");
    return out;
}

// "1" == "true", "20" == "20.0"
static bool same_value(const std::string &a, const std::string &b)
{
    std::string ta = trim(a), tb = trim(b);
    if (ta == tb) return true;
    const auto as_bool = [](std::string v, int &out) {
        v = common_helpers::to_lower(v);
        if (v == "1" || v == "true" || v == "yes" || v == "on") { out = 1; return true; }
        if (v == "0" || v == "false" || v == "no" || v == "off") { out = 0; return true; }
        return false;
    };
    int ba = 0, bb = 0;
    if (as_bool(ta, ba) && as_bool(tb, bb)) return ba == bb;
    double da = 0, db = 0;
    if (parse_double(ta, &da) && parse_double(tb, &db)) return da == db;
    return false;
}

static bool is_safe_name(const std::string &name)
{
    return !name.empty() && name.find('/') == std::string::npos && name.find('\\') == std::string::npos &&
        name.find("..") == std::string::npos && name.find(':') == std::string::npos;
}

// ---------------------------------------------------------------- minimal zip

struct Zip_Entry {
    std::string name{};
    std::string data{};
};

static void put16(std::string &s, uint16 v) { s.push_back((char)(v & 0xFF)); s.push_back((char)(v >> 8)); }
static void put32(std::string &s, uint32 v) { put16(s, (uint16)(v & 0xFFFF)); put16(s, (uint16)(v >> 16)); }
static uint16 get16(const std::string &s, size_t o) { return (uint16)((unsigned char)s[o] | ((unsigned char)s[o + 1] << 8)); }
static uint32 get32(const std::string &s, size_t o) { return (uint32)get16(s, o) | ((uint32)get16(s, o + 2) << 16); }

// stored (uncompressed) entries, every zip tool can read them
static std::string zip_write(const std::vector<Zip_Entry> &entries)
{
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
#if defined(__WINDOWS__)
    localtime_s(&tm_now, &now);
#else
    localtime_r(&now, &tm_now);
#endif
    uint16 dos_time = (uint16)((tm_now.tm_hour << 11) | (tm_now.tm_min << 5) | (tm_now.tm_sec / 2));
    uint16 dos_date = (uint16)(((tm_now.tm_year - 80) << 9) | ((tm_now.tm_mon + 1) << 5) | tm_now.tm_mday);

    std::string out{}, central{};
    for (const auto &e : entries) {
        uint32 crc = (uint32)crc32(0L, (const Bytef *)e.data.data(), (uInt)e.data.size());
        uint32 offset = (uint32)out.size();

        put32(out, 0x04034b50);
        put16(out, 20); put16(out, 0x0800); put16(out, 0); // version, flags (utf-8 names), stored
        put16(out, dos_time); put16(out, dos_date);
        put32(out, crc); put32(out, (uint32)e.data.size()); put32(out, (uint32)e.data.size());
        put16(out, (uint16)e.name.size()); put16(out, 0);
        out.append(e.name).append(e.data);

        put32(central, 0x02014b50);
        put16(central, 20); put16(central, 20); put16(central, 0x0800); put16(central, 0);
        put16(central, dos_time); put16(central, dos_date);
        put32(central, crc); put32(central, (uint32)e.data.size()); put32(central, (uint32)e.data.size());
        put16(central, (uint16)e.name.size()); put16(central, 0); put16(central, 0);
        put16(central, 0); put16(central, 0); put32(central, 0);
        put32(central, offset);
        central.append(e.name);
    }

    uint32 central_offset = (uint32)out.size();
    out.append(central);
    put32(out, 0x06054b50);
    put16(out, 0); put16(out, 0);
    put16(out, (uint16)entries.size()); put16(out, (uint16)entries.size());
    put32(out, (uint32)central.size()); put32(out, central_offset);
    put16(out, 0);
    return out;
}

// reads stored and deflated entries (zips made by Windows Explorer, 7-Zip, ...)
static bool zip_read(const std::string &zip, std::vector<Zip_Entry> &entries, std::string &error)
{
    if (zip.size() < 22) { error = "not a zip file"; return false; }

    size_t eocd = std::string::npos;
    size_t min_pos = zip.size() > 22 + 0xFFFF ? zip.size() - 22 - 0xFFFF : 0;
    for (size_t pos = zip.size() - 22 + 1; pos-- > min_pos;) {
        if (get32(zip, pos) == 0x06054b50) { eocd = pos; break; }
    }
    if (eocd == std::string::npos) { error = "not a zip file"; return false; }

    size_t count = get16(zip, eocd + 10);
    size_t cd_size = get32(zip, eocd + 12);
    size_t cd_offset = get32(zip, eocd + 16);
    if (count > MAX_ZIP_ENTRIES) { error = "too many files in the zip"; return false; }
    if (cd_offset + cd_size > zip.size()) { error = "broken zip file (zip64 is not supported)"; return false; }

    size_t total = 0;
    size_t p = cd_offset;
    for (size_t i = 0; i < count; ++i) {
        if (p + 46 > zip.size() || get32(zip, p) != 0x02014b50) { error = "broken zip directory"; return false; }
        uint16 flags = get16(zip, p + 8);
        uint16 method = get16(zip, p + 10);
        uint32 expected_crc = get32(zip, p + 16); // the central directory crc is always filled
        size_t comp_size = get32(zip, p + 20);
        size_t size = get32(zip, p + 24);
        size_t name_len = get16(zip, p + 28);
        size_t extra_len = get16(zip, p + 30);
        size_t comment_len = get16(zip, p + 32);
        size_t local_offset = get32(zip, p + 42);
        if (p + 46 + name_len > zip.size()) { error = "broken zip directory"; return false; }
        std::string name = zip.substr(p + 46, name_len);
        p += 46 + name_len + extra_len + comment_len;

        if (!name.empty() && name.back() == '/') continue; // folder entry
        if (flags & 1) { error = "encrypted zip files are not supported"; return false; }
        if (size > MAX_ZIP_ENTRY_SIZE || (total += size) > MAX_ZIP_SIZE) { error = "zip content is too large"; return false; }

        if (local_offset + 30 > zip.size() || get32(zip, local_offset) != 0x04034b50) { error = "broken zip entry '" + name + "'"; return false; }
        size_t data_offset = local_offset + 30 + get16(zip, local_offset + 26) + get16(zip, local_offset + 28);
        if (data_offset + comp_size > zip.size()) { error = "broken zip entry '" + name + "'"; return false; }

        Zip_Entry e{};
        e.name = name;
        if (method == 0) {
            if (comp_size != size) { error = "broken zip entry '" + name + "'"; return false; }
            e.data = zip.substr(data_offset, size);
        } else if (method == 8) {
            e.data.resize(size);
            z_stream zs{};
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) { error = "zlib error"; return false; }
            zs.next_in = (Bytef *)&zip[data_offset];
            zs.avail_in = (uInt)comp_size;
            zs.next_out = size ? (Bytef *)&e.data[0] : nullptr;
            zs.avail_out = (uInt)size;
            int r = inflate(&zs, Z_FINISH);
            bool good = (r == Z_STREAM_END) && zs.total_out == size;
            inflateEnd(&zs);
            if (!good) { error = "cannot unpack '" + name + "'"; return false; }
        } else {
            error = "unsupported compression in '" + name + "'";
            return false;
        }

        uint32 crc = (uint32)crc32(0L, (const Bytef *)e.data.data(), (uInt)e.data.size());
        if (crc != expected_crc) { error = "'" + name + "' is damaged (crc mismatch)"; return false; }
        entries.push_back(std::move(e));
    }
    return true;
}

// ---------------------------------------------------------------- schema

bool Ini_Key::operator<(const Ini_Key &other) const
{
    return std::tie(file, section, key) < std::tie(other.file, other.section, other.key);
}

bool Ini_Key::operator==(const Ini_Key &other) const
{
    return file == other.file && section == other.section && key == other.key;
}

const char* source_name(Source source)
{
    switch (source) {
    case Source::Global: return "global";
    case Source::Local: return "local";
    case Source::LocalSave: return "local_save";
    default: return "default";
    }
}

const std::vector<std::string>& Editor::ini_files()
{
    static const std::vector<std::string> files{ "configs.main.ini", "configs.app.ini", "configs.user.ini", "configs.overlay.ini" };
    return files;
}

const std::vector<std::string>& Editor::list_files()
{
    static const std::vector<std::string> files{
        "auto_accept_invite.txt", "auto_send_invite.txt", "custom_broadcasts.txt", "depots.txt",
        "installed_app_ids.txt", "leaderboards.txt", "purchased_keys.txt", "steam_appid.txt",
        "subscribed_groups.txt", "subscribed_groups_clans.txt", "supported_languages.txt",
    };
    return files;
}

const std::vector<std::string>& Editor::data_files()
{
    static const std::vector<std::string> files{
        "achievements.json", "stats.json", "items.json", "default_items.json", "mods.json", "branches.json", "steam_interfaces.txt",
    };
    return files;
}

bool Editor::is_map_section(const std::string &section)
{
    return section == "app::dlcs" || section == "app::paths" ||
        section == "app::cloud_save::win" || section == "app::cloud_save::linux";
}

bool Editor::is_personal(const Ini_Key &key)
{
    if (key.file == "configs.user.ini" && key.section == "user::general") {
        // identity and the auth ticket
        return key.key == "account_name" || key.key == "account_steamid" || key.key == "alt_steamid" || key.key == "ticket";
    }
    return false;
}

static std::vector<Key_Schema> parse_schema()
{
    // 0/1 switches whose comment has no "1=..." line
    static const std::set<std::string> bool_without_options{
        "enable_voice_chat", "pause_total_when_unfocused", "pause_session_when_unfocused", "force_steamhttp_success",
        "free_weekend", "use_32bit_inventory_item_ids", "create_default_dir", "create_specific_dirs",
    };
    static const std::set<std::string> map_section_keys{ "unlock_all" };

    std::vector<Key_Schema> out{};
    for (const auto &file : settings_schema_files) {
        std::string section{};
        std::vector<std::string> pending{};
        bool blank_since_key = true;
        size_t last = SIZE_MAX; // index, out reallocates

        std::istringstream in(file.example);
        std::string raw{};
        while (std::getline(in, raw)) {
            std::string line = trim(raw);
            if (line.empty()) {
                pending.clear();
                blank_since_key = true;
                continue;
            }
            if (line.front() == '[' && line.back() == ']') {
                section = line.substr(1, line.size() - 2);
                pending.clear();
                blank_since_key = true;
                last = SIZE_MAX;
                continue;
            }

            bool optional = false;
            if (line.front() == '#') {
                std::string rest = line.substr(1);
                // "#key=value" (no space) is a commented example of a real key
                size_t eq = rest.find('=');
                bool is_key = eq != std::string::npos && eq > 0 && (std::isalpha((unsigned char)rest[0]) || rest[0] == '_') &&
                    std::all_of(rest.begin(), rest.begin() + eq, [](char c) { return std::isalnum((unsigned char)c) || c == '_'; });
                if (!is_key) {
                    pending.push_back(trim(rest));
                    continue;
                }
                line = rest;
                optional = true;
            }

            size_t eq = line.find('=');
            if (eq == std::string::npos || section.empty()) continue;
            std::string key = trim(line.substr(0, eq));
            std::string value = trim(line.substr(eq + 1));
            if (Editor::is_map_section(section) && !map_section_keys.count(key)) {
                pending.clear();
                continue;
            }

            Key_Schema ks{};
            ks.file = file.name;
            ks.section = section;
            ks.key = key;
            ks.optional = optional;

            bool has_default = false;
            std::string description{};
            for (const auto &c : pending) {
                if (c.rfind("default=", 0) == 0) {
                    ks.default_value = trim(c.substr(sizeof("default=") - 1));
                    if (ks.default_value.rfind("<empty>", 0) == 0) ks.default_value.clear(); // "<empty> (disabled)"
                    has_default = true;
                    continue;
                }
                size_t oeq = c.find('=');
                if (oeq != std::string::npos && parse_long(trim(c.substr(0, oeq)))) {
                    ks.options.emplace_back(trim(c.substr(0, oeq)), trim(c.substr(oeq + 1)));
                }
                description.append(c).append("\n");
            }
            if (!description.empty()) description.pop_back();

            if (pending.empty() && !blank_since_key && last != SIZE_MAX) {
                // a group of keys sharing one comment, e.g. show_button_*
                description = out[last].description;
                ks.options = out[last].options_all;
            }
            ks.description = description;
            if (!has_default && !optional) ks.default_value = value;
            if (!has_default && optional) ks.default_value = "";

            // a default like "randomly generated ..." is a text, the example tells the type
            const std::string &type_hint = parse_double(ks.default_value) || ks.default_value.empty() ? value : ks.default_value;
            bool options_binary = !ks.options.empty() && std::all_of(ks.options.begin(), ks.options.end(), [](const std::pair<std::string, std::string> &o) {
                return o.first == "0" || o.first == "1";
            });
            if (bool_without_options.count(key) || (options_binary && (ks.default_value == "0" || ks.default_value == "1" || ks.default_value.empty()))) {
                ks.type = Value_Type::Bool;
            } else if (!ks.options.empty() && std::any_of(ks.options.begin(), ks.options.end(), [&ks](const std::pair<std::string, std::string> &o) {
                // a default outside the listed values (e.g. paginated_achievements_icons=10) is a plain number
                return o.first == ks.default_value;
            })) {
                ks.type = Value_Type::Enum;
            } else if (parse_long(type_hint)) {
                ks.type = Value_Type::Int;
            } else if (parse_double(type_hint)) {
                ks.type = Value_Type::Float;
            } else {
                ks.type = Value_Type::String;
            }
            ks.options_all = ks.options;
            if (ks.type != Value_Type::Enum) ks.options.clear();

            pending.clear();
            blank_since_key = false;
            out.push_back(std::move(ks));
            last = out.size() - 1;
        }
    }
    return out;
}

const std::vector<Key_Schema>& Editor::schema()
{
    static const std::vector<Key_Schema> s = parse_schema();
    return s;
}

const Key_Schema* Editor::find_schema(const Ini_Key &key)
{
    // called several times per key and frame by the overlay
    static const std::map<Ini_Key, const Key_Schema *> index = [] {
        std::map<Ini_Key, const Key_Schema *> m{};
        for (const auto &ks : schema()) m.emplace(Ini_Key{ ks.file, ks.section, ks.key }, &ks);
        return m;
    }();
    auto it = index.find(key);
    return it == index.end() ? nullptr : it->second;
}

// ---------------------------------------------------------------- sources

Editor::Editor()
{
    reload();
}

static void load_ini_folder(const std::string &folder, std::map<std::string, std::map<std::string, std::map<std::string, std::string>>> &values)
{
    values.clear();
    if (folder.empty()) return;

    for (const auto &file : Editor::ini_files()) {
        bool exists = false;
        std::string data = read_file(folder + file, &exists);
        if (!exists) continue;

        CSimpleIniA ini{};
        ini.SetUnicode();
        ini.SetMultiKey(false);
        if (ini.LoadData(data) != SI_OK) continue;

        auto &file_values = values[file];
        std::list<CSimpleIniA::Entry> sections{};
        ini.GetAllSections(sections);
        for (const auto &sec : sections) {
            std::list<CSimpleIniA::Entry> keys{};
            ini.GetAllKeys(sec.pItem, keys);
            for (const auto &k : keys) {
                const char *v = ini.GetValue(sec.pItem, k.pItem, "");
                file_values[sec.pItem][k.pItem] = v ? v : "";
            }
        }
    }
}

void Editor::reload()
{
    cfg_folders = settings_config_folders();
    load_ini_folder(cfg_folders.global, global_values);
    load_ini_folder(cfg_folders.local, local_values);
    load_ini_folder(cfg_folders.local_save, local_save_values);
}

const Settings_Config_Folders& Editor::folders() const
{
    return cfg_folders;
}

const Editor::Ini_Values* Editor::values_of(Source source) const
{
    switch (source) {
    case Source::Global: return &global_values;
    case Source::Local: return &local_values;
    case Source::LocalSave: return &local_save_values;
    default: return nullptr;
    }
}

bool Editor::value_in(Source source, const Ini_Key &key, std::string *value) const
{
    const Ini_Values *values = values_of(source);
    if (!values) return false;
    auto f = values->find(key.file);
    if (f == values->end()) return false;
    auto s = f->second.find(key.section);
    if (s == f->second.end()) return false;
    auto k = s->second.find(key.key);
    if (k == s->second.end()) return false;
    if (value) *value = k->second;
    return true;
}

Source Editor::effective(const Ini_Key &key, std::string *value) const
{
    // same order as load_all_config_settings(): local_save > local > global
    for (Source s : { Source::LocalSave, Source::Local, Source::Global }) {
        if (value_in(s, key, value)) return s;
    }
    if (value) {
        const Key_Schema *ks = find_schema(key);
        *value = ks ? ks->default_value : std::string();
    }
    return Source::Default;
}

bool Editor::local_overridden(const Ini_Key &key) const
{
    return value_in(Source::Local, key) && value_in(Source::LocalSave, key);
}

std::vector<std::string> Editor::sections(const std::string &file) const
{
    std::vector<std::string> out{};
    const auto add = [&out](const std::string &s) {
        if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    };
    for (const auto &ks : schema()) {
        if (ks.file == file) add(ks.section);
    }
    // map sections have no schema keys besides a few, keep them visible
    for (const auto &ks_section : { "app::dlcs", "app::paths", "app::cloud_save::win", "app::cloud_save::linux" }) {
        if (file == "configs.app.ini") add(ks_section);
    }
    for (Source s : { Source::LocalSave, Source::Local, Source::Global }) {
        auto f = values_of(s)->find(file);
        if (f == values_of(s)->end()) continue;
        for (const auto &sec : f->second) add(sec.first);
    }
    return out;
}

std::vector<std::string> Editor::keys(const std::string &file, const std::string &section) const
{
    std::vector<std::string> out{};
    for (const auto &ks : schema()) {
        if (ks.file == file && ks.section == section) out.push_back(ks.key);
    }
    std::set<std::string> extra{};
    for (Source s : { Source::LocalSave, Source::Local, Source::Global }) {
        auto f = values_of(s)->find(file);
        if (f == values_of(s)->end()) continue;
        auto sec = f->second.find(section);
        if (sec == f->second.end()) continue;
        for (const auto &k : sec->second) {
            if (std::find(out.begin(), out.end(), k.first) == out.end()) extra.insert(k.first);
        }
    }
    out.insert(out.end(), extra.begin(), extra.end());
    return out;
}

// ---------------------------------------------------------------- local writes

// loads the local ini file (keeping its comments), lets the caller change it, saves it
static bool edit_local_ini(const std::string &path, const std::function<void(CSimpleIniA &)> &change, std::string &error)
{
    CSimpleIniA ini{};
    ini.SetUnicode();
    ini.SetSpaces(false);
    ini.SetMultiKey(false);
    bool exists = false;
    std::string data = read_file(path, &exists);
    if (exists && ini.LoadData(data) != SI_OK) {
        error = "cannot parse '" + path + "'";
        return false;
    }

    change(ini);

    std::string out{};
    if (ini.Save(out, false) != SI_OK) {
        error = "cannot serialize '" + path + "'";
        return false;
    }
    return write_whole_file(path, out, error);
}

bool Editor::set_local(const Ini_Key &key, const std::string &value, std::string &error)
{
    if (cfg_folders.local.empty()) { error = "no local settings folder"; return false; }
    bool ok = edit_local_ini(cfg_folders.local + key.file, [&](CSimpleIniA &ini) {
        ini.SetValue(key.section.c_str(), key.key.c_str(), value.c_str(), nullptr, true);
    }, error);
    if (ok) local_values[key.file][key.section][key.key] = value;
    return ok;
}

bool Editor::remove_local(const Ini_Key &key, std::string &error)
{
    if (!value_in(Source::Local, key)) return true;
    bool ok = edit_local_ini(cfg_folders.local + key.file, [&](CSimpleIniA &ini) {
        ini.Delete(key.section.c_str(), key.key.c_str(), true);
    }, error);
    if (ok) {
        auto &sec = local_values[key.file][key.section];
        sec.erase(key.key);
        if (sec.empty()) local_values[key.file].erase(key.section);
    }
    return ok;
}

int Editor::copy_to_local(Source from, std::string &error)
{
    const Ini_Values *src = values_of(from);
    if (!src || from == Source::Local) return 0;

    int copied = 0;
    for (const auto &f : *src) {
        std::vector<std::pair<Ini_Key, std::string>> todo{};
        for (const auto &sec : f.second) {
            for (const auto &k : sec.second) {
                Ini_Key key{ f.first, sec.first, k.first };
                if (!value_in(Source::Local, key)) todo.emplace_back(key, k.second);
            }
        }
        if (todo.empty()) continue;

        bool ok = edit_local_ini(cfg_folders.local + f.first, [&](CSimpleIniA &ini) {
            for (const auto &t : todo) ini.SetValue(t.first.section.c_str(), t.first.key.c_str(), t.second.c_str(), nullptr, true);
        }, error);
        if (!ok) return -1;
        for (const auto &t : todo) local_values[t.first.file][t.first.section][t.first.key] = t.second;
        copied += (int)todo.size();
    }
    return copied;
}

// ---------------------------------------------------------------- list files

std::string Editor::list_global_folder() const
{
    // the emu reads these from the save folder's settings, which is the local_save one when used
    return cfg_folders.local_save.size() ? cfg_folders.local_save : cfg_folders.global;
}

Source Editor::list_content(const std::string &name, std::string &content) const
{
    bool exists = false;
    content = read_file(cfg_folders.local + name, &exists);
    if (exists) return Source::Local;

    if (name == "custom_broadcasts.txt" || name == "subscribed_groups_clans.txt") {
        std::string folder = list_global_folder();
        if (folder.size()) {
            content = read_file(folder + name, &exists);
            if (exists) return cfg_folders.local_save.size() ? Source::LocalSave : Source::Global;
        }
    }
    content.clear();
    return Source::Default;
}

bool Editor::write_file(const std::string &name, const std::string &content, std::string &error) const
{
    if (!is_safe_name(name)) { error = "invalid file name '" + name + "'"; return false; }
    if (cfg_folders.local.empty()) { error = "no local settings folder"; return false; }
    return write_whole_file(cfg_folders.local + name, content, error);
}

bool Editor::write_list(const std::string &name, const std::string &content, std::string &error)
{
    if (std::find(list_files().begin(), list_files().end(), name) == list_files().end()) {
        error = "unknown list file '" + name + "'";
        return false;
    }
    return write_file(name, content, error);
}

bool Editor::delete_list(const std::string &name, std::string &error)
{
    if (std::find(list_files().begin(), list_files().end(), name) == list_files().end()) {
        error = "unknown list file '" + name + "'";
        return false;
    }
    std::error_code ec{};
    std::filesystem::remove(std::filesystem::u8path(cfg_folders.local + name), ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- export / import

nlohmann::json Editor::effective_ini_json(bool include_personal) const
{
    nlohmann::json out = nlohmann::json::object();
    // lowest precedence first, higher ones overwrite
    for (Source s : { Source::Global, Source::Local, Source::LocalSave }) {
        for (const auto &f : *values_of(s)) {
            for (const auto &sec : f.second) {
                for (const auto &k : sec.second) {
                    if (!include_personal && is_personal(Ini_Key{ f.first, sec.first, k.first })) continue;
                    out[f.first][sec.first][k.first] = k.second;
                }
            }
        }
    }
    return out;
}

static std::string ini_text(const nlohmann::json &file_json)
{
    std::string out{};
    for (const auto &sec : file_json.items()) {
        out.append("[").append(sec.key()).append("]\n");
        for (const auto &k : sec.value().items()) {
            out.append(k.key()).append("=").append(k.value().get<std::string>()).append("\n");
        }
        out.append("\n");
    }
    return out;
}

bool Editor::export_zip(const std::string &zip_path, uint32 appid, bool include_personal, std::string &error) const
{
    std::vector<Zip_Entry> entries{};

    nlohmann::json ini = effective_ini_json(include_personal);
    for (const auto &file : ini_files()) {
        if (ini.contains(file)) entries.push_back({ file, ini_text(ini[file]) });
    }
    for (const auto &name : list_files()) {
        std::string content{};
        if (list_content(name, content) != Source::Default) entries.push_back({ name, content });
    }
    for (const auto &name : data_files()) {
        bool exists = false;
        std::string content = read_file(cfg_folders.local + name, &exists);
        if (exists) entries.push_back({ name, content });
    }

    char created[32]{};
    std::time_t now = std::time(nullptr);
    std::strftime(created, sizeof(created), "%Y-%m-%dT%H:%M:%S", std::localtime(&now));

    nlohmann::json manifest{
        { "format", MANIFEST_FORMAT },
        { "version", MANIFEST_VERSION },
        { "appid", appid },
        { "created", created },
        { "include_personal", include_personal },
        { "files", nlohmann::json::array() },
    };
    for (const auto &e : entries) {
        manifest["files"].push_back({ { "name", e.name }, { "size", e.data.size() }, { "sha256", sha256_hex(e.data) } });
    }
    entries.push_back({ MANIFEST_NAME, manifest.dump(2) });

    return write_whole_file(zip_path, zip_write(entries), error);
}

static bool load_import(const std::string &zip_path, nlohmann::json &manifest, std::map<std::string, std::string> &files, std::string &error)
{
    bool exists = false;
    std::string zip = read_file(zip_path, &exists);
    if (!exists) { error = "cannot read '" + zip_path + "'"; return false; }
    if (zip.size() > MAX_ZIP_SIZE) { error = "zip file is too large"; return false; }

    std::vector<Zip_Entry> entries{};
    if (!zip_read(zip, entries, error)) return false;

    auto m = std::find_if(entries.begin(), entries.end(), [](const Zip_Entry &e) { return e.name == MANIFEST_NAME; });
    if (m == entries.end()) { error = "manifest.json is missing"; return false; }
    try {
        manifest = nlohmann::json::parse(m->data);
    } catch (...) {
        error = "manifest.json is not valid json";
        return false;
    }
    if (manifest.value("format", "") != MANIFEST_FORMAT) { error = "not a GBE settings export"; return false; }
    if (manifest.value("version", 0) > MANIFEST_VERSION) { error = "export made by a newer GBE version"; return false; }
    if (!manifest.contains("files") || !manifest["files"].is_array()) { error = "manifest.json has no file list"; return false; }

    const auto known = [](const std::string &name) {
        for (const auto *list : { &Editor::ini_files(), &Editor::list_files(), &Editor::data_files() }) {
            if (std::find(list->begin(), list->end(), name) != list->end()) return true;
        }
        return false;
    };

    for (const auto &f : manifest["files"]) {
        std::string name = f.value("name", "");
        // only known names, a zip must never write anywhere else
        if (!is_safe_name(name) || !known(name)) { error = "unexpected file '" + name + "' in the manifest"; return false; }
        auto e = std::find_if(entries.begin(), entries.end(), [&name](const Zip_Entry &z) { return z.name == name; });
        if (e == entries.end()) { error = "'" + name + "' is listed in the manifest but missing"; return false; }
        if (sha256_hex(e->data) != f.value("sha256", "")) { error = "'" + name + "' does not match its hash in the manifest"; return false; }
        files[name] = e->data;
    }
    return true;
}

static void ini_from_text(const std::string &text, std::map<std::string, std::map<std::string, std::string>> &out)
{
    CSimpleIniA ini{};
    ini.SetUnicode();
    ini.SetMultiKey(false);
    if (ini.LoadData(text) != SI_OK) return;
    std::list<CSimpleIniA::Entry> sections{};
    ini.GetAllSections(sections);
    for (const auto &sec : sections) {
        std::list<CSimpleIniA::Entry> keys{};
        ini.GetAllKeys(sec.pItem, keys);
        for (const auto &k : keys) {
            const char *v = ini.GetValue(sec.pItem, k.pItem, "");
            out[sec.pItem][k.pItem] = v ? v : "";
        }
    }
}

Import_Preview Editor::import_preview(const std::string &zip_path) const
{
    Import_Preview preview{};
    std::map<std::string, std::string> files{};
    if (!load_import(zip_path, preview.manifest, files, preview.error)) return preview;

    for (const auto &f : files) {
        const std::string &name = f.first;
        if (std::find(ini_files().begin(), ini_files().end(), name) != ini_files().end()) {
            std::map<std::string, std::map<std::string, std::string>> values{};
            ini_from_text(f.second, values);
            for (const auto &sec : values) {
                for (const auto &k : sec.second) {
                    Diff d{};
                    d.kind = Diff::Kind::Ini;
                    d.key = Ini_Key{ name, sec.first, k.first };
                    d.mine_set = effective(d.key, &d.mine) != Source::Default;
                    d.theirs = k.second;
                    d.theirs_set = true;
                    if (!same_value(d.mine, d.theirs) || !d.mine_set) preview.changes.push_back(d);
                }
            }
        } else {
            Diff d{};
            d.kind = std::find(list_files().begin(), list_files().end(), name) != list_files().end() ? Diff::Kind::List : Diff::Kind::Data;
            d.key.file = name;
            if (d.kind == Diff::Kind::List) {
                d.mine_set = list_content(name, d.mine) != Source::Default;
            } else {
                d.mine = read_file(cfg_folders.local + name, &d.mine_set);
            }
            d.theirs = f.second;
            d.theirs_set = true;
            bool same = d.kind == Diff::Kind::List ? normalize_list(d.mine) == normalize_list(d.theirs) : d.mine == d.theirs;
            if (!same || !d.mine_set) preview.changes.push_back(d);
        }
    }
    preview.ok = true;
    return preview;
}

bool Editor::import_apply(const std::string &zip_path, const std::string &backup_dir, std::string &error)
{
    nlohmann::json manifest{};
    std::map<std::string, std::string> files{};
    if (!load_import(zip_path, manifest, files, error)) return false;
    if (cfg_folders.local.empty()) { error = "no local settings folder"; return false; }

    // back up every local file this import touches
    for (const auto &f : files) {
        bool exists = false;
        std::string current = read_file(cfg_folders.local + f.first, &exists);
        if (exists && !write_whole_file(backup_dir + f.first, current, error)) return false;
    }

    for (const auto &f : files) {
        if (std::find(ini_files().begin(), ini_files().end(), f.first) != ini_files().end()) {
            std::map<std::string, std::map<std::string, std::string>> values{};
            ini_from_text(f.second, values);
            // merge: keys of the import overwrite, other local keys stay
            bool ok = edit_local_ini(cfg_folders.local + f.first, [&](CSimpleIniA &ini) {
                for (const auto &sec : values) {
                    for (const auto &k : sec.second) ini.SetValue(sec.first.c_str(), k.first.c_str(), k.second.c_str(), nullptr, true);
                }
            }, error);
            if (!ok) return false;
        } else if (!write_file(f.first, f.second, error)) {
            return false;
        }
    }
    reload();
    return true;
}

// ---------------------------------------------------------------- compare

std::string Editor::snapshot(uint32 appid) const
{
    nlohmann::json snap{
        { "v", SNAPSHOT_VERSION },
        { "appid", appid },
        { "ini", effective_ini_json(false) },
        { "lists", nlohmann::json::object() },
        { "data", nlohmann::json::object() },
    };
    for (const auto &name : list_files()) {
        std::string content{};
        if (list_content(name, content) != Source::Default) snap["lists"][name] = content;
    }
    for (const auto &name : data_files()) {
        bool exists = false;
        std::string content = read_file(cfg_folders.local + name, &exists);
        if (exists) snap["data"][name] = sha256_hex(content);
    }
    return snap.dump();
}

std::vector<Diff> Editor::compare(const std::string &their_snapshot, std::string &error) const
{
    std::vector<Diff> diffs{};
    nlohmann::json theirs{}, mine{};
    try {
        theirs = nlohmann::json::parse(their_snapshot);
        mine = nlohmann::json::parse(snapshot(0));
    } catch (...) {
        error = "invalid settings data";
        return diffs;
    }
    if (!theirs.is_object() || !theirs.contains("ini")) {
        error = "invalid settings data";
        return diffs;
    }

    // all keys set on either side
    std::set<Ini_Key> keys{};
    for (const auto *side : { &mine, &theirs }) {
        if (!(*side)["ini"].is_object()) continue;
        for (const auto &f : (*side)["ini"].items()) {
            if (!f.value().is_object()) continue;
            for (const auto &sec : f.value().items()) {
                if (!sec.value().is_object()) continue;
                for (const auto &k : sec.value().items()) keys.insert(Ini_Key{ f.key(), sec.key(), k.key() });
            }
        }
    }

    const auto get = [](const nlohmann::json &side, const Ini_Key &key, std::string &out) {
        try {
            const auto &v = side.at("ini").at(key.file).at(key.section).at(key.key);
            out = v.is_string() ? v.get<std::string>() : v.dump();
            return true;
        } catch (...) {
            return false;
        }
    };

    for (const auto &key : keys) {
        if (is_personal(key)) continue;
        Diff d{};
        d.kind = Diff::Kind::Ini;
        d.key = key;
        const Key_Schema *ks = find_schema(key);
        std::string def = ks ? ks->default_value : std::string();
        d.mine_set = get(mine, key, d.mine);
        d.theirs_set = get(theirs, key, d.theirs);
        std::string a = d.mine_set ? d.mine : def;
        std::string b = d.theirs_set ? d.theirs : def;
        if (!d.mine_set) d.mine = def;
        if (!d.theirs_set) d.theirs = def;
        if (!same_value(a, b)) diffs.push_back(d);
    }

    for (const char *group : { "lists", "data" }) {
        std::set<std::string> names{};
        for (const auto *side : { &mine, &theirs }) {
            if (side->contains(group) && (*side)[group].is_object()) {
                for (const auto &f : (*side)[group].items()) names.insert(f.key());
            }
        }
        for (const auto &name : names) {
            Diff d{};
            d.kind = std::string(group) == "lists" ? Diff::Kind::List : Diff::Kind::Data;
            d.key.file = name;
            d.mine_set = mine[group].contains(name);
            d.theirs_set = theirs.contains(group) && theirs[group].is_object() && theirs[group].contains(name);
            if (d.mine_set) d.mine = mine[group][name].get<std::string>();
            if (d.theirs_set && theirs[group][name].is_string()) d.theirs = theirs[group][name].get<std::string>();
            bool same = d.mine_set == d.theirs_set &&
                (d.kind == Diff::Kind::List ? normalize_list(d.mine) == normalize_list(d.theirs) : d.mine == d.theirs);
            if (!same) diffs.push_back(d);
        }
    }

    return diffs;
}

bool Editor::apply(const Diff &diff, std::string &error)
{
    switch (diff.kind) {
    case Diff::Kind::Ini:
        if (is_personal(diff.key)) { error = "personal values are not taken over"; return false; }
        if (diff.theirs_set) return set_local(diff.key, diff.theirs, error);
        // the friend uses the default: an explicit default beats a global value
        if (find_schema(diff.key)) return set_local(diff.key, diff.theirs, error);
        return remove_local(diff.key, error);

    case Diff::Kind::List:
        if (diff.theirs_set) return write_list(diff.key.file, diff.theirs, error);
        return delete_list(diff.key.file, error);

    default:
        error = "data files can only be shared via export/import";
        return false;
    }
}

}
