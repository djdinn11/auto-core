/**
 * \file main.cxx
 * \brief On-demand log merge and standalone menu for auto_core_log_merger.exe.
 *
 * No arguments update today's Main log and open the menu. A missing
 * logging policy is initialized first. `--refresh` updates today's Main
 * log and exits. `--merge` merges every date. `--shutdown` only labels a
 * `--merge` launch.
 */
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

import std;
import auto_core.core.clock;
import auto_core.core.logging.config;
import auto_core.core.paths;
import auto_core.core.shell;
import auto_core.utility.log_merge;
import component_settings;

namespace {

void print_usage() {
    std::cerr
        << "Usage: auto_core_log_merger.exe [--refresh | --merge [--shutdown]]\n";
}

[[nodiscard]]
int publish(ac::log_merge::Result result, const bool refresh) {
    if (!result.ok && refresh && result.message.empty()) {
        result.message = "Unable to update the Main log.";
    }
    ac::log_merge::report(result);
    if (!result.ok) {
        return 1;
    }
    if (refresh) {
        ac::log_merge::log_refresh_success();
    }
    return 0;
}

void refresh_main_log() {
    auto result = ac::log_merge::merge_once(
        ac::logging::config::directory(),
        ac::clock::get_date_iso()
    );
    if (!result.ok && result.message.empty()) {
        result.message = "Unable to update the Main log.";
    }
    ac::log_merge::report(result);
    if (result.ok) {
        ac::log_merge::log_menu_success();
    }
}

[[nodiscard]]
int run_menu() {
    const ac::component_settings::LocalAction actions[] {
        {"Merge logs", refresh_main_log}
    };
    return ac::component_settings::run(
        "log_merger",
        {},
        nullptr,
        {
            .executable = "auto_core_settings.exe",
            .configure_arguments = {
                "--config",
                "--area",
                "logging-policy"
            },
            .initialize_arguments = {
                "--config",
                "--area",
                "logging-policy",
                "--init"
            }
        },
        actions
    );
}

[[nodiscard]]
std::filesystem::path logging_policy_path() {
    return ac::paths::config_directory() / "logging_policy.ini";
}

[[nodiscard]]
int launch_policy_init() {
    const auto executable_path =
        ac::paths::app_directory() / L"auto_core_settings.exe";
    std::error_code error;
    const bool present = std::filesystem::exists(executable_path, error);
    if (error || !present) {
        std::cerr << "Missing " << executable_path.string() << ".\n";
        return 1;
    }

    std::wstring command_line = L"\"";
    command_line += executable_path.wstring();
    command_line += L"\" --config --area logging-policy --init";

    STARTUPINFOW startup_info {};
    startup_info.cb = sizeof(startup_info);
    PROCESS_INFORMATION process_info {};
    if (!CreateProcessW(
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
        std::cerr << "Unable to start " << executable_path.string() << ".\n";
        return 1;
    }

    CloseHandle(process_info.hThread);
    WaitForSingleObject(process_info.hProcess, INFINITE);
    DWORD exit_code = 1;
    if (!GetExitCodeProcess(process_info.hProcess, &exit_code)) {
        CloseHandle(process_info.hProcess);
        std::cerr << "Unable to read the exit code from auto_core_settings.exe.\n";
        return 1;
    }
    CloseHandle(process_info.hProcess);
    return static_cast<int>(exit_code);
}

[[nodiscard]]
int open_direct() {
    const auto path = logging_policy_path();
    std::error_code error;
    const bool present = std::filesystem::exists(path, error);
    if (!error && !present) {
        const int init_code = launch_policy_init();
        if (init_code != 0) {
            return init_code;
        }
    }

    refresh_main_log();
    return run_menu();
}

} // namespace

int main(int argc, char* argv[]) {
    ac::shell::set_process_app_user_model_id();
    ac::logging::config::resolve();

    if (argc <= 1) {
        return open_direct();
    }

    bool refresh = false;
    bool merge = false;
    bool shutdown_launch = false;
    if (argv != nullptr) {
        for (int index = 1; index < argc; ++index) {
            const std::string_view argument {argv[index]};
            if (argument == "--refresh") {
                refresh = true;
            }
            else if (argument == "--merge") {
                merge = true;
            }
            else if (argument == "--shutdown") {
                shutdown_launch = true;
            }
            else {
                print_usage();
                return 1;
            }
        }
    }
    if (refresh == merge || (shutdown_launch && !merge)) {
        print_usage();
        return 1;
    }

    const auto directory = ac::logging::config::directory();
    if (refresh) {
        return publish(
            ac::log_merge::merge_once(directory, ac::clock::get_date_iso()),
            true
        );
    }

    ac::log_merge::log_oneshot(shutdown_launch);
    return publish(ac::log_merge::merge_once(directory), false);
}
