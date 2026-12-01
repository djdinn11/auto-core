#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <Ole2.h>
#include <OleAuto.h>
#include <UIAutomation.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include "enum_windows.h"

#include <algorithm>
#include <cctype>
#include <conio.h>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <io.h>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

import auto_core.core.component;
import auto_core.core.logging.config;
import auto_core.core.paths;
import auto_core.core.shell;
import auto_core.taskbar;

using Microsoft::WRL::ComPtr;
using taskbar_windows::ApplicationConfiguration;
using taskbar_windows::WindowInfo;
using taskbar_windows::WindowMatcher;
using taskbar_windows::ascii_lower;
using taskbar_windows::contains_insensitive;
using taskbar_windows::enumerate_windows;
using taskbar_windows::equal_insensitive;
using taskbar_windows::from_utf8;
using taskbar_windows::load_taskbar_applications;
using taskbar_windows::matches;
using taskbar_windows::to_utf8;
using taskbar_windows::trim;

ac::Component taskbar_builder {
    "taskbar_builder",
    ac::logging::config::LoggingScope {"taskbar"},
    ac::SharedLog {"taskbar"}
};

namespace {
    struct ToolConfiguration {
        std::wstring taskbar_window_class;
        std::wstring button_class;
        std::wstring application_id_prefix;
        std::wstring running_window_marker;
        std::filesystem::path applications_directory;
    };

    struct TaskbarButton {
        std::wstring name;
        std::string application_id;
        unsigned window_count {};
    };

    struct GeneratedConfiguration {
        TaskbarButton button;
        ApplicationConfiguration application;
        std::wstring reason;
        bool created {};
    };

    ToolConfiguration default_configuration() {
        return {
            .taskbar_window_class = L"Shell_TrayWnd",
            .button_class = L"Taskbar.TaskListButtonAutomationPeer",
            .application_id_prefix = L"Appid: ",
            .running_window_marker = L"running window",
            .applications_directory =
                ac::paths::taskbar_applications_directory()
        };
    }

    std::wstring take_bstr(BSTR value) {
        if (!value) return {};
        std::wstring result(value, SysStringLen(value));
        SysFreeString(value);
        return result;
    }

    std::optional<unsigned> parse_count(
        const std::wstring_view name,
        const std::wstring_view marker
    ) {
        const auto marker_position = name.find(marker);
        if (marker_position == std::wstring::npos) return 0;
        std::size_t end = marker_position;
        while (end && name[end - 1] == L' ') --end;
        std::size_t begin = end;
        while (begin && name[begin - 1] >= L'0' && name[begin - 1] <= L'9') --begin;
        if (begin == end) return std::nullopt;
        unsigned result {};
        for (std::size_t index = begin; index < end; ++index) {
            const unsigned digit = static_cast<unsigned>(name[index] - L'0');
            if (result > ((std::numeric_limits<unsigned>::max)() - digit) / 10) {
                return std::nullopt;
            }
            result = result * 10 + digit;
        }
        return result;
    }

    ComPtr<IUIAutomationCondition> property_condition(
        IUIAutomation* automation,
        const PROPERTYID property,
        const std::wstring_view setting
    ) {
        VARIANT value;
        VariantInit(&value);
        value.vt = VT_BSTR;
        value.bstrVal = SysAllocStringLen(setting.data(),
                                         static_cast<UINT>(setting.size()));
        if (!value.bstrVal) return {};
        ComPtr<IUIAutomationCondition> condition;
        const HRESULT result = automation->CreatePropertyCondition(
            property, value, &condition);
        VariantClear(&value);
        return SUCCEEDED(result) ? condition : nullptr;
    }

    std::optional<std::vector<TaskbarButton>> discover_taskbar_buttons(
        const ToolConfiguration& configuration
    ) {
        const HWND taskbar = FindWindowW(
            configuration.taskbar_window_class.c_str(), nullptr);
        if (!taskbar) return std::nullopt;
        ComPtr<IUIAutomation> automation;
        if (FAILED(CoCreateInstance(
                CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&automation)))) return std::nullopt;
        ComPtr<IUIAutomationElement> root;
        if (FAILED(automation->ElementFromHandle(taskbar, &root))) {
            return std::nullopt;
        }
        const auto condition = property_condition(
            automation.Get(), UIA_ClassNamePropertyId,
            configuration.button_class);
        ComPtr<IUIAutomationCacheRequest> cache;
        if (!condition || FAILED(automation->CreateCacheRequest(&cache)) ||
            FAILED(cache->AddProperty(UIA_NamePropertyId)) ||
            FAILED(cache->AddProperty(UIA_AutomationIdPropertyId)) ||
            FAILED(cache->put_TreeScope(TreeScope_Element)) ||
            FAILED(cache->put_AutomationElementMode(AutomationElementMode_None))) {
            return std::nullopt;
        }
        ComPtr<IUIAutomationElementArray> elements;
        if (FAILED(root->FindAllBuildCache(
                TreeScope_Descendants, condition.Get(), cache.Get(),
                &elements))) return std::nullopt;
        int length {};
        if (FAILED(elements->get_Length(&length))) return std::nullopt;
        std::vector<TaskbarButton> buttons;
        for (int index = 0; index < length; ++index) {
            ComPtr<IUIAutomationElement> element;
            BSTR raw_name {}, raw_id {};
            if (FAILED(elements->GetElement(index, &element)) ||
                FAILED(element->get_CachedName(&raw_name)) ||
                FAILED(element->get_CachedAutomationId(&raw_id))) continue;
            std::wstring name = take_bstr(raw_name);
            std::wstring id = take_bstr(raw_id);
            if (!id.starts_with(configuration.application_id_prefix)) continue;
            const auto count = parse_count(name, configuration.running_window_marker);
            std::wstring_view application_id = id;
            application_id.remove_prefix(
                configuration.application_id_prefix.size());
            const auto first = application_id.find_first_not_of(L" \t\r");
            application_id = first == std::wstring_view::npos
                ? std::wstring_view {}
                : application_id.substr(first);
            const auto utf8_id = to_utf8(application_id);
            if (count && utf8_id) buttons.push_back(TaskbarButton {
                .name = std::move(name),
                .application_id = std::move(*utf8_id),
                .window_count = *count
            });
        }
        return buttons;
    }

    std::string identity_token(const std::string_view value) {
        std::string result;
        for (const unsigned char ch : value) {
            if (std::isalnum(ch)) result.push_back(static_cast<char>(std::tolower(ch)));
        }
        return result;
    }

    const ApplicationConfiguration* find_configuration(
        const std::vector<ApplicationConfiguration>& applications,
        const TaskbarButton& button
    ) {
        const auto exact = std::ranges::find_if(applications, [&](const auto& item) {
            return !item.application_id.empty() &&
                ascii_lower(item.application_id) == ascii_lower(button.application_id);
        });
        if (exact != applications.end()) return &*exact;
        const std::string id = identity_token(button.application_id);
        const auto fallback = std::ranges::find_if(applications, [&](const auto& item) {
            const std::string key = identity_token(item.key);
            return item.application_id.empty() && !key.empty() && id.contains(key);
        });
        return fallback == applications.end() ? nullptr : &*fallback;
    }

    std::wstring display_base(std::wstring name) {
        constexpr std::wstring_view pinned = L" pinned";
        if (name.ends_with(pinned)) name.resize(name.size() - pinned.size());
        const auto marker = name.rfind(L" - ");
        if (marker != std::wstring::npos &&
            contains_insensitive(name.substr(marker + 3), L"running window")) {
            name.resize(marker);
        }
        return name;
    }

    std::string generated_key(const std::wstring_view display_name) {
        const auto utf8 = to_utf8(display_name).value_or("application");
        std::string result;
        bool separator = false;
        for (const unsigned char character : utf8) {
            if (std::isalnum(character)) {
                if (separator && !result.empty()) result.push_back('_');
                result.push_back(static_cast<char>(std::tolower(character)));
                separator = false;
            }
            else separator = true;
        }
        while (!result.empty() && result.back() == '_') result.pop_back();
        if (result.empty() || !std::isalpha(static_cast<unsigned char>(result.front()))) {
            result.insert(0, "application_");
        }
        return result;
    }

    constexpr std::string_view explorer_application_id =
        "Microsoft.Windows.Explorer";
    constexpr std::string_view firefox_application_id = "308046B0AF4A39CB";
    constexpr std::string_view firefox_private_application_id =
        "308046B0AF4A39CB;PrivateBrowsingAUMID";
    constexpr std::string_view acrobat_application_id = "AcrobatReader";
    constexpr std::wstring_view explorer_class = L"CabinetWClass";
    constexpr std::wstring_view explorer_fallback = L"C:\\Windows\\explorer.exe";
    constexpr std::wstring_view edge_fallback =
        L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe";
    constexpr std::wstring_view system32_notepad =
        L"C:\\Windows\\System32\\notepad.exe";
    constexpr std::wstring_view runtime_executable_path = L"::runtime::";

    bool is_explorer_id(const std::string_view id) {
        return ascii_lower(id) == ascii_lower(explorer_application_id);
    }

    bool is_firefox_id(const std::string_view id) {
        return ascii_lower(id) == ascii_lower(firefox_application_id);
    }

    bool is_firefox_private_id(const std::string_view id) {
        return ascii_lower(id) == ascii_lower(firefox_private_application_id);
    }

    bool is_firefox_family_id(const std::string_view id) {
        return is_firefox_id(id) || is_firefox_private_id(id);
    }

    bool is_acrobat_id(const std::string_view id) {
        return ascii_lower(id) == ascii_lower(acrobat_application_id);
    }

    bool is_windows_notepad_id(const std::string_view id) {
        return ascii_lower(id).starts_with("microsoft.windowsnotepad");
    }

    bool is_kindle_id(const std::string_view id) {
        return ascii_lower(id).starts_with("amznkindle.amazonkindlereadingapp");
    }

    bool is_edge_id(const std::string_view id) {
        const std::string lower = ascii_lower(id);
        return lower == "msedge" || lower.starts_with("msedge.");
    }

    bool identity_contains(
        const std::string_view id,
        const std::string_view key,
        const std::string_view token
    ) {
        return ascii_lower(id).contains(token) || ascii_lower(key).contains(token);
    }

    bool is_auto_core_identity(
        const std::string_view id,
        const std::string_view key = {}
    ) {
        return identity_contains(id, key, "auto_core");
    }

    bool is_itunes_identity(
        const std::string_view id,
        const std::string_view key = {}
    ) {
        return ascii_lower(id) == "apple.itunes" ||
            identity_contains(id, key, "itunes");
    }

    bool is_spotify_identity(
        const std::string_view id,
        const std::string_view key = {}
    ) {
        return identity_contains(id, key, "spotify");
    }

    bool is_discord_identity(
        const std::string_view id,
        const std::string_view key = {}
    ) {
        return ascii_lower(id) == "com.squirrel.discord.discord" ||
            identity_contains(id, key, "discord");
    }

    bool is_zoom_identity(
        const std::string_view id,
        const std::string_view key = {}
    ) {
        return ascii_lower(id).starts_with("zoom.us.") ||
            identity_contains(id, key, "zoom");
    }

    bool is_teams_identity(
        const std::string_view id,
        const std::string_view key = {}
    ) {
        return ascii_lower(id).starts_with("msteams_") ||
            identity_contains(id, key, "microsoft_teams") ||
            identity_contains(id, key, "msteams");
    }

    bool catalog_one_shot(
        const std::string_view application_id,
        const std::string_view key = {}
    ) {
        return is_auto_core_identity(application_id, key) ||
            is_itunes_identity(application_id, key) ||
            is_spotify_identity(application_id, key) ||
            is_discord_identity(application_id, key) ||
            is_zoom_identity(application_id, key) ||
            is_teams_identity(application_id, key);
    }

    WindowMatcher catalog_matcher(
        const std::string_view application_id,
        const std::string_view key = {}
    ) {
        WindowMatcher matcher;
        if (is_explorer_id(application_id)) {
            matcher.process_name = L"explorer.exe";
            matcher.window_class = std::wstring {explorer_class};
        }
        else if (is_firefox_family_id(application_id)) {
            matcher.process_name = L"firefox.exe";
            matcher.window_application_id =
                from_utf8(application_id).value_or(L"");
        }
        else if (is_acrobat_id(application_id)) {
            matcher.process_name = L"Acrobat.exe";
        }
        else if (is_auto_core_identity(application_id, key)) {
            matcher.process_name = L"auto_core.exe";
        }
        else if (is_itunes_identity(application_id, key)) {
            matcher.process_name = L"iTunes.exe";
        }
        else if (is_spotify_identity(application_id, key)) {
            matcher.process_name = L"Spotify.exe";
        }
        else if (is_discord_identity(application_id, key)) {
            matcher.process_name = L"discord.exe";
        }
        else if (is_zoom_identity(application_id, key)) {
            matcher.process_name = L"Zoom.exe";
        }
        else if (is_teams_identity(application_id, key)) {
            matcher.process_name = L"ms-teams.exe";
        }
        else if (is_windows_notepad_id(application_id)) {
            matcher.process_name = L"notepad.exe";
            matcher.executable_path = std::wstring {runtime_executable_path};
        }
        else if (is_kindle_id(application_id)) {
            matcher.process_name = L"Kindle.exe";
            matcher.executable_path = std::wstring {runtime_executable_path};
        }
        else if (is_edge_id(application_id)) {
            matcher.process_name = L"msedge.exe";
        }
        return matcher;
    }

    bool is_chrome_id(const std::string_view id) {
        return ascii_lower(id) == "chrome";
    }

    bool is_visual_studio_code_id(const std::string_view id) {
        return ascii_lower(id) == "microsoft.visualstudiocode";
    }

    bool is_visual_studio_id(const std::string_view id) {
        const std::string lower = ascii_lower(id);
        return lower.starts_with("visualstudio.") &&
            !lower.starts_with("visualstudiocode");
    }

    std::string catalog_key(
        const std::string_view application_id,
        const std::string_view key = {}
    ) {
        if (is_explorer_id(application_id)) return "file_explorer";
        if (is_firefox_id(application_id)) return "firefox";
        if (is_firefox_private_id(application_id)) return "firefox_private_browsing";
        if (is_chrome_id(application_id)) return "chrome";
        if (is_visual_studio_code_id(application_id)) return "visual_studio_code";
        if (is_visual_studio_id(application_id)) return "visual_studio";
        if (is_zoom_identity(application_id, key)) return "zoom_workplace";
        if (is_acrobat_id(application_id)) return "adobe_acrobat";
        if (is_auto_core_identity(application_id, key)) return "auto_core";
        if (is_itunes_identity(application_id, key)) return "itunes";
        if (is_spotify_identity(application_id, key)) return "spotify";
        if (is_discord_identity(application_id, key)) return "discord";
        if (is_teams_identity(application_id, key)) return "microsoft_teams";
        if (is_windows_notepad_id(application_id)) return "notepad";
        if (is_edge_id(application_id)) return "microsoft_edge";
        return {};
    }

    std::string activate_commands_for_key(const std::string& key) {
        return "taskbar_" + key;
    }

    bool is_packaged_application_id(const std::string_view application_id) {
        return application_id.contains('!');
    }

    std::wstring packaged_app_fallback(const std::string_view application_id) {
        const auto aumid = from_utf8(application_id);
        if (!aumid || aumid->empty()) return {};
        return L"shell:AppsFolder\\" + *aumid;
    }

    std::wstring catalog_fallback(const std::string_view application_id) {
        if (is_explorer_id(application_id) &&
            std::filesystem::exists(std::filesystem::path {explorer_fallback})) {
            return std::wstring {explorer_fallback};
        }
        if (is_firefox_family_id(application_id)) {
            const std::filesystem::path paths[] {
                L"C:\\Program Files\\Mozilla Firefox\\firefox.exe",
                L"C:\\Program Files (x86)\\Mozilla Firefox\\firefox.exe"
            };
            for (const auto& path : paths) {
                if (std::filesystem::exists(path)) return path.wstring();
            }
        }
        if (is_acrobat_id(application_id)) {
            return std::wstring {L"[]"};
        }
        if (is_edge_id(application_id)) {
            return std::wstring {edge_fallback};
        }
        if (is_packaged_application_id(application_id)) {
            return packaged_app_fallback(application_id);
        }
        return {};
    }

    bool usable_process_name(const std::wstring_view name) {
        return !name.empty() &&
            !equal_insensitive(name, L"Update.exe") &&
            !equal_insensitive(name, L"ApplicationFrameHost.exe");
    }

    std::wstring exe_filename(const std::wstring_view path) {
        if (path.size() < 4 ||
            !equal_insensitive(path.substr(path.size() - 4), L".exe")) {
            return {};
        }
        const auto separator = path.find_last_of(L"\\/");
        const auto name = separator == std::wstring_view::npos
            ? path : path.substr(separator + 1);
        return usable_process_name(name) ? std::wstring {name} : std::wstring {};
    }

    std::wstring process_name_from_application_id(const std::string_view id) {
        const auto wide = from_utf8(id).value_or(L"");
        if (wide.empty()) return {};
        if (const auto from_path = exe_filename(wide); !from_path.empty()) {
            return from_path;
        }
        constexpr std::wstring_view marker = L".exe.";
        if (wide.size() > static_cast<std::size_t>(
                (std::numeric_limits<int>::max)()) ||
            marker.size() > static_cast<std::size_t>(
                (std::numeric_limits<int>::max)())) {
            return {};
        }
        const int found = FindStringOrdinal(
            FIND_FROMSTART, wide.data(), static_cast<int>(wide.size()),
            marker.data(), static_cast<int>(marker.size()), TRUE);
        if (found <= 0) return {};
        const std::size_t end = static_cast<std::size_t>(found);
        std::size_t begin = end;
        while (begin > 0 && wide[begin - 1] != L'.') --begin;
        if (begin == end) return {};
        std::wstring name {wide.substr(begin, end - begin)};
        name += L".exe";
        return usable_process_name(name) ? name : std::wstring {};
    }

    std::filesystem::path user_pinned_taskbar_directory() {
        PWSTR pinned {};
        if (FAILED(SHGetKnownFolderPath(
                FOLDERID_UserPinned, 0, nullptr, &pinned))) {
            return {};
        }
        std::filesystem::path path {pinned};
        CoTaskMemFree(pinned);
        return path / L"TaskBar";
    }

    std::wstring shell_link_target(const std::filesystem::path& shortcut) {
        ComPtr<IShellLinkW> link;
        if (FAILED(CoCreateInstance(
                CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&link)))) return {};
        ComPtr<IPersistFile> persist;
        if (FAILED(link.As(&persist)) ||
            FAILED(persist->Load(shortcut.c_str(), STGM_READ))) return {};
        std::wstring value(32'768, L'\0');
        if (FAILED(link->GetPath(
                value.data(), static_cast<int>(value.size()), nullptr, 0))) {
            return {};
        }
        value.resize(std::wcslen(value.c_str()));
        return value;
    }

    std::wstring shell_link_application_id(const std::filesystem::path& shortcut) {
        ComPtr<IPropertyStore> store;
        if (FAILED(SHGetPropertyStoreFromParsingName(
                shortcut.c_str(), nullptr, GPS_DEFAULT,
                IID_PPV_ARGS(&store)))) return {};
        PROPVARIANT value;
        PropVariantInit(&value);
        if (FAILED(store->GetValue(PKEY_AppUserModel_ID, &value))) {
            PropVariantClear(&value);
            return {};
        }
        std::wstring result;
        if (value.vt == VT_LPWSTR && value.pwszVal) result = value.pwszVal;
        PropVariantClear(&value);
        return result;
    }

    std::wstring pinned_shortcut_target(const TaskbarButton& button) {
        const auto directory = user_pinned_taskbar_directory();
        std::error_code error;
        if (directory.empty() || !std::filesystem::exists(directory, error)) {
            return {};
        }
        const std::wstring base = display_base(button.name);
        const auto button_id = from_utf8(button.application_id).value_or(L"");
        std::wstring by_name;
        for (std::filesystem::directory_iterator iterator(directory, error);
             !error && iterator != std::filesystem::directory_iterator {};
             iterator.increment(error)) {
            if (!iterator->is_regular_file(error) ||
                !equal_insensitive(iterator->path().extension().wstring(), L".lnk")) {
                continue;
            }
            const auto target = shell_link_target(iterator->path());
            if (target.empty()) continue;
            const auto aumid = shell_link_application_id(iterator->path());
            if (!button_id.empty() && !aumid.empty() &&
                equal_insensitive(aumid, button_id)) {
                return target;
            }
            if (!base.empty() &&
                equal_insensitive(iterator->path().stem().wstring(), base)) {
                by_name = target;
            }
        }
        return by_name;
    }

    const TaskbarButton* owning_button(
        const WindowInfo& window,
        const std::vector<TaskbarButton>& buttons
    ) {
        if (!window.application_id.empty()) {
            const auto exact = std::ranges::find_if(buttons, [&](const auto& button) {
                const auto id = from_utf8(button.application_id).value_or(L"");
                return !id.empty() &&
                    equal_insensitive(window.application_id, id);
            });
            if (exact != buttons.end()) return &*exact;
        }
        const TaskbarButton* best {};
        std::size_t best_size {};
        unsigned ties {};
        for (const auto& button : buttons) {
            const std::wstring base = display_base(button.name);
            if (base.empty() || !contains_insensitive(window.title, base)) continue;
            if (base.size() > best_size) {
                best = &button;
                best_size = base.size();
                ties = 1;
            }
            else if (base.size() == best_size) ++ties;
        }
        return ties == 1 ? best : nullptr;
    }

    std::vector<const WindowInfo*> candidate_windows(
        const TaskbarButton& button,
        const std::vector<TaskbarButton>& buttons,
        const std::vector<WindowInfo>& windows
    ) {
        std::vector<const WindowInfo*> result;
        for (const auto& window : windows) {
            const auto* owner = owning_button(window, buttons);
            if (owner && ascii_lower(owner->application_id) ==
                ascii_lower(button.application_id)) {
                result.push_back(&window);
            }
        }
        return result;
    }

    std::wstring extract_process_name(
        const TaskbarButton& button,
        const std::vector<TaskbarButton>& buttons,
        const std::vector<WindowInfo>& windows,
        const std::wstring_view fallback
    ) {
        if (const auto from_id = process_name_from_application_id(
                button.application_id); !from_id.empty()) {
            return from_id;
        }
        std::wstring from_window;
        for (const auto* window : candidate_windows(button, buttons, windows)) {
            if (!usable_process_name(window->process_name)) continue;
            if (from_window.empty()) from_window = window->process_name;
            else if (!equal_insensitive(from_window, window->process_name)) {
                from_window.clear();
                break;
            }
        }
        if (!from_window.empty()) return from_window;
        return exe_filename(fallback);
    }

    std::wstring prompt_process_name(const TaskbarButton& button) {
        const std::wstring id = from_utf8(button.application_id).value_or(L"");
        std::wcout << L"\nCould not derive process_name for "
                   << display_base(button.name) << L".\n"
                   << L"Taskbar application_id: "
                   << (id.empty() ? L"<unknown>" : id) << L'\n';
        if (!_isatty(_fileno(stdin))) {
            std::wcout << L"No console input; leaving process_name blank.\n";
            return {};
        }
        std::wcout << L"Enter the .exe name (e.g. chrome.exe), or press Enter "
                      L"to leave blank: ";
        std::wcout.flush();
        std::wstring line;
        std::getline(std::wcin, line);
        const auto entered = trim(std::wstring_view {line});
        if (entered.empty()) return {};
        if (const auto from_path = exe_filename(entered); !from_path.empty()) {
            return from_path;
        }
        return std::wstring {entered};
    }

    std::wstring prompt_fallback_path(const TaskbarButton& button) {
        const std::wstring id = from_utf8(button.application_id).value_or(L"");
        std::wcout << L"\nCould not derive fallback executable_path for "
                   << display_base(button.name) << L".\n"
                   << L"Taskbar application_id: "
                   << (id.empty() ? L"<unknown>" : id) << L'\n';
        if (!_isatty(_fileno(stdin))) {
            std::wcout << L"No console input; leaving fallback blank.\n";
            return {};
        }
        std::wcout << L"Enter the full .exe path, [] to disable launch, or "
                      L"press Enter to leave blank: ";
        std::wcout.flush();
        std::wstring line;
        std::getline(std::wcin, line);
        auto entered = trim(std::wstring_view {line});
        if (entered.size() >= 2 &&
            ((entered.front() == L'"' && entered.back() == L'"') ||
             (entered.front() == L'\'' && entered.back() == L'\''))) {
            entered.remove_prefix(1);
            entered.remove_suffix(1);
            entered = trim(entered);
        }
        return std::wstring {entered};
    }

    std::wstring prompt_window_executable_path(const TaskbarButton& button) {
        const std::wstring id = from_utf8(button.application_id).value_or(L"");
        std::wcout << L"\nprocess_name notepad.exe is shared by more than one "
                      L"program ("
                   << display_base(button.name) << L").\n"
                   << L"Taskbar application_id: "
                   << (id.empty() ? L"<unknown>" : id) << L'\n';
        if (!_isatty(_fileno(stdin))) {
            std::wcout << L"No console input; leaving window executable_path "
                          L"blank.\n";
            return {};
        }
        std::wcout << L"Enter [window] executable_path to distinguish this "
                      L"program, or press Enter to leave blank: ";
        std::wcout.flush();
        std::wstring line;
        std::getline(std::wcin, line);
        auto entered = trim(std::wstring_view {line});
        if (entered.size() >= 2 &&
            ((entered.front() == L'"' && entered.back() == L'"') ||
             (entered.front() == L'\'' && entered.back() == L'\''))) {
            entered.remove_prefix(1);
            entered.remove_suffix(1);
            entered = trim(entered);
        }
        return std::wstring {entered};
    }

    std::wstring owned_window_path(
        const TaskbarButton& button,
        const std::vector<TaskbarButton>& buttons,
        const std::vector<WindowInfo>& windows
    ) {
        std::wstring result;
        for (const auto* window : candidate_windows(button, buttons, windows)) {
            if (window->process_path.empty()) continue;
            if (result.empty()) result = window->process_path;
            else if (!equal_insensitive(result, window->process_path)) return {};
        }
        return result;
    }

    std::wstring stable_fallback_path(
        const std::vector<WindowInfo>& windows,
        const WindowMatcher& matcher
    ) {
        std::wstring result;
        for (const auto& window : windows) {
            if (!matches(window, matcher) || window.process_path.empty()) continue;
            if (result.empty()) result = window.process_path;
            else if (!equal_insensitive(result, window.process_path)) return {};
        }
        return result;
    }

    std::wstring infer_fallback(
        const TaskbarButton& button,
        const std::vector<TaskbarButton>& buttons,
        const std::vector<WindowInfo>& windows,
        const WindowMatcher& matcher
    ) {
        if (const auto catalog = catalog_fallback(button.application_id);
            !catalog.empty()) {
            return catalog;
        }
        if (const auto matched = stable_fallback_path(windows, matcher);
            !matched.empty()) {
            return matched;
        }
        if (const auto owned = owned_window_path(button, buttons, windows);
            !owned.empty()) {
            return owned;
        }
        return pinned_shortcut_target(button);
    }

    WindowMatcher generate_matcher(
        const TaskbarButton& button,
        const std::vector<TaskbarButton>& buttons,
        const std::vector<WindowInfo>& windows,
        const std::wstring_view fallback,
        std::wstring& reason,
        const bool prompt_user
    ) {
        const std::string display_key = generated_key(display_base(button.name));
        WindowMatcher matcher = catalog_matcher(
            button.application_id, display_key
        );
        if (matcher.configured()) {
            reason = L"catalog";
            return matcher;
        }
        matcher.process_name = extract_process_name(
            button, buttons, windows, fallback);
        if (matcher.process_name.empty()) {
            if (prompt_user) {
                matcher.process_name = prompt_process_name(button);
            }
            reason = matcher.process_name.empty()
                ? L"process_name left blank" : L"process_name provided by the user";
        }
        else reason = L"derived process_name from the taskbar icon";
        if (equal_insensitive(matcher.process_name, L"notepad.exe")) {
            if (equal_insensitive(fallback, system32_notepad)) {
                matcher.executable_path = std::wstring {fallback};
                if (!reason.empty()) reason += L"; ";
                reason += L"notepad window executable_path copied from fallback";
            }
            else if (prompt_user) {
                matcher.executable_path = prompt_window_executable_path(button);
                if (!reason.empty()) reason += L"; ";
                reason += matcher.executable_path.empty()
                    ? L"notepad window executable_path left blank"
                    : L"notepad window executable_path provided by the user";
            }
            else {
                if (!reason.empty()) reason += L"; ";
                reason += L"notepad window executable_path left blank";
            }
        }
        return matcher;
    }

    std::wstring describe_matcher(const WindowMatcher& matcher) {
        std::wstring result;
        const auto add = [&](const std::wstring_view label, const std::wstring_view value) {
            if (value.empty()) return;
            if (!result.empty()) result += L"; ";
            result += std::format(L"{}={}", label, value);
        };
        add(L"process_name", matcher.process_name);
        add(L"executable_path", matcher.executable_path);
        add(L"class", matcher.window_class);
        add(L"application_id", matcher.window_application_id);
        return result.empty() ? L"(no matcher fields)" : result;
    }

    bool write_taskbar_definition(const GeneratedConfiguration& item) {
        std::ofstream output(item.application.path, std::ios::trunc);
        if (!output) return false;
        const auto field = [&](const std::wstring_view value) {
            return to_utf8(value).value_or("");
        };
        const std::string activate = item.application.activate_command.empty()
            ? activate_commands_for_key(item.application.key)
            : item.application.activate_command;
        output << "[application]\nkey = " << item.application.key << "\n";
        if (!item.application.display_name.empty()) {
            output << "display_name = " << item.application.display_name << "\n";
        }
        output << "\n"
               << "[taskbar]\napplication_id = "
               << item.application.application_id << "\n\n"
               << "[window]\nprocess_name = "
               << field(item.application.matcher.process_name) << "\n"
               << "executable_path = "
               << field(item.application.matcher.executable_path) << "\n"
               << "class = " << field(item.application.matcher.window_class) << "\n"
               << "application_id = "
               << field(item.application.matcher.window_application_id)
               << "\n\n"
               << "[activation]\nmulti_window = "
               << (catalog_one_shot(
                       item.application.application_id, item.application.key
                   ) ? "one-shot" : "cycle")
               << "\n\n"
               << "[fallback]\nexecutable_path = "
               << field(item.application.fallback_executable_path) << "\n\n"
               << "[commands]\nactivate = " << activate << "\n";
        return static_cast<bool>(output);
    }

    GeneratedConfiguration resolve_program(
        const TaskbarButton& button,
        const std::vector<TaskbarButton>& buttons,
        const std::vector<WindowInfo>& discovery_windows,
        const std::vector<ApplicationConfiguration>& existing,
        std::set<std::string>& used_keys,
        const bool prompt_user
    ) {
        GeneratedConfiguration item;
        item.button = button;
        const auto* found = find_configuration(existing, button);
        if (found) {
            item.application = *found;
            used_keys.insert(item.application.key);
            item.reason = L"already exists";
            return item;
        }
        const std::string display_key = generated_key(display_base(button.name));
        std::string key = catalog_key(button.application_id, display_key);
        if (key.empty()) key = display_key;
        const std::string original = key;
        unsigned suffix = 2;
        while (!used_keys.insert(key).second) {
            key = std::format("{}_{}", original, suffix++);
        }
        item.application.key = key;
        if (const auto title = to_utf8(display_base(button.name))) {
            std::string display = *title;
            for (char& character : display) {
                if (character == '\r' || character == '\n') {
                    character = ' ';
                }
            }
            const auto first = display.find_first_not_of(" \t");
            if (first != std::string::npos) {
                const auto last = display.find_last_not_of(" \t");
                item.application.display_name =
                    display.substr(first, last - first + 1);
            }
        }
        item.application.activate_command = activate_commands_for_key(key);
        item.application.application_id = button.application_id;
        item.application.fallback_executable_path = infer_fallback(
            button, buttons, discovery_windows, WindowMatcher {});
        item.application.matcher = generate_matcher(
            button, buttons, discovery_windows,
            item.application.fallback_executable_path, item.reason,
            prompt_user);
        if (const auto path = infer_fallback(
                button, buttons, discovery_windows,
                item.application.matcher); !path.empty()) {
            item.application.fallback_executable_path = path;
        }
        if (item.application.fallback_executable_path.empty()) {
            if (prompt_user) {
                item.application.fallback_executable_path =
                    prompt_fallback_path(button);
            }
            if (!item.reason.empty()) item.reason += L"; ";
            item.reason +=
                item.application.fallback_executable_path.empty()
                    ? L"fallback left blank"
                    : L"fallback provided by the user";
        }
        return item;
    }

    bool write_missing_taskbar_definition(
        const ToolConfiguration& configuration,
        GeneratedConfiguration& item
    ) {
        if (item.application.path.empty()) {
            item.application.path = configuration.applications_directory /
                from_utf8(item.application.key + ".map").value_or(
                    L"application.map");
        }
        std::error_code error;
        if (std::filesystem::exists(item.application.path, error)) return true;
        if (!write_taskbar_definition(item)) return false;
        item.created = true;
        if (is_windows_notepad_id(item.application.application_id)) {
            taskbar_builder.print(
                "Windows Notepad uses ::runtime:: for [window] executable_path "
                "because the WindowsApps executable path can change after upgrades."
            );
        }
        if (is_kindle_id(item.application.application_id)) {
            taskbar_builder.print(
                "Kindle uses ::runtime:: for [window] executable_path "
                "because its WindowsApps executable path can change after upgrades."
            );
        }
        if (is_edge_id(item.application.application_id)) {
            taskbar_builder.print(
                "Default value for Microsoft Edge fallback executable_path has "
                "been used. If a different installation directory has been used, "
                "this value should be changed."
            );
        }
        return true;
    }

    bool ensure_firefox_pair(
        const ToolConfiguration& configuration,
        const std::vector<TaskbarButton>& buttons,
        std::set<std::string>& used_keys,
        std::vector<GeneratedConfiguration>& generated
    ) {
        const bool present = std::ranges::any_of(buttons, [&](const auto& button) {
            return is_firefox_family_id(button.application_id);
        });
        if (!present) return true;

        const auto write_variant = [&](const std::string_view key,
                                       const std::string_view application_id) {
            used_keys.insert(std::string {key});
            const auto path = configuration.applications_directory /
                from_utf8(std::string {key} + ".map").value_or(
                    L"application.map");
            std::error_code error;
            if (std::filesystem::exists(path, error)) return true;
            GeneratedConfiguration item;
            item.application.key = std::string {key};
            item.application.application_id = std::string {application_id};
            item.application.matcher = catalog_matcher(application_id);
            item.application.fallback_executable_path =
                catalog_fallback(application_id);
            item.application.activate_command =
                activate_commands_for_key(item.application.key);
            item.application.path = path;
            item.reason = L"catalog";
            if (!write_taskbar_definition(item)) return false;
            item.created = true;
            generated.push_back(std::move(item));
            return true;
        };
        return write_variant("firefox", firefox_application_id) &&
            write_variant("firefox_private_browsing", firefox_private_application_id);
    }

    bool generate_configurations(
        const ToolConfiguration& configuration,
        const std::vector<TaskbarButton>& buttons,
        const std::vector<WindowInfo>& discovery_windows,
        std::vector<GeneratedConfiguration>& generated,
        const bool prompt_user
    ) {
        std::error_code error;
        std::filesystem::create_directories(
            configuration.applications_directory, error);
        if (error) return false;
        const auto existing = load_taskbar_applications(
            configuration.applications_directory);
        std::set<std::string> used_keys;
        for (const auto& application : existing) used_keys.insert(application.key);
        for (const auto& button : buttons) {
            GeneratedConfiguration item = resolve_program(
                button, buttons, discovery_windows, existing, used_keys,
                prompt_user);
            if (!write_missing_taskbar_definition(configuration, item)) return false;
            generated.push_back(std::move(item));
        }
        return ensure_firefox_pair(configuration, buttons, used_keys, generated);
    }

    int launch_cache_refresh() {
        const auto executable_path =
            ac::paths::app_directory() / "auto_core_taskbar.exe";
        std::error_code error;
        const bool present = std::filesystem::exists(executable_path, error);
        if (error || !present) {
            taskbar_builder.print("Missing {}.", executable_path.string());
            return 1;
        }

        std::wstring command_line =
            L"\"" + executable_path.wstring() + L"\" --run --refresh-cache";
        STARTUPINFOW startup_info {};
        startup_info.cb = sizeof(startup_info);
        PROCESS_INFORMATION process_info {};
        if (!::CreateProcessW(
                executable_path.c_str(),
                command_line.data(),
                nullptr,
                nullptr,
                FALSE,
                0,
                nullptr,
                executable_path.parent_path().c_str(),
                &startup_info,
                &process_info
            )) {
            taskbar_builder.print(
                "Unable to start {}.",
                executable_path.string()
            );
            return 1;
        }

        ::CloseHandle(process_info.hThread);
        ::WaitForSingleObject(process_info.hProcess, INFINITE);
        DWORD exit_code = 1;
        if (!::GetExitCodeProcess(process_info.hProcess, &exit_code)) {
            ::CloseHandle(process_info.hProcess);
            taskbar_builder.print(
                "Unable to read the exit code from auto_core_taskbar.exe."
            );
            return 1;
        }
        ::CloseHandle(process_info.hProcess);
        const int code = static_cast<int>(exit_code);
        if (code != 0) {
            taskbar_builder.print(
                "auto_core_taskbar.exe --refresh-cache exited {}.",
                code
            );
        }
        return code;
    }

    std::wstring application_display_name(const GeneratedConfiguration& item) {
        const std::wstring name = display_base(item.button.name);
        if (!name.empty()) return name;
        return item.application.path.filename().wstring();
    }

    void report_application_names(
        const std::vector<GeneratedConfiguration>& generated,
        const bool prompt_user
    ) {
        const bool any_created = std::ranges::any_of(
            generated,
            [](const GeneratedConfiguration& item) { return item.created; }
        );
        if (!any_created) return;

        taskbar_builder.log_debug("Created applications:");
        if (prompt_user) std::wcout << L"\nCreated applications:\n\n";
        for (const GeneratedConfiguration& item : generated) {
            if (!item.created) continue;
            const std::wstring name = application_display_name(item);
            if (name.empty()) continue;
            taskbar_builder.log_debug(name);
            if (prompt_user) std::wcout << name << L'\n';
        }
    }

    int generate_maps(
        const ToolConfiguration& configuration,
        const bool prompt_user
    ) {
        const auto buttons = discover_taskbar_buttons(configuration);
        const auto windows = enumerate_windows();
        if (!buttons || !windows) {
            taskbar_builder.print(
                "Unable to collect taskbar or window metadata."
            );
            return 1;
        }

        std::vector<GeneratedConfiguration> generated;
        if (!generate_configurations(
                configuration, *buttons, *windows, generated, prompt_user)) {
            taskbar_builder.print(
                "Unable to write generated configurations."
            );
            return 1;
        }

        unsigned created {};
        unsigned existing {};
        for (const auto& item : generated) {
            const auto name = item.application.path.filename().wstring();
            if (item.created) {
                ++created;
                taskbar_builder.log_debug(
                    L"created " + name + L" " +
                    describe_matcher(item.application.matcher) +
                    L" (" + item.reason + L")"
                );
            }
            else {
                ++existing;
                taskbar_builder.log_debug(L"already present " + name);
            }
        }
        taskbar_builder.log_debug("Taskbar builder");
        taskbar_builder.log_debug("Applications: {}", buttons->size());
        taskbar_builder.log_debug("Created: {}", created);
        taskbar_builder.log_debug("Already present: {}", existing);
        if (prompt_user) {
            std::wcout
                << L"\nTaskbar builder\n\n"
                << L"Applications: " << buttons->size() << L"\n"
                << L"Created: " << created << L"\n"
                << L"Already present: " << existing << L"\n";
        }
        report_application_names(generated, prompt_user);
        taskbar_builder.log_info("taskbar applications generated");
        return 0;
    }

    int generate_maps_with_com(
        const ToolConfiguration& configuration,
        const bool prompt_user
    ) {
        const HRESULT initialized = CoInitializeEx(
            nullptr, COINIT_MULTITHREADED
        );
        if (FAILED(initialized)) return 1;
        struct ComGuard { ~ComGuard() { CoUninitialize(); } } guard;
        return generate_maps(configuration, prompt_user);
    }

    int discover() {
        const HWND console = GetConsoleWindow();
        if (console != nullptr) {
            const HWND foreground = GetForegroundWindow();
            const DWORD current_thread = GetCurrentThreadId();
            const DWORD foreground_thread = foreground == nullptr
                ? 0
                : GetWindowThreadProcessId(foreground, nullptr);
            const bool attached = foreground_thread != 0 &&
                foreground_thread != current_thread &&
                AttachThreadInput(current_thread, foreground_thread, TRUE);
            if (IsIconic(console)) {
                (void)ShowWindow(console, SW_RESTORE);
            }
            (void)BringWindowToTop(console);
            (void)SetForegroundWindow(console);
            (void)SetFocus(console);
            if (attached) {
                (void)AttachThreadInput(
                    current_thread, foreground_thread, FALSE
                );
            }
        }
        const ToolConfiguration configuration = default_configuration();
        if (generate_maps_with_com(configuration, true) != 0) return 1;
        return launch_cache_refresh();
    }

    bool application_key_token(const std::string_view key) {
        if (key.empty()) return false;
        const auto first = static_cast<unsigned char>(key.front());
        if (!std::isalpha(first)) return false;
        return std::ranges::all_of(key, [](const char character) {
            const auto value = static_cast<unsigned char>(character);
            return std::isalnum(value) || character == '_';
        });
    }

    std::string setup_display_name(const std::string_view key) {
        if (key == "excel") return "Excel";
        return std::string {key};
    }

    enum class MapCheck {
        missing,
        read_failure,
        parse_failure,
        usable
    };

    MapCheck check_application_map(const std::string_view key) {
        const auto path = ac::paths::taskbar_applications_directory() /
            (std::string {key} + ".map");
        std::error_code error;
        const bool present = std::filesystem::exists(path, error);
        if (error) return MapCheck::read_failure;
        if (!present) return MapCheck::missing;
        {
            std::ifstream input(path);
            if (!input) return MapCheck::read_failure;
        }
        const auto document = taskbar_windows::read_taskbar_document(path);
        if (!document) return MapCheck::read_failure;
        std::string resolved {key};
        const auto file_key = document->find("application", "key");
        if (!file_key.empty()) resolved = ascii_lower(file_key);
        return resolved == key ? MapCheck::usable : MapCheck::parse_failure;
    }

    void wait_for_key() {
        (void)_getch();
    }

    int run_setup_application(
        const std::string_view key,
        const bool maps_only
    ) {
        if (!application_key_token(key)) {
            std::cerr
                << "Usage: auto_core_taskbar.exe --setup-application "
                << "<application_key>\n";
            return 1;
        }

        std::cout
            << "Start or pin " << setup_display_name(key)
            << " to the taskbar, then press any key to continue."
            << std::endl;
        wait_for_key();

        const ToolConfiguration configuration = default_configuration();
        const int built = generate_maps_with_com(configuration, false);
        int cache = 0;
        if (built == 0 && !maps_only) {
            cache = launch_cache_refresh();
            if (cache != 0) {
                std::cout << "winkey_map.cache was not refreshed." << std::endl;
            }
        }

        switch (check_application_map(key)) {
        case MapCheck::usable:
            std::cout
                << key << ".map is ready. Retry the shortcut."
                << std::endl;
            break;
        case MapCheck::missing:
            std::cout
                << key << ".map was not created."
                << std::endl;
            break;
        case MapCheck::read_failure:
            std::cout
                << "Unable to read " << key << ".map."
                << std::endl;
            break;
        case MapCheck::parse_failure:
            std::cout
                << "Unable to parse " << key << ".map."
                << std::endl;
            break;
        }

        std::cout << "Press any key to close." << std::endl;
        wait_for_key();
        if (built != 0) return built;
        return cache;
    }
}

namespace ac::taskbar_app::builder {

int setup_application(const std::string_view key, const bool maps_only) {
    ac::shell::set_process_app_user_model_id();
    taskbar_builder.log_info(
        maps_only
            ? "auto_core_taskbar.exe --setup-application {} --maps-only started"
            : "auto_core_taskbar.exe --setup-application {} started",
        key
    );
    try {
        return run_setup_application(key, maps_only);
    }
    catch (const std::exception& error) {
        taskbar_builder.print(
            "auto_core_taskbar.exe --setup-application failed: {}",
            error.what()
        );
        return 1;
    }
}

int run(int argc, char* argv[]) {
    ac::shell::set_process_app_user_model_id();
    taskbar_builder.log_info("auto_core_taskbar.exe --builder started");
    try {
        const ToolConfiguration configuration = default_configuration();
        if (argc > 2) {
            std::cerr << "Usage: auto_core_taskbar.exe --builder [--seed]\n";
            return 1;
        }
        if (argc == 2) {
            if (std::string_view {argv[1]} == "--seed") {
                taskbar_builder.log_debug("Seed requested");
                if (generate_maps_with_com(configuration, false) != 0) {
                    return 1;
                }
                return launch_cache_refresh();
            }
            std::cerr << "Usage: auto_core_taskbar.exe --builder [--seed]\n";
            return 1;
        }

        return discover();
    }
    catch (const std::exception& error) {
        taskbar_builder.print(
            "auto_core_taskbar.exe --builder failed: {}",
            error.what()
        );
        return 1;
    }
}

} // namespace ac::taskbar_app::builder
