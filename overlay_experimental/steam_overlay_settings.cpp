// "GBE settings" window of the overlay: edit all configs.*.ini values and the list files,
// see where each value comes from, export/import zips, compare with a friend.
// The data side lives in dll/settings_editor.cpp, this file is only the UI.

#include "overlay/steam_overlay.h"

#ifdef EMU_OVERLAY

#include "dll/dll.h"

#ifdef __WINDOWS__
#include <shellapi.h>
#else
#include <unistd.h>
#include <sys/wait.h>
#endif

using namespace gbe_settings;

namespace {

enum GS_Text : int {
    GS_WindowTitle,
    GS_Button,
    GS_RestartHint,
    GS_FolderLocal,
    GS_FolderLocalSave,
    GS_FolderLocalSaveOff,
    GS_FolderGlobal,
    GS_FolderGlobalIgnored,
    GS_Reload,
    GS_CopyAllGlobal,
    GS_Filter,
    GS_ColKey,
    GS_ColValue,
    GS_ColSource,
    GS_ColAction,
    GS_SrcDefault,
    GS_SrcGlobal,
    GS_SrcLocal,
    GS_SrcLocalSave,
    GS_TakeLocal,
    GS_Reset,
    GS_ResetTip,
    GS_OverriddenTip,
    GS_DefaultIs,
    GS_Add,
    GS_TabLists,
    GS_TabTransfer,
    GS_TabCompare,
    GS_ListSave,
    GS_ListDeleteFile,
    GS_ListRevert,
    GS_ListMissing,
    GS_ListEmptyEveryone,
    GS_ListFromGlobal,
    GS_ExportPersonal,
    GS_Export,
    GS_Exported,
    GS_OpenFolder,
    GS_ImportFolder,
    GS_Refresh,
    GS_NoImports,
    GS_ImportInfo,
    GS_ImportOtherApp,
    GS_ImportNoChanges,
    GS_ImportApply,
    GS_Imported,
    GS_ColFile,
    GS_ColCurrent,
    GS_ColNew,
    GS_CompareFriend,
    GS_CompareStart,
    GS_CompareWaiting,
    GS_CompareTimeout,
    GS_CompareSame,
    GS_CompareCount,
    GS_CompareOtherApp,
    GS_ColMine,
    GS_ColTheirs,
    GS_TakeOver,
    GS_TakeOverAll,
    GS_DataOnlyExport,
    GS_NotSet,
    GS_Missing,
    GS_Lines,
    GS_CompareMenu,
    GS_NoFriends,
    GS_Error,
    GS_Saved,
    GS_Copied,
    GS_PersonalTip,
    GS_Delete,

    GS_Count
};

struct GS_Pair { const char *en; const char *de; };

// shortcut: English + German only, other languages show English; move into steam_overlay_translations.h when translated
const GS_Pair gs_texts[GS_Count] = {
    { "GBE settings", "GBE-Einstellungen" },
    { "GBE settings", "GBE-Einstellungen" },
    { "Saved. Changes apply after restarting the game.", "Gespeichert. Änderungen wirken nach einem Neustart des Spiels." },
    { "Local (beside the DLL): %s", "Lokal (neben der DLL): %s" },
    { "local_save: %s", "local_save: %s" },
    { "local_save: not used", "local_save: nicht aktiv" },
    { "Global: %s", "Global: %s" },
    { "Global: ignored, local_save is used", "Global: ignoriert, weil local_save aktiv ist" },
    { "Reload", "Neu laden" },
    { "Take over all global values locally (%d)", "Alle globalen Werte lokal übernehmen (%d)" },
    { "Filter", "Filter" },
    { "Key", "Schlüssel" },
    { "Value", "Wert" },
    { "Source", "Quelle" },
    { "Action", "Aktion" },
    { "default", "Standard" },
    { "global", "global" },
    { "local", "lokal" },
    { "local_save", "local_save" },
    { "Take over locally", "Lokal übernehmen" },
    { "Reset", "Zurücksetzen" },
    { "Removes the local value, then the global value or the default applies", "Entfernt den lokalen Wert, danach gilt der globale Wert oder der Standard" },
    { "The local value is overridden by local_save", "Der lokale Wert wird von local_save überschrieben" },
    { "Default: %s", "Standard: %s" },
    { "Add", "Hinzufügen" },
    { "Lists", "Listen" },
    { "Export / Import", "Export / Import" },
    { "Compare with a friend", "Mit Freund abgleichen" },
    { "Save", "Speichern" },
    { "Delete file", "Datei löschen" },
    { "Revert", "Verwerfen" },
    { "The file does not exist", "Die Datei existiert nicht" },
    { "An empty file applies to everyone.", "Eine leere Datei gilt für alle." },
    { "Comes from the global folder, saving creates a local copy.", "Kommt aus dem globalen Ordner, Speichern legt eine lokale Kopie an." },
    { "Include SteamID, name and ticket", "SteamID, Name und Ticket mitexportieren" },
    { "Export as zip", "Als Zip exportieren" },
    { "Exported to %s", "Exportiert nach %s" },
    { "Open folder", "Ordner öffnen" },
    { "Put zip files into: %s", "Zip-Dateien hier ablegen: %s" },
    { "Refresh", "Aktualisieren" },
    { "No zip files found", "Keine Zip-Dateien gefunden" },
    { "App ID %u, created %s, %d files", "App-ID %u, erstellt %s, %d Dateien" },
    { "Warning: this export belongs to another game (App ID %u)", "Achtung: Dieser Export gehört zu einem anderen Spiel (App-ID %u)" },
    { "Nothing to change, the settings are the same", "Keine Änderungen, die Einstellungen sind gleich" },
    { "Import", "Importieren" },
    { "Imported, backup in %s", "Importiert, Sicherung in %s" },
    { "File / section / key", "Datei / Abschnitt / Schlüssel" },
    { "Current", "Aktuell" },
    { "New", "Neu" },
    { "Friend", "Freund" },
    { "Compare", "Abgleichen" },
    { "Waiting for %s ...", "Warte auf %s ..." },
    { "No answer from %s. The friend needs a GBE version with this feature.", "Keine Antwort von %s. Der Freund braucht eine GBE-Version mit dieser Funktion." },
    { "Same settings as %s (SteamID, name and ticket are not compared)", "Gleiche Einstellungen wie %s (SteamID, Name und Ticket werden nicht verglichen)" },
    { "%d differences to %s", "%d Unterschiede zu %s" },
    { "%s plays another game (App ID %u)", "%s spielt ein anderes Spiel (App-ID %u)" },
    { "Mine", "Meins" },
    { "Friend", "Freund" },
    { "Take over", "Übernehmen" },
    { "Take over all", "Alle übernehmen" },
    { "Data files can only be shared via export/import", "Datendateien nur per Export/Import" },
    { "(not set)", "(nicht gesetzt)" },
    { "(missing)", "(fehlt)" },
    { "%d lines", "%d Zeilen" },
    { "Compare settings", "Einstellungen abgleichen" },
    { "No friends online", "Keine Freunde online" },
    { "Error: %s", "Fehler: %s" },
    { "Saved %s", "%s gespeichert" },
    { "%d values copied", "%d Werte übernommen" },
    { "Personal value, never sent to friends", "Persönlicher Wert, wird nie an Freunde geschickt" },
    { "Delete", "Löschen" },
};

constexpr int german_language_index = 10; // valid_languages[] in steam_overlay.cpp

const ImVec4 color_ok{ 0.3f, 0.85f, 0.3f, 1.0f };
const ImVec4 color_warn{ 1.0f, 0.75f, 0.2f, 1.0f };
const ImVec4 color_error{ 1.0f, 0.35f, 0.35f, 1.0f };
const ImVec4 color_dim{ 0.6f, 0.6f, 0.6f, 1.0f };
const ImVec4 color_local_save{ 0.35f, 0.8f, 1.0f, 1.0f };

std::string key_id(const Ini_Key &key)
{
    return key.file + "|" + key.section + "|" + key.key;
}

std::string fmt(const char *format, const std::string &a)
{
    char buf[1024]{};
    snprintf(buf, sizeof(buf), format, a.c_str());
    return buf;
}

std::string short_value(const std::string &v, size_t max = 60)
{
    std::string out = v.substr(0, v.find('\n'));
    if (out.size() > max || out.size() != v.size()) out = out.substr(0, std::min(out.size(), max)) + "...";
    return out;
}

int count_lines(const std::string &s)
{
    if (s.empty()) return 0;
    int n = (int)std::count(s.begin(), s.end(), '\n');
    return s.back() == '\n' ? n : n + 1;
}

void open_folder(const std::string &path)
{
    std::error_code ec{};
    std::filesystem::create_directories(std::filesystem::u8path(path), ec);
#ifdef __WINDOWS__
    auto wpath = common_helpers::to_wstr(path);
    ShellExecuteW(NULL, L"open", wpath.c_str(), NULL, NULL, SW_SHOWNORMAL);
#else
#if defined(__APPLE__)
    const char *opener = "open";
#else
    const char *opener = "xdg-open";
#endif
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) execlp(opener, opener, path.c_str(), (char *)nullptr);
        _exit(0);
    } else if (pid > 0) {
        waitpid(pid, nullptr, 0);
    }
#endif
}

std::string timestamp()
{
    char buf[32]{};
    std::time_t now = std::time(nullptr);
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", std::localtime(&now));
    return buf;
}

}

const char* Steam_Overlay::gbe_text(int id) const
{
    if (id < 0 || id >= GS_Count) return "";
    return current_language == german_language_index ? gs_texts[id].de : gs_texts[id].en;
}

bool Steam_Overlay::gbe_settings_button()
{
    return ImGui::Button(gbe_text(GS_Button));
}

bool Steam_Overlay::gbe_compare_button()
{
    return ImGui::Button(gbe_text(GS_CompareMenu));
}

void Steam_Overlay::add_gbe_settings_font_text()
{
    for (const auto &t : gs_texts) {
        font_builder.AddText(t.en);
        font_builder.AddText(t.de);
    }
}

void Steam_Overlay::gbe_set_status(const std::string &text, bool error)
{
    gbe_status = error ? fmt(gbe_text(GS_Error), text) : text;
    gbe_status_error = error;
}

static void source_tag(Source source, const char *text)
{
    ImVec4 color = color_dim;
    switch (source) {
    case Source::Local: color = color_ok; break;
    case Source::LocalSave: color = color_local_save; break;
    case Source::Global: color = color_warn; break;
    default: break;
    }
    ImGui::TextColored(color, "%s", text);
}

void Steam_Overlay::render_gbe_value(const Ini_Key &key)
{
    std::string value{};
    Source source = gbe_editor->effective(key, &value);
    const Key_Schema *ks = Editor::find_schema(key);
    const std::string id = key_id(key);
    std::string error{};

    const auto save = [&](const std::string &new_value) {
        if (gbe_editor->set_local(key, new_value, error)) {
            gbe_restart_needed = true;
            gbe_set_status(fmt(gbe_text(GS_Saved), key.key + "=" + new_value), false);
        } else {
            gbe_set_status(error, true);
        }
        gbe_edit_bufs.erase(id);
    };

    ImGui::PushID(id.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN);
    Value_Type type = ks ? ks->type : Value_Type::String;
    if (type == Value_Type::Bool) {
        std::string lower = common_helpers::to_lower(common_helpers::string_strip(value));
        bool checked = lower == "1" || lower == "true" || lower == "yes" || lower == "on";
        if (ImGui::Checkbox("##v", &checked)) save(checked ? "1" : "0");
    } else if (type == Value_Type::Enum) {
        std::string preview = value;
        for (const auto &o : ks->options) {
            if (o.first == value) preview = o.first + ": " + o.second;
        }
        if (ImGui::BeginCombo("##v", preview.c_str())) {
            for (const auto &o : ks->options) {
                std::string label = o.first + ": " + o.second;
                if (ImGui::Selectable(label.c_str(), o.first == value)) save(o.first);
            }
            ImGui::EndCombo();
        }
    } else {
        auto buf = gbe_edit_bufs.find(id);
        if (buf == gbe_edit_bufs.end()) {
            std::vector<char> b(std::max<size_t>(1024, value.size() + 256), '\0');
            std::copy(value.begin(), value.end(), b.begin());
            buf = gbe_edit_bufs.emplace(id, std::move(b)).first;
        }
        ImGuiInputTextFlags flags = 0;
        if (type == Value_Type::Int) flags |= ImGuiInputTextFlags_CharsDecimal;
        if (type == Value_Type::Float) flags |= ImGuiInputTextFlags_CharsScientific;
        ImGui::InputText("##v", buf->second.data(), buf->second.size(), flags);
        // save once the user leaves the field, not on every key press
        if (ImGui::IsItemDeactivatedAfterEdit()) save(std::string(buf->second.data()));
    }
    ImGui::PopID();
}

void Steam_Overlay::render_gbe_ini_tab(const std::string &file)
{
    std::string filter = common_helpers::to_lower(gbe_filter);
    std::string error{};

    for (const auto &section : gbe_editor->sections(file)) {
        bool is_map = Editor::is_map_section(section);
        if (!ImGui::CollapsingHeader(section.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) continue;

        ImGui::PushID(section.c_str());
        if (ImGui::BeginTable("##keys", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(gbe_text(GS_ColKey), ImGuiTableColumnFlags_WidthStretch, 0.35f);
            ImGui::TableSetupColumn(gbe_text(GS_ColValue), ImGuiTableColumnFlags_WidthStretch, 0.35f);
            ImGui::TableSetupColumn(gbe_text(GS_ColSource), ImGuiTableColumnFlags_WidthStretch, 0.12f);
            ImGui::TableSetupColumn(gbe_text(GS_ColAction), ImGuiTableColumnFlags_WidthStretch, 0.18f);
            ImGui::TableHeadersRow();

            for (const auto &k : gbe_editor->keys(file, section)) {
                Ini_Key key{ file, section, k };
                const Key_Schema *ks = Editor::find_schema(key);
                if (!filter.empty() && common_helpers::to_lower(k).find(filter) == std::string::npos &&
                    (!ks || common_helpers::to_lower(ks->description).find(filter) == std::string::npos)) {
                    continue;
                }

                std::string value{};
                Source source = gbe_editor->effective(key, &value);

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(k.c_str());
                if (ImGui::BeginItemTooltip()) {
                    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
                    if (ks && ks->description.size()) ImGui::TextUnformatted(ks->description.c_str());
                    if (ks) ImGui::Text(gbe_text(GS_DefaultIs), ks->default_value.c_str());
                    if (Editor::is_personal(key)) ImGui::TextColored(color_warn, "%s", gbe_text(GS_PersonalTip));
                    ImGui::PopTextWrapPos();
                    ImGui::EndTooltip();
                }

                ImGui::TableSetColumnIndex(1);
                render_gbe_value(key);

                ImGui::TableSetColumnIndex(2);
                static const int source_text[] = { GS_SrcDefault, GS_SrcGlobal, GS_SrcLocal, GS_SrcLocalSave };
                source_tag(source, gbe_text(source_text[(int)source]));
                if (gbe_editor->local_overridden(key)) ImGui::SetItemTooltip("%s", gbe_text(GS_OverriddenTip));

                ImGui::TableSetColumnIndex(3);
                ImGui::PushID(k.c_str());
                if (source == Source::Global && ImGui::SmallButton(gbe_text(GS_TakeLocal))) {
                    if (gbe_editor->set_local(key, value, error)) {
                        gbe_restart_needed = true;
                        gbe_set_status(fmt(gbe_text(GS_Saved), k), false);
                    } else {
                        gbe_set_status(error, true);
                    }
                }
                if (gbe_editor->value_in(Source::Local, key)) {
                    if (source == Source::Global) ImGui::SameLine();
                    // in DLC/path lists removing the local value removes the entry
                    if (ImGui::SmallButton(gbe_text(is_map ? GS_Delete : GS_Reset))) {
                        if (gbe_editor->remove_local(key, error)) {
                            gbe_restart_needed = true;
                            gbe_edit_bufs.erase(key_id(key));
                        } else {
                            gbe_set_status(error, true);
                        }
                    }
                    ImGui::SetItemTooltip("%s", gbe_text(GS_ResetTip));
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        // free keys like DLC IDs or app paths
        if (is_map) {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
            ImGui::InputTextWithHint("##newkey", gbe_text(GS_ColKey), gbe_new_map_key, sizeof(gbe_new_map_key));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 20);
            ImGui::InputTextWithHint("##newvalue", gbe_text(GS_ColValue), gbe_new_map_value, sizeof(gbe_new_map_value));
            ImGui::SameLine();
            std::string new_key = common_helpers::string_strip(gbe_new_map_key);
            ImGui::BeginDisabled(new_key.empty());
            if (ImGui::Button(gbe_text(GS_Add))) {
                if (gbe_editor->set_local(Ini_Key{ file, section, new_key }, gbe_new_map_value, error)) {
                    gbe_restart_needed = true;
                    gbe_new_map_key[0] = '\0';
                    gbe_new_map_value[0] = '\0';
                } else {
                    gbe_set_status(error, true);
                }
            }
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }
}

void Steam_Overlay::render_gbe_lists_tab()
{
    std::string error{};
    if (ImGui::BeginChild("##listnames", ImVec2(ImGui::GetFontSize() * 16, 0), ImGuiChildFlags_Borders)) {
        for (const auto &name : Editor::list_files()) {
            std::string content{};
            Source source = gbe_editor->list_content(name, content);
            if (ImGui::Selectable(name.c_str(), gbe_list_name == name)) {
                gbe_list_name = name;
                gbe_list_buf.assign(std::max<size_t>(64 * 1024, content.size() + 4096), '\0');
                std::copy(content.begin(), content.end(), gbe_list_buf.begin());
            }
            ImGui::SameLine();
            static const int source_text[] = { GS_SrcDefault, GS_SrcGlobal, GS_SrcLocal, GS_SrcLocalSave };
            source_tag(source, source == Source::Default ? "-" : gbe_text(source_text[(int)source]));
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();

    if (ImGui::BeginChild("##listedit")) {
        if (gbe_list_name.size() && gbe_list_buf.size()) {
            std::string content{};
            Source source = gbe_editor->list_content(gbe_list_name, content);
            ImGui::TextUnformatted(gbe_list_name.c_str());
            if (source == Source::Default) ImGui::TextColored(color_dim, "%s", gbe_text(GS_ListMissing));
            if (source == Source::Global || source == Source::LocalSave) ImGui::TextColored(color_warn, "%s", gbe_text(GS_ListFromGlobal));
            if (gbe_list_name == "auto_accept_invite.txt" || gbe_list_name == "auto_send_invite.txt") {
                ImGui::TextColored(color_warn, "%s", gbe_text(GS_ListEmptyEveryone));
            }

            ImGui::InputTextMultiline("##content", gbe_list_buf.data(), gbe_list_buf.size(),
                ImVec2(-FLT_MIN, -ImGui::GetFrameHeightWithSpacing() * 1.5f), ImGuiInputTextFlags_AllowTabInput);

            if (ImGui::Button(gbe_text(GS_ListSave))) {
                if (gbe_editor->write_list(gbe_list_name, std::string(gbe_list_buf.data()), error)) {
                    gbe_restart_needed = true;
                    gbe_set_status(fmt(gbe_text(GS_Saved), gbe_list_name), false);
                } else {
                    gbe_set_status(error, true);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button(gbe_text(GS_ListRevert))) {
                gbe_list_buf.assign(std::max<size_t>(64 * 1024, content.size() + 4096), '\0');
                std::copy(content.begin(), content.end(), gbe_list_buf.begin());
            }
            if (source == Source::Local) {
                ImGui::SameLine();
                if (ImGui::Button(gbe_text(GS_ListDeleteFile))) {
                    if (gbe_editor->delete_list(gbe_list_name, error)) {
                        gbe_restart_needed = true;
                        std::string remaining{};
                        gbe_editor->list_content(gbe_list_name, remaining);
                        gbe_list_buf.assign(std::max<size_t>(64 * 1024, remaining.size() + 4096), '\0');
                        std::copy(remaining.begin(), remaining.end(), gbe_list_buf.begin());
                    } else {
                        gbe_set_status(error, true);
                    }
                }
            }
        }
    }
    ImGui::EndChild();
}

void Steam_Overlay::render_gbe_transfer_tab()
{
    const std::string save_dir = local_storage->get_current_save_directory();
    const std::string export_dir = save_dir + "exports" + PATH_SEPARATOR;
    const std::string import_dir = save_dir + "imports" + PATH_SEPARATOR;
    const uint32 appid = settings->get_local_game_id().AppID();
    std::string error{};

    ImGui::SeparatorText(gbe_text(GS_Export));
    ImGui::Checkbox(gbe_text(GS_ExportPersonal), &gbe_export_personal);
    if (ImGui::Button(gbe_text(GS_Export))) {
        std::string path = export_dir + "gbe_settings_" + std::to_string(appid) + "_" + timestamp() + ".zip";
        if (gbe_editor->export_zip(path, appid, gbe_export_personal, error)) {
            gbe_set_status(fmt(gbe_text(GS_Exported), path), false);
        } else {
            gbe_set_status(error, true);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button((std::string(gbe_text(GS_OpenFolder)) + "##export").c_str())) open_folder(export_dir);

    ImGui::SeparatorText(gbe_text(GS_ImportApply));
    ImGui::TextWrapped(gbe_text(GS_ImportFolder), import_dir.c_str());
    if (ImGui::Button((std::string(gbe_text(GS_OpenFolder)) + "##import").c_str())) open_folder(import_dir);
    ImGui::SameLine();
    bool refresh = ImGui::Button(gbe_text(GS_Refresh));
    if (refresh || gbe_import_files.empty()) {
        static auto last_scan = std::chrono::steady_clock::time_point{};
        auto now = std::chrono::steady_clock::now();
        // scanning every frame would hit the disk 60 times a second
        if (refresh || now - last_scan > std::chrono::seconds(3)) {
            last_scan = now;
            gbe_import_files.clear();
            std::error_code ec{};
            for (const auto &entry : std::filesystem::directory_iterator(std::filesystem::u8path(import_dir), ec)) {
                if (entry.is_regular_file(ec) && common_helpers::to_lower(entry.path().extension().u8string()) == ".zip") {
                    gbe_import_files.push_back(entry.path().filename().u8string());
                }
            }
            std::sort(gbe_import_files.begin(), gbe_import_files.end());
        }
    }

    if (gbe_import_files.empty()) {
        ImGui::TextColored(color_dim, "%s", gbe_text(GS_NoImports));
        return;
    }

    for (const auto &name : gbe_import_files) {
        if (ImGui::Selectable(name.c_str(), gbe_import_selected == name)) {
            gbe_import_selected = name;
            gbe_import_preview = gbe_editor->import_preview(import_dir + name);
        }
    }

    if (!gbe_import_preview) return;
    const Import_Preview &pv = *gbe_import_preview;
    ImGui::Separator();
    if (!pv.ok) {
        ImGui::TextColored(color_error, gbe_text(GS_Error), pv.error.c_str());
        return;
    }

    uint32 zip_appid = pv.manifest.value("appid", 0u);
    std::string created = pv.manifest.value("created", "");
    int files = pv.manifest.contains("files") ? (int)pv.manifest["files"].size() : 0;
    ImGui::Text(gbe_text(GS_ImportInfo), zip_appid, created.c_str(), files);
    if (zip_appid && zip_appid != appid) ImGui::TextColored(color_warn, gbe_text(GS_ImportOtherApp), zip_appid);

    if (pv.changes.empty()) {
        ImGui::TextColored(color_ok, "%s", gbe_text(GS_ImportNoChanges));
        return;
    }

    if (ImGui::BeginTable("##importchanges", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY,
            ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 12))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(gbe_text(GS_ColFile));
        ImGui::TableSetupColumn(gbe_text(GS_ColCurrent));
        ImGui::TableSetupColumn(gbe_text(GS_ColNew));
        ImGui::TableHeadersRow();
        for (const auto &c : pv.changes) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            if (c.kind == Diff::Kind::Ini) ImGui::Text("%s / %s / %s", c.key.file.c_str(), c.key.section.c_str(), c.key.key.c_str());
            else ImGui::TextUnformatted(c.key.file.c_str());
            ImGui::TableSetColumnIndex(1);
            if (!c.mine_set) ImGui::TextColored(color_dim, "%s", gbe_text(GS_NotSet));
            else if (c.kind == Diff::Kind::Ini) ImGui::TextUnformatted(short_value(c.mine).c_str());
            else ImGui::Text(gbe_text(GS_Lines), count_lines(c.mine));
            ImGui::TableSetColumnIndex(2);
            if (c.kind == Diff::Kind::Ini) ImGui::TextUnformatted(short_value(c.theirs).c_str());
            else ImGui::Text(gbe_text(GS_Lines), count_lines(c.theirs));
        }
        ImGui::EndTable();
    }

    if (ImGui::Button(gbe_text(GS_ImportApply))) {
        std::string backup = save_dir + "settings_backups" + PATH_SEPARATOR + timestamp() + PATH_SEPARATOR;
        if (gbe_editor->import_apply(import_dir + gbe_import_selected, backup, error)) {
            gbe_restart_needed = true;
            gbe_edit_bufs.clear();
            gbe_list_name.clear();
            gbe_set_status(fmt(gbe_text(GS_Imported), backup), false);
            gbe_import_preview = gbe_editor->import_preview(import_dir + gbe_import_selected);
        } else {
            gbe_set_status(error, true);
        }
    }
}

void Steam_Overlay::gbe_start_compare(uint64 friend_id, const std::string &friend_name)
{
    gbe_compare_friend = friend_id;
    gbe_compare_friend_name = friend_name;
    gbe_compare_waiting = true;
    gbe_compare_done = false;
    gbe_compare_error.clear();
    gbe_compare_diffs.clear();
    gbe_compare_appid = 0;
    gbe_compare_sent = std::chrono::steady_clock::now();
    gbe_compare_send_to = friend_id;
    show_gbe_settings = true;
    gbe_select_compare_tab = true;
}

void Steam_Overlay::render_gbe_compare_tab()
{
    std::string error{};

    // friends online right now
    std::vector<std::pair<uint64, std::string>> online{};
    for (const auto &f : friends) online.emplace_back(f.first.id(), f.first.name());

    static uint64 selected = 0;
    std::string preview = gbe_text(GS_NoFriends);
    bool still_online = false;
    for (const auto &f : online) {
        if (f.first == selected) {
            preview = f.second;
            still_online = true;
        }
    }
    if (!still_online) selected = 0;
    if (online.size() && !selected) {
        selected = online.front().first;
        preview = online.front().second;
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16);
    if (ImGui::BeginCombo(gbe_text(GS_CompareFriend), preview.c_str())) {
        for (const auto &f : online) {
            if (ImGui::Selectable(f.second.c_str(), f.first == selected)) selected = f.first;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!selected || online.empty());
    if (ImGui::Button(gbe_text(GS_CompareStart))) gbe_start_compare(selected, preview);
    ImGui::EndDisabled();

    ImGui::Separator();
    if (!gbe_compare_friend) return;

    if (gbe_compare_waiting) {
        if (std::chrono::steady_clock::now() - gbe_compare_sent > std::chrono::seconds(10)) {
            gbe_compare_waiting = false;
            gbe_compare_request_id = 0;
            gbe_compare_error = fmt(gbe_text(GS_CompareTimeout), gbe_compare_friend_name);
        } else {
            ImGui::Text(gbe_text(GS_CompareWaiting), gbe_compare_friend_name.c_str());
            return;
        }
    }
    if (gbe_compare_error.size()) {
        ImGui::TextColored(color_error, "%s", gbe_compare_error.c_str());
        return;
    }
    if (!gbe_compare_done) return;

    uint32 my_appid = settings->get_local_game_id().AppID();
    if (gbe_compare_appid && gbe_compare_appid != my_appid) {
        char buf[256]{};
        snprintf(buf, sizeof(buf), gbe_text(GS_CompareOtherApp), gbe_compare_friend_name.c_str(), gbe_compare_appid);
        ImGui::TextColored(color_warn, "%s", buf);
    }

    if (gbe_compare_diffs.empty()) {
        ImGui::TextColored(color_ok, gbe_text(GS_CompareSame), gbe_compare_friend_name.c_str());
        return;
    }

    char count[256]{};
    snprintf(count, sizeof(count), gbe_text(GS_CompareCount), (int)gbe_compare_diffs.size(), gbe_compare_friend_name.c_str());
    ImGui::TextUnformatted(count);
    ImGui::SameLine();
    bool take_all = ImGui::Button(gbe_text(GS_TakeOverAll));

    int take_index = -1;
    if (ImGui::BeginTable("##diffs", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(gbe_text(GS_ColFile), ImGuiTableColumnFlags_WidthStretch, 0.4f);
        ImGui::TableSetupColumn(gbe_text(GS_ColMine), ImGuiTableColumnFlags_WidthStretch, 0.22f);
        ImGui::TableSetupColumn(gbe_text(GS_ColTheirs), ImGuiTableColumnFlags_WidthStretch, 0.22f);
        ImGui::TableSetupColumn(gbe_text(GS_ColAction), ImGuiTableColumnFlags_WidthStretch, 0.16f);
        ImGui::TableHeadersRow();

        const auto side = [this](const Diff &d, bool mine) {
            bool set = mine ? d.mine_set : d.theirs_set;
            const std::string &v = mine ? d.mine : d.theirs;
            if (d.kind == Diff::Kind::Ini) {
                if (set) ImGui::TextUnformatted(short_value(v).c_str());
                else ImGui::TextColored(color_dim, "%s (%s)", short_value(v).c_str(), gbe_text(GS_SrcDefault));
            } else if (!set) {
                ImGui::TextColored(color_dim, "%s", gbe_text(GS_Missing));
            } else if (d.kind == Diff::Kind::List) {
                ImGui::Text(gbe_text(GS_Lines), count_lines(v));
                if (ImGui::BeginItemTooltip()) {
                    ImGui::TextUnformatted(v.substr(0, 4000).c_str());
                    ImGui::EndTooltip();
                }
            } else {
                ImGui::TextUnformatted(v.substr(0, 12).c_str()); // sha256
            }
        };

        for (size_t i = 0; i < gbe_compare_diffs.size(); ++i) {
            const Diff &d = gbe_compare_diffs[i];
            ImGui::TableNextRow();
            ImGui::PushID((int)i);
            ImGui::TableSetColumnIndex(0);
            if (d.kind == Diff::Kind::Ini) ImGui::Text("%s / %s / %s", d.key.file.c_str(), d.key.section.c_str(), d.key.key.c_str());
            else ImGui::TextUnformatted(d.key.file.c_str());
            ImGui::TableSetColumnIndex(1);
            side(d, true);
            ImGui::TableSetColumnIndex(2);
            side(d, false);
            ImGui::TableSetColumnIndex(3);
            if (d.kind == Diff::Kind::Data) {
                ImGui::TextColored(color_dim, "-");
                ImGui::SetItemTooltip("%s", gbe_text(GS_DataOnlyExport));
            } else if (ImGui::SmallButton(gbe_text(GS_TakeOver))) {
                take_index = (int)i;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // apply after drawing, the list shrinks
    for (size_t i = gbe_compare_diffs.size(); i-- > 0;) {
        const Diff &d = gbe_compare_diffs[i];
        if (d.kind == Diff::Kind::Data) continue;
        if (!take_all && take_index != (int)i) continue;
        if (gbe_editor->apply(d, error)) {
            gbe_restart_needed = true;
            gbe_edit_bufs.erase(key_id(d.key));
            if (d.kind == Diff::Kind::List && d.key.file == gbe_list_name) gbe_list_name.clear();
            gbe_compare_diffs.erase(gbe_compare_diffs.begin() + i);
        } else {
            gbe_set_status(error, true);
            break;
        }
    }
}

void Steam_Overlay::render_gbe_settings_window()
{
    if (!show_gbe_settings) return;
    if (!gbe_editor) gbe_editor = std::make_unique<Editor>();

    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 55, ImGui::GetFontSize() * 40), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(1.0f);
    std::string title = std::string(gbe_text(GS_WindowTitle)) + "###gbe_settings_window";
    if (ImGui::Begin(title.c_str(), &show_gbe_settings)) {
        const Settings_Config_Folders &folders = gbe_editor->folders();
        ImGui::TextColored(color_ok, gbe_text(GS_FolderLocal), folders.local.c_str());
        if (folders.local_save.size()) ImGui::TextColored(color_local_save, gbe_text(GS_FolderLocalSave), folders.local_save.c_str());
        else ImGui::TextColored(color_dim, "%s", gbe_text(GS_FolderLocalSaveOff));
        if (folders.global.size()) ImGui::TextColored(color_warn, gbe_text(GS_FolderGlobal), folders.global.c_str());
        else ImGui::TextColored(color_dim, "%s", gbe_text(GS_FolderGlobalIgnored));

        if (ImGui::Button(gbe_text(GS_Reload))) {
            gbe_editor->reload();
            gbe_edit_bufs.clear();
            gbe_list_name.clear();
            gbe_status.clear();
        }

        // values that come from the global folder right now
        int global_count = 0;
        for (const auto &file : Editor::ini_files()) {
            for (const auto &section : gbe_editor->sections(file)) {
                for (const auto &k : gbe_editor->keys(file, section)) {
                    if (gbe_editor->effective(Ini_Key{ file, section, k }) == Source::Global) ++global_count;
                }
            }
        }
        if (global_count) {
            ImGui::SameLine();
            char label[256]{};
            snprintf(label, sizeof(label), gbe_text(GS_CopyAllGlobal), global_count);
            if (ImGui::Button(label)) {
                std::string error{};
                int copied = gbe_editor->copy_to_local(Source::Global, error);
                if (copied < 0) {
                    gbe_set_status(error, true);
                } else {
                    char msg[128]{};
                    snprintf(msg, sizeof(msg), gbe_text(GS_Copied), copied);
                    gbe_set_status(msg, false);
                    gbe_restart_needed = gbe_restart_needed || copied > 0;
                    gbe_edit_bufs.clear();
                }
            }
        }

        if (gbe_restart_needed) ImGui::TextColored(color_warn, "%s", gbe_text(GS_RestartHint));
        if (gbe_status.size()) ImGui::TextColored(gbe_status_error ? color_error : color_ok, "%s", gbe_status.c_str());

        if (ImGui::BeginTabBar("##gbe_tabs")) {
            static const char *ini_tab_names[] = { "Main", "App", "User", "Overlay" };
            const auto &files = Editor::ini_files();
            for (size_t i = 0; i < files.size(); ++i) {
                if (ImGui::BeginTabItem((std::string(ini_tab_names[i]) + "##" + files[i]).c_str())) {
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 15);
                    ImGui::InputTextWithHint("##filter", gbe_text(GS_Filter), gbe_filter, sizeof(gbe_filter));
                    if (ImGui::BeginChild("##ini")) render_gbe_ini_tab(files[i]);
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
            }
            if (ImGui::BeginTabItem(gbe_text(GS_TabLists))) {
                render_gbe_lists_tab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(gbe_text(GS_TabTransfer))) {
                if (ImGui::BeginChild("##transfer")) render_gbe_transfer_tab();
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGuiTabItemFlags compare_flags = gbe_select_compare_tab ? ImGuiTabItemFlags_SetSelected : 0;
            gbe_select_compare_tab = false;
            if (ImGui::BeginTabItem(gbe_text(GS_TabCompare), nullptr, compare_flags)) {
                render_gbe_compare_tab();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

// steam callback thread, global_mutex is held
void Steam_Overlay::gbe_send_compare_request()
{
    uint64 friend_id = gbe_compare_send_to.exchange(0);
    if (!friend_id) return;

    // any non-zero number, only used to match the answer
    uint64 request_id = (uint64)std::chrono::steady_clock::now().time_since_epoch().count() ^ friend_id;
    if (!request_id) request_id = 1;
    gbe_compare_request_id = request_id;

    Common_Message msg{};
    msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
    msg.set_dest_id(friend_id);
    Settings_Sync *sync = new Settings_Sync();
    sync->set_type(Settings_Sync::REQUEST);
    sync->set_request_id(request_id);
    msg.set_allocated_settings_sync(sync);
    PRINT_DEBUG("asking %llu for their settings", friend_id);
    network->sendTo(&msg, true);
}

// network callback, global_mutex is held
void Steam_Overlay::gbe_compare_response(Common_Message *msg)
{
    const Settings_Sync &sync = msg->settings_sync();
    if (sync.type() != Settings_Sync::RESPONSE) return;
    uint64 expected = gbe_compare_request_id;
    if (!expected || sync.request_id() != expected) return;
    gbe_compare_request_id = 0;

    // reads the files outside of overlay_mutex, the render thread keeps drawing meanwhile
    Editor editor{};
    std::string error{};
    std::vector<Diff> diffs = editor.compare(sync.snapshot(), error);
    uint32 their_appid = 0;
    try {
        their_appid = nlohmann::json::parse(sync.snapshot()).value("appid", 0u);
    } catch (...) {}

    std::lock_guard<std::recursive_mutex> lock(overlay_mutex);
    if (msg->source_id() != gbe_compare_friend) return;
    gbe_compare_waiting = false;
    gbe_compare_done = error.empty();
    gbe_compare_error = error.size() ? fmt(gbe_text(GS_Error), error) : std::string();
    gbe_compare_diffs = std::move(diffs);
    gbe_compare_appid = their_appid;
    // the window shows the comparison against the files on disk, keep its view in sync
    if (gbe_editor) gbe_editor->reload();
    gbe_edit_bufs.clear();
}

#endif // EMU_OVERLAY
