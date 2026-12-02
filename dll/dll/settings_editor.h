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

// Reads, edits, exports, imports and compares the emu settings (configs.*.ini and the list files)
// used by the overlay settings window. Holds no UI code.
// The emu reads the settings once at startup, every change made here applies after a restart.

#ifndef __INCLUDED_SETTINGS_EDITOR_H__
#define __INCLUDED_SETTINGS_EDITOR_H__

#include "base.h"
#include "settings_parser.h"

namespace gbe_settings {

// where the effective value of a key comes from
enum class Source : uint8 {
    Default,   // not set anywhere, the emu default applies
    Global,    // <saves folder>/settings
    Local,     // steam_settings beside the dll
    LocalSave, // <local_save_path>/settings, overrides everything
};

enum class Value_Type : uint8 {
    Bool,
    Int,
    Float,
    Enum,
    String,
};

struct Key_Schema {
    std::string file{};
    std::string section{};
    std::string key{};
    std::string description{};
    std::string default_value{};
    Value_Type type = Value_Type::String;
    std::vector<std::pair<std::string, std::string>> options{}; // value, label (Value_Type::Enum)
    std::vector<std::pair<std::string, std::string>> options_all{}; // "N=..." lines of the comment, also for bools
    bool optional = false; // only present as a commented example
};

struct Ini_Key {
    std::string file{};
    std::string section{};
    std::string key{};

    bool operator<(const Ini_Key &other) const;
    bool operator==(const Ini_Key &other) const;
};

// one difference between my settings and a friend's (or an import)
struct Diff {
    enum class Kind : uint8 { Ini, List, Data };
    Kind kind = Kind::Ini;
    Ini_Key key{};          // for List/Data only key.file is set
    std::string mine{};
    std::string theirs{};
    bool mine_set = false;   // false: default / file missing
    bool theirs_set = false;
};

struct Import_Preview {
    bool ok = false;
    std::string error{};
    nlohmann::json manifest{};
    std::vector<Diff> changes{};
};

class Editor {
public:
    // configs.*.ini file names, in display order
    static const std::vector<std::string>& ini_files();
    // line based files in steam_settings that can be edited as text
    static const std::vector<std::string>& list_files();
    // larger data files that are only exported/imported/compared by hash
    static const std::vector<std::string>& data_files();
    // sections whose keys are free (IDs, paths), edited as a key/value table
    static bool is_map_section(const std::string &section);
    // SteamID, name and secrets, never compared and only exported on request
    static bool is_personal(const Ini_Key &key);

    static const std::vector<Key_Schema>& schema();
    static const Key_Schema* find_schema(const Ini_Key &key);

    Editor();

    // re-read all sources from disk
    void reload();
    const Settings_Config_Folders& folders() const;

    // sections of a file: schema order first, then sections only found on disk
    std::vector<std::string> sections(const std::string &file) const;
    // keys of a section: schema order first, then keys only found on disk
    std::vector<std::string> keys(const std::string &file, const std::string &section) const;

    // effective value and its source, the schema default when not set anywhere
    Source effective(const Ini_Key &key, std::string *value = nullptr) const;
    // value of one source, false when the key is not set there
    bool value_in(Source source, const Ini_Key &key, std::string *value = nullptr) const;
    // a local value exists but local_save overrides it
    bool local_overridden(const Ini_Key &key) const;

    // all write functions write to the local steam_settings folder
    bool set_local(const Ini_Key &key, const std::string &value, std::string &error);
    bool remove_local(const Ini_Key &key, std::string &error);
    // copies every value that comes from the global (or local_save) folder into the local folder
    // returns the number of copied values, -1 on error
    int copy_to_local(Source from, std::string &error);

    // list file content and where it comes from (Local, or Global for files the emu also reads globally)
    Source list_content(const std::string &name, std::string &content) const;
    bool write_list(const std::string &name, const std::string &content, std::string &error);
    // deletes the local list file (a missing file is not the same as an empty one)
    bool delete_list(const std::string &name, std::string &error);

    // writes a zip with the effective settings, the list/data files and manifest.json
    bool export_zip(const std::string &zip_path, uint32 appid, bool include_personal, std::string &error) const;
    Import_Preview import_preview(const std::string &zip_path) const;
    // backs up the touched local files into backup_dir, then writes the zip content to the local folder
    bool import_apply(const std::string &zip_path, const std::string &backup_dir, std::string &error);

    // effective settings without personal values, sent to a friend
    std::string snapshot(uint32 appid) const;
    std::vector<Diff> compare(const std::string &their_snapshot, std::string &error) const;
    // takes the friend's side of a difference into the local folder (Ini and List only)
    bool apply(const Diff &diff, std::string &error);

private:
    Settings_Config_Folders cfg_folders{};
    // file -> section -> key -> value, one map per source
    using Ini_Values = std::map<std::string, std::map<std::string, std::map<std::string, std::string>>>;
    Ini_Values global_values{}, local_values{}, local_save_values{};

    const Ini_Values* values_of(Source source) const;
    std::string list_global_folder() const;
    nlohmann::json effective_ini_json(bool include_personal) const;
    bool write_file(const std::string &name, const std::string &content, std::string &error) const;
};

const char* source_name(Source source);

}

#endif // __INCLUDED_SETTINGS_EDITOR_H__
