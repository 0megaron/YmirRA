#include "app/app.hpp"
#include "app/services/cli_tools.hpp"
#include "app/services/retroachievements_hash.hpp"

#include <util/os_exception_handler.hpp>
#include <ymir/util/thread_name.hpp>

#include <cxxopts.hpp>
#include <fmt/format.h>

#if defined(__APPLE__)
    #include <objc/message.h>
#endif

#include <iostream>
#include <memory>

int main(int argc, char **argv) {
#if defined(_WIN32)
    // NOTE: Setting the main thread name on Linux and macOS replaces the process name displayed on tools like `top`.
    util::SetCurrentThreadName("Main thread");
#endif

    bool showHelp = false;
    bool enableAllExceptions = false;
    bool raHashStdin = false;
    bool discInfoStdin = false;
    bool bupOverwrite = false;
    std::string bupList, bupDelete, bupCopy, bupFile, bupDest;

    app::CommandLineOptions progOpts{};
    cxxopts::Options options("Ymir", "Ymir - Sega Saturn emulator");
    options.add_options()("d,disc", "Path to Saturn disc image (.ccd, .chd, .cue, .iso, .mds)",
                          cxxopts::value(progOpts.gameDiscPath));
    options.add_options()("p,profile", "Path to profile directory", cxxopts::value(progOpts.profilePath));
    options.add_options()("u,user", "Force user profile",
                          cxxopts::value(progOpts.forceUserProfile)->default_value("false"));
    options.add_options()("h,help", "Display help text", cxxopts::value(showHelp)->default_value("false"));
    options.add_options()("f,fullscreen", "Start in fullscreen mode",
                          cxxopts::value(progOpts.fullScreen)->default_value("false"));
    options.add_options()("P,paused", "Start paused", cxxopts::value(progOpts.startPaused)->default_value("false"));
    options.add_options()("F,fast-forward", "Start in fast-forward mode",
                          cxxopts::value(progOpts.startFastForward)->default_value("false"));
    options.add_options()("D,debug", "Start with debug tracing enabled",
                          cxxopts::value(progOpts.enableDebugTracing)->default_value("false"));
    options.add_options()("E,exceptions", "Capture all unhandled exceptions",
                          cxxopts::value(enableAllExceptions)->default_value("false"));
    options.add_options()("ra-hash-stdin",
                          "Read disc image paths from stdin (one per line), print their RetroAchievements hashes and exit",
                          cxxopts::value(raHashStdin)->default_value("false"));
    options.add_options()("disc-info-stdin",
                          "Read disc image paths from stdin (one per line), print their hashes, serial and title and exit",
                          cxxopts::value(discInfoStdin)->default_value("false"));
    options.add_options()("bup-list", "List the files of a Backup RAM image and exit", cxxopts::value(bupList));
    options.add_options()("bup-delete", "Delete the file given by --bup-file from a Backup RAM image and exit",
                          cxxopts::value(bupDelete));
    options.add_options()("bup-copy", "Copy the file given by --bup-file from this Backup RAM image to --bup-dest",
                          cxxopts::value(bupCopy));
    options.add_options()("bup-file", "Name of the backup file used by --bup-delete and --bup-copy",
                          cxxopts::value(bupFile));
    options.add_options()("bup-dest", "Destination Backup RAM image for --bup-copy", cxxopts::value(bupDest));
    options.add_options()("bup-overwrite", "Overwrite the file in the destination if it exists (--bup-copy)",
                          cxxopts::value(bupOverwrite)->default_value("false"));
    options.parse_positional({"disc"});
    options.positional_help("path to disc image");
    options.show_positional_help();

#if !Ymir_LOCAL_BUILD
    try {
#endif
        auto result = options.parse(argc, argv);
        if (showHelp) {
            fmt::println("{}", options.help());
            return 0;
        }

        if (raHashStdin) {
            return app::services::RunHashTool(std::cin, std::cout);
        }
        if (discInfoStdin) {
            return app::tools::RunDiscInfoTool(std::cin, std::cout);
        }
        if (!bupList.empty()) {
            return app::tools::BackupList(bupList, std::cout, std::cerr);
        }
        if (!bupDelete.empty()) {
            if (bupFile.empty()) {
                std::cerr << "error: falta --bup-file\n";
                return 1;
            }
            return app::tools::BackupDelete(bupDelete, bupFile, std::cout, std::cerr);
        }
        if (!bupCopy.empty()) {
            if (bupFile.empty() || bupDest.empty()) {
                std::cerr << "error: faltan --bup-file y/o --bup-dest\n";
                return 1;
            }
            return app::tools::BackupCopy(bupCopy, bupFile, bupDest, bupOverwrite, std::cout, std::cerr);
        }

        util::RegisterExceptionHandler(enableAllExceptions);

        auto app = std::make_unique<app::App>();
        return app->Run(progOpts);
#if !Ymir_LOCAL_BUILD
    } catch (const cxxopts::exceptions::exception &e) {
        std::string msg = fmt::format("Failed to parse arguments: {}", e.what());
        fmt::println("{}", msg);
        util::ShowFatalErrorDialog(msg.c_str());
        return -1;
    } catch (const std::system_error &e) {
        std::string msg = fmt::format("System error: {}", e.what());
        fmt::println("{}", msg);
        util::ShowFatalErrorDialog(msg.c_str());
        return e.code().value();
    } catch (const std::exception &e) {
        std::string msg = fmt::format("Unhandled exception: {}", e.what());
        fmt::println("{}", msg);
        util::ShowFatalErrorDialog(msg.c_str());
        return -1;
    #if defined(__APPLE__)
    } catch (id e) {
        SEL sel_reason = sel_registerName("reason");
        id reason = ((id (*)(id, SEL))objc_msgSend)(e, sel_reason); // NSString

        SEL sel_UTF8String = sel_registerName("UTF8String");
        const char *failureReason = ((const char *(*)(id, SEL))objc_msgSend)(reason, sel_UTF8String);
        util::ShowFatalErrorDialog(failureReason);
        return -1;
    #endif
    } catch (...) {
        std::string msg = "Unspecified exception";
        fmt::println("{}", msg);
        util::ShowFatalErrorDialog(msg.c_str());
        return -1;
    }
#endif

    return 0;
}
