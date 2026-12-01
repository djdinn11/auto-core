/**
 * \file components_list_detail.hpp
 * \brief Pure parse of `components.list` `[components]` and `*_ac.exe` discovery.
 *
 * Shared by the DLL logging configuration and Main. Included by
 * Catch2 tests. Not a module interface.
 *
 * Names are case-sensitive and lowercase-only. Invalid names are not
 * normalized. `discover_ac_executables` returns every valid `*_ac.exe`
 * name. Callers decide which names are hosted.
 */
#pragma once

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace ac::config::components_list {

    struct MalformedValue {
        std::string name;
        std::string value;
    };

    struct ParseResult {
        bool ok {false};
        std::string error;
        std::vector<std::string> enabled;
        std::vector<std::string> listed;
        std::vector<std::string> invalid_names;
        std::vector<MalformedValue> malformed_values;
    };

    struct RuntimeCatalog {
        ParseResult result;
        bool used_discovery {false};
        std::string io_error;
    };

    enum class ListedEnablement {
        enabled,
        disabled,
        unavailable
    };

    /** List name for `app\auto_core_log_merger.exe`. It is not a hosted component. */
    inline constexpr std::string_view log_merger_name = "log_merger";
    inline constexpr std::wstring_view log_merger_executable_filename =
        L"auto_core_log_merger.exe";

    /** List name supplied only by `app\auto_core_writer.exe`. */
    inline constexpr std::string_view writer_name = "writer";
    inline constexpr std::wstring_view writer_executable_filename =
        L"auto_core_writer.exe";

    /** List name supplied only by `app\auto_core_taskbar.exe`. */
    inline constexpr std::string_view taskbar_name = "taskbar";
    inline constexpr std::wstring_view taskbar_executable_filename =
        L"auto_core_taskbar.exe";

    /**
     * \brief Classifies one name from an already loaded parse.
     *
     * `!result.ok` is unavailable. A successful parse treats blank or `on`
     * as enabled. `off`, a malformed value, or a missing name is disabled.
     */
    [[nodiscard]]
    inline ListedEnablement listed_enablement(
        const ParseResult& result,
        const std::string_view name
    ) noexcept {
        if (!result.ok) {
            return ListedEnablement::unavailable;
        }
        const bool on = std::ranges::find(result.enabled, name) !=
            result.enabled.end();
        return on ? ListedEnablement::enabled : ListedEnablement::disabled;
    }

    [[nodiscard]]
    inline bool is_valid_component_name(const std::string_view name) noexcept {
        if (name.empty() || name.front() < 'a' || name.front() > 'z') {
            return false;
        }
        for (const char character : name) {
            const bool letter = character >= 'a' && character <= 'z';
            const bool digit = character >= '0' && character <= '9';
            if (!letter && !digit && character != '_') {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]]
    inline bool name_is_listed(
        const ParseResult& result,
        const std::string_view name
    ) noexcept {
        for (const auto& listed : result.listed) {
            if (listed == name) {
                return true;
            }
        }
        return false;
    }

    /**
     * \brief Whether discovery may offer a new `log_merger` line.
     *
     * A saved line is kept without this file. Periodic merging runs in Main.
     */
    [[nodiscard]]
    inline bool log_merger_helper_present(
        const std::filesystem::path& app_directory
    ) {
        std::error_code error;
        const bool present = std::filesystem::is_regular_file(
            app_directory / log_merger_executable_filename,
            error
        );
        return !error && present;
    }

    /**
     * \brief Whether `app\auto_core_writer.exe` can supply the `writer` key.
     *
     * `writer_ac.exe` is not a source for that key.
     */
    [[nodiscard]]
    inline bool writer_executable_present(
        const std::filesystem::path& app_directory
    ) {
        std::error_code error;
        const bool present = std::filesystem::is_regular_file(
            app_directory / writer_executable_filename,
            error
        );
        return !error && present;
    }

    /**
     * \brief Whether `app\auto_core_taskbar.exe` can supply the `taskbar` key.
     *
     * `taskbar_ac.exe` is not a source for that key.
     */
    [[nodiscard]]
    inline bool taskbar_executable_present(
        const std::filesystem::path& app_directory
    ) {
        std::error_code error;
        const bool present = std::filesystem::is_regular_file(
            app_directory / taskbar_executable_filename,
            error
        );
        return !error && present;
    }

    /**
     * \brief Automatic merge switch from an already loaded list parse.
     *
     * A missing name, a missing list, or an unreadable list stays on.
     * Blank or `on` is on. `off` and a malformed value are off.
     */
    [[nodiscard]]
    inline bool automatic_log_merge_from_list(
        const ParseResult& result
    ) noexcept {
        if (!result.ok || !name_is_listed(result, log_merger_name)) {
            return true;
        }
        return std::ranges::find(result.enabled, log_merger_name) !=
            result.enabled.end();
    }

    /**
     * \brief Whether runtime activation reads `winkey_map.cache`.
     *
     * A missing name, a missing list, or an unreadable list stays on.
     * Blank or `on` is on. `off` and a malformed value are off. The taskbar
     * authority still runs when this is off.
     */
    [[nodiscard]]
    inline bool winkey_cache_from_list(const ParseResult& result) noexcept {
        if (!result.ok || !name_is_listed(result, taskbar_name)) {
            return true;
        }
        return std::ranges::find(result.enabled, taskbar_name) !=
            result.enabled.end();
    }

    [[nodiscard]]
    inline std::string_view trim_list_line(const std::string_view value) noexcept {
        const auto first = value.find_first_not_of(" \t\r");
        if (first == std::string_view::npos) {
            return {};
        }
        const auto last = value.find_last_not_of(" \t\r");
        return value.substr(first, last - first + 1);
    }

    inline void record_unique(
        std::vector<std::string>& names,
        const std::string_view name
    ) {
        for (const auto& existing : names) {
            if (existing == name) {
                return;
            }
        }
        names.emplace_back(name);
    }

    inline void record_writer_if_present(
        std::vector<std::string>& names,
        const std::filesystem::path& app_directory
    ) {
        if (writer_executable_present(app_directory)) {
            record_unique(names, writer_name);
        }
    }

    inline void record_taskbar_if_present(
        std::vector<std::string>& names,
        const std::filesystem::path& app_directory
    ) {
        if (taskbar_executable_present(app_directory)) {
            record_unique(names, taskbar_name);
        }
    }

    [[nodiscard]]
    inline bool has_ac_exe_suffix(const std::string_view filename) noexcept {
        constexpr std::string_view suffix = "_ac.exe";
        if (filename.size() <= suffix.size()) {
            return false;
        }
        const auto tail = filename.substr(filename.size() - suffix.size());
        for (std::size_t i = 0; i < suffix.size(); ++i) {
            char character = tail[i];
            if (character >= 'A' && character <= 'Z') {
                character = static_cast<char>(character - 'A' + 'a');
            }
            if (character != suffix[i]) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]]
    inline ParseResult catalog_from_names(const std::vector<std::string>& names) {
        ParseResult result;
        result.ok = true;
        for (const auto& name : names) {
            if (!is_valid_component_name(name)) {
                continue;
            }
            record_unique(result.listed, name);
            record_unique(result.enabled, name);
        }
        return result;
    }

    [[nodiscard]]
    inline std::vector<std::string> discover_ac_executables(
        const std::filesystem::path& directory
    ) {
        std::vector<std::string> names;
        std::error_code error;
        const auto iterator = std::filesystem::directory_iterator(
            directory,
            error
        );
        if (error) {
            return names;
        }

        for (const auto& entry : iterator) {
            std::error_code status_error;
            if (!entry.is_regular_file(status_error) || status_error) {
                continue;
            }

            const auto u8_name = entry.path().filename().u8string();
            const std::string filename(u8_name.begin(), u8_name.end());
            if (!has_ac_exe_suffix(filename)) {
                continue;
            }

            const auto name = filename.substr(0, filename.size() - 7);
            if (!is_valid_component_name(name) ||
                name == "taskbar" ||
                name == "logger" ||
                name == writer_name) {
                continue;
            }
            record_unique(names, name);
        }

        std::ranges::sort(names);
        return names;
    }

    /** Places Taskbar first while preserving every other component's order. */
    inline void prioritize_taskbar(std::vector<std::string>& names) {
        const auto taskbar = std::ranges::find(names, "taskbar");
        if (taskbar != names.end()) {
            std::rotate(names.begin(), taskbar, std::next(taskbar));
        }
    }

    [[nodiscard]]
    inline ParseResult parse(const std::string_view text) {
        ParseResult result;
        std::vector<std::pair<std::string, std::string>> entries;
        std::string current_section;
        std::size_t line_start = 0;

        const auto upsert = [&](
            const std::string_view name,
            const std::string_view value
        ) {
            for (auto& entry : entries) {
                if (entry.first == name) {
                    entry.second = std::string {value};
                    return;
                }
            }
            entries.emplace_back(name, value);
        };

        while (line_start <= text.size()) {
            const auto line_end = text.find('\n', line_start);
            const auto length = line_end == std::string_view::npos
                ? text.size() - line_start
                : line_end - line_start;
            const std::string_view line =
                trim_list_line(text.substr(line_start, length));

            if (!line.empty() && !line.starts_with('#') &&
                !line.starts_with(';')) {
                if (line.starts_with('[') && line.ends_with(']')) {
                    current_section = std::string {
                        trim_list_line(line.substr(1, line.size() - 2))
                    };
                }
                else if (current_section == "components") {
                    const auto split = line.find_first_of(" \t");
                    const auto name = split == std::string_view::npos
                        ? line
                        : trim_list_line(line.substr(0, split));
                    const auto value = split == std::string_view::npos
                        ? std::string_view {}
                        : trim_list_line(line.substr(split + 1));
                    if (!is_valid_component_name(name)) {
                        record_unique(result.invalid_names, name);
                    }
                    else {
                        upsert(name, value);
                    }
                }
            }

            if (line_end == std::string_view::npos) {
                break;
            }
            line_start = line_end + 1;
        }

        for (const auto& entry : entries) {
            record_unique(result.listed, entry.first);
            const bool on = entry.second.empty() || entry.second == "on";
            if (on) {
                result.enabled.push_back(entry.first);
            }
            else if (entry.second != "off") {
                result.malformed_values.push_back(
                    {.name = entry.first, .value = entry.second}
                );
            }
        }

        result.ok = true;
        return result;
    }

    enum class ListReadStatus {
        ok,
        not_found,
        open_failed,
        read_failed
    };

    struct ListRead {
        ListReadStatus status {ListReadStatus::open_failed};
        std::string bytes;
    };

    /**
     * \brief Reads the whole file with delete sharing, then closes it.
     *
     * A failed read is not an empty catalog. An empty successful read is
     * `ok` with empty bytes.
     */
    [[nodiscard]]
    inline ListRead read_list_bytes(const std::filesystem::path& path) {
        ListRead result;
        const HANDLE handle = CreateFileW(
            path.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        if (handle == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            result.status =
                error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
                    ? ListReadStatus::not_found
                    : ListReadStatus::open_failed;
            return result;
        }

        std::string bytes;
        char buffer[4096];
        while (true) {
            DWORD read = 0;
            if (!ReadFile(handle, buffer, sizeof(buffer), &read, nullptr)) {
                CloseHandle(handle);
                result.status = ListReadStatus::read_failed;
                return result;
            }
            if (read == 0) {
                break;
            }
            bytes.append(buffer, buffer + read);
        }

        CloseHandle(handle);
        result.status = ListReadStatus::ok;
        result.bytes = std::move(bytes);
        return result;
    }

    [[nodiscard]]
    inline ParseResult load(const std::filesystem::path& path) {
        const ListRead read = read_list_bytes(path);
        if (read.status == ListReadStatus::read_failed) {
            ParseResult result;
            result.error =
                "Unable to read components.list. Run "
                "auto_core_components.exe --edit to generate it. Optional components "
                "are disabled; the file will not be created.";
            return result;
        }
        if (read.status != ListReadStatus::ok) {
            ParseResult result;
            result.error =
                "Unable to open components.list. Run "
                "auto_core_components.exe --edit to generate it. Optional components "
                "are disabled; the file will not be created.";
            return result;
        }

        return parse(read.bytes);
    }

    [[nodiscard]]
    inline RuntimeCatalog load_runtime_catalog(
        const std::filesystem::path& list_path,
        const std::filesystem::path& bin_directory,
        const std::filesystem::path& app_directory = {}
    ) {
        RuntimeCatalog catalog;
        catalog.result = load(list_path);
        if (catalog.result.ok) {
            return catalog;
        }

        catalog.io_error = catalog.result.error;
        catalog.used_discovery = true;
        auto names = discover_ac_executables(bin_directory);
        if (!app_directory.empty()) {
            record_writer_if_present(names, app_directory);
        }
        catalog.result = catalog_from_names(names);
        return catalog;
    }

} // namespace ac::config::components_list
