#include "butil/argparse.hpp"
#include "butil/log.hpp"
#include "butil/util.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>

    #ifdef ERROR
        #undef ERROR
    #endif
#endif

#include "config.hpp"
#include "image/exiv2_util.hpp"
#include "platform/windows_argv.hpp"
#include "platform/windows_console.hpp"
#include "platform/windows_file_association.hpp"
#include "ui/app.hpp"
#include "util/color.hpp"
#include "util/file.hpp"

namespace {

// Chinese locales map onto the script-based translations
// (zh_Hant_TW, zh_HK -> zh_TW; zh_Hans_CN, zh_SG, zh -> zh_CN).
std::string normalize_chinese(std::string language) {
    if (language != "zh" && !language.starts_with("zh_"))
        return language;
    const bool traditional = language.contains("Hant") || language.ends_with("_TW") || language.ends_with("_HK") ||
                             language.ends_with("_MO");
    return traditional ? "zh_TW" : "zh_CN";
}

// Language names to try for the user's locale, most specific first
// ("de_DE", then "de"), matching the folder names under translations/.
// BIV_LANGUAGE overrides the system setting.
std::vector<std::string> language_candidates() {
    std::string raw;
    if (const char* forced = std::getenv("BIV_LANGUAGE"); forced && *forced) {
        raw = forced;
    } else {
#ifdef _WIN32
        wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
        if (GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH) > 0)
            for (const wchar_t* c = name; *c; ++c)
                raw += static_cast<char>(*c);
#else
        for (const char* var : {"LC_ALL", "LC_MESSAGES", "LANGUAGE", "LANG"}) {
            const char* value = std::getenv(var);
            if (value && *value) {
                raw = value;
                break;
            }
        }
#endif
    }
    // "de_DE.UTF-8@euro", "de-DE" or "de:en" -> "de_DE"
    raw = raw.substr(0, raw.find_first_of(":.@"));
    std::ranges::replace(raw, '-', '_');
    if (raw.empty() || raw == "C" || raw == "POSIX")
        return {};
    raw = normalize_chinese(std::move(raw));
    std::vector<std::string> out{raw};
    if (const auto sep = raw.find('_'); sep != std::string::npos)
        out.push_back(raw.substr(0, sep));
    // Only Brazilian Portuguese is bundled; it still beats falling back to English.
    if (out.back() == "pt")
        out.push_back("pt_BR");
    return out;
}

void select_ui_language() {
    for (const auto& language : language_candidates())
        if (slint::select_bundled_translation(language))
            return;
}

std::optional<butil::Priority> parse_log_level(std::string_view name) {
    const std::string level = butil::lower(name);
    if (level == "debug")
        return butil::Priority::DEBUG;
    if (level == "info")
        return butil::Priority::INFO;
    if (level == "warn" || level == "warning")
        return butil::Priority::WARN;
    if (level == "error")
        return butil::Priority::ERROR;
    if (level == "critical")
        return butil::Priority::CRITICAL;
    return std::nullopt;
}

// Minimum level comes from BIV_LOG_LEVEL (debug, info, warn, error, critical); info by default.
void configure_logging() {
    auto level = butil::Priority::INFO;
    std::string_view rejected;
    const char* requested = std::getenv("BIV_LOG_LEVEL");
    if (requested && *requested) {
        if (const auto parsed = parse_log_level(requested))
            level = *parsed;
        else
            rejected = requested;
    }
    butil::log.set_priority(level);
    butil::tlog.set_priority(level);

    if (!rejected.empty())
        butil::log.warn("Unknown BIV_LOG_LEVEL '{}'; use debug, info, warn, error or critical. Using info.", rejected);
    if (level == butil::Priority::DEBUG)
        butil::log.warn("Debug logging is on (BIV_LOG_LEVEL=debug). Output is verbose and may slow the viewer.");
}

}  // namespace

int main(int argc, char** argv) {
    // GUI-subsystem Windows build: reconnect stdout/stderr when started from a terminal.
    biv::platform::attach_parent_console();
    configure_logging();

    // On Windows, argv is decoded using the process's ANSI code page and
    // silently mangles any argument containing a character outside it --
    // including a file or folder path opened via double-click,
    // drag-and-drop, or "Open with", which is how most non-ASCII paths
    // reach this app on Windows. Re-derive argv from the real (UTF-16)
    // command line as UTF-8 instead; std::filesystem::path round-trips
    // UTF-8 losslessly on every platform (see path_from_utf8() below).
    // No-op on other platforms: argc/argv are left untouched.
    std::vector<std::string> utf8_argv_storage;
    std::vector<char*> utf8_argv_ptrs;
    if (auto utf8 = biv::platform::windows_utf8_argv()) {
        utf8_argv_storage = std::move(*utf8);
        utf8_argv_ptrs.reserve(utf8_argv_storage.size());
        for (auto& s : utf8_argv_storage)
            utf8_argv_ptrs.push_back(s.data());
        argc = static_cast<int>(utf8_argv_ptrs.size());
        argv = utf8_argv_ptrs.data();
    }

    using butil::Arg;
    using ArgAction = butil::ArgMeta::Action;

    butil::Parser parser(
        std::string(biv::kAPP_NAME), "A square, keyboard-driven image viewer with channel/analysis views.");
    parser.add_section("Options");
    parser.add_argument(Arg("--version", "Show version and exit").action(ArgAction::STORE_TRUE));
    parser.add_argument(Arg("--size", "Force window size (e.g. 1920x1080)").metavar("WxH"));
    parser.add_argument(Arg("--channel", "Initial channel/analysis mode")
            .choices({"rgb", "r", "g", "b", "luma", "sathue", "heatmap"})
            .default_val("rgb"));
    parser.add_argument(Arg("--fit", "Start in fit-to-window mode").action(ArgAction::STORE_TRUE));
    parser.add_argument(Arg("--jobs", "Number of threads to use for parallel image processing")
            .short_name("-j")
            .metavar("N")
            .default_val("8"));

    auto parsed = parser.parse(argc, argv);
    if (!parsed)
        return 1;  // --help was shown, or a required arg was missing

    // --version: print and exit
    if (butil::try_get(*parsed, std::string("--version"), std::string("0")) == "1") {
        std::cout << biv::kAPP_NAME << " " << biv::kAPP_VERSION << "\n";
        return 0;
    }

    // Parse --size WxH
    float force_w = 0, force_h = 0;
    if (auto size_str = butil::try_get(*parsed, std::string("--size"), std::string("")); !size_str.empty()) {
        auto sep = size_str.find_first_of("xX");
        if (sep != std::string::npos) {
            force_w = std::strtof(size_str.c_str(), nullptr);
            force_h = std::strtof(size_str.c_str() + sep + 1, nullptr);
        }
        if (force_w <= 0 || force_h <= 0) {
            std::cerr << "error: --size requires WxH (e.g. 1920x1080)\n";
            return 1;
        }
    }

    // Parse -j/--jobs (falls back to kDEFAULT_PARALLEL_THREADS on a bad value).
    const std::string jobs_str = butil::try_get(*parsed, std::string("--jobs"), std::string("8"));
    long jobs                  = std::strtol(jobs_str.c_str(), nullptr, 10);
    if (jobs <= 0) {
        std::cerr << "error: --jobs/-j requires a positive integer\n";
        return 1;
    }
    biv::colors::set_thread_count(static_cast<std::size_t>(jobs));

    // Declared before the window so it runs after the window and controller are gone.
    struct Exiv2Shutdown {
        ~Exiv2Shutdown() { biv::shutdown_exiv2(); }
    } exiv2_shutdown;

    // Prefer a native OpenGL renderer unless the user picked a backend themselves.
    if (!std::getenv("SLINT_BACKEND") && !std::getenv("SLINT_RENDERER"))
        slint::select_backend({.graphics_api = slint::GraphicsAPI::OpenGL});

    auto window = AppWindow::create();
    // Wayland/X11 (xdg-compliant WMs, e.g. KWin on KDE) resolve a window's
    // title-bar/taskbar icon by matching this app id against an installed
    // .desktop file's name, then reading that file's Icon= key -- Wayland
    // has no per-window icon API, so without this the title bar falls back
    // to a generic icon. Must match the desktop entry's basename
    // (share/applications/bowsers_image_viewer.desktop) and be set once the
    // window exists but before it is shown.
    std::string_view app_id = biv::kAPP_ID;
#ifdef __linux__
    // A Flatpak names its desktop entry after the Flatpak id instead.
    if (const char* flatpak_id = std::getenv("FLATPAK_ID"); flatpak_id && *flatpak_id)
        app_id = flatpak_id;
#endif
    slint::set_xdg_app_id(app_id);

    // After the first component exists, before anything reads a translated string.
    select_ui_language();

    // Same default as ui/theme.slint's Metrics.window-width-default/-height-default
    // (AppController::restore_window_size() overwrites this once it has read
    // a saved size off disk).
    const auto& metrics = window->global<Metrics>();
    window->window().set_size(
        slint::LogicalSize({metrics.get_window_width_default(), metrics.get_window_height_default()}));
    biv::AppController controller(window);
#ifdef _WIN32
    std::jthread assoc_thread([] { biv::platform::register_windows_file_associations(); });
#endif

    // Open files from positional args
    const std::string args_str = butil::try_get(*parsed, std::string("args"), std::string(""));
    if (!args_str.empty()) {
        std::vector<std::filesystem::path> paths;
        std::istringstream iss(args_str);
        std::string token;
        // '\n' matches the delimiter butil::parse_args() uses to join
        // positional args; splitting on ' ' would break any path containing a space.
        while (std::getline(iss, token, '\n'))
            if (!token.empty())
                // token is UTF-8 (argv was re-derived as UTF-8 above on
                // Windows, and already is UTF-8 bytes on other platforms);
                // path_from_utf8() is the encoding-correct way to turn that
                // into a path on every platform. A plain
                // std::filesystem::path(token) would reinterpret those UTF-8
                // bytes via the ANSI code page on Windows, undoing the argv
                // fix above.
                paths.push_back(biv::path_from_utf8(token));

        if (paths.size() == 1)
            controller.open_path(paths[0]);
        else
            controller.open_files(paths);
    } else {
        butil::log.info("No path given; use Open to get started.");
    }

    // Apply --size after open (overrides persisted window size)
    if (force_w > 0 && force_h > 0)
        controller.set_initial_size(force_w, force_h);

    window->run();
    return 0;
}
