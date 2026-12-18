#pragma once

#include <app/settings.hpp>
#include <app/shared_context.hpp>

#include "retroachievements_images.hpp"

#include <imgui.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Forward declarations of rcheevos types to avoid leaking its headers
struct rc_client_t;
struct rc_client_event_t;
struct rc_api_request_t;
struct rc_api_server_response_t;

namespace app::services {

/// @brief RetroAchievements integration (built on top of rcheevos' rc_client).
///
/// Current scope: account login, game identification and achievement tracking in softcore mode.
/// Hardcore mode (which disables save states, rewind, etc.) is not implemented.
///
/// Thread safety:
/// - `Start`, `Stop`, `Poll`, `LoginWithPassword` and `Logout` must be called from the GUI thread.
/// - `DoFrame`, `OnSystemReset` and `OnStateLoaded` must be called from the emulator thread.
/// - `GetStatus` can be called from any thread.
/// - HTTP requests run on a dedicated worker thread. Results from the worker are only stored in this class and applied
///   to `Settings` from `Poll()`, so `Settings` is never touched from the worker thread.
class RetroAchievementsService {
public:
    enum class LoginState { LoggedOut, LoggingIn, LoggedIn, Failed };

    enum class GameState { None, Loading, Loaded, Failed };

    struct AchievementInfo {
        uint32_t id = 0;
        std::string title;
        std::string description;
        uint32_t points = 0;
        bool unlocked = false;
        std::string iconUrl; // badge to display: the colored one when unlocked, the locked (gray) one otherwise
    };

    struct Status {
        LoginState state = LoginState::LoggedOut;
        std::string displayName;
        uint32_t score = 0;
        std::string message; // last error or informational message

        GameState gameState = GameState::None;
        uint32_t gameId = 0;
        std::string gameTitle;
        uint32_t numAchievements = 0;
        uint32_t numUnlocked = 0;
        uint32_t totalPoints = 0;
        std::string gameMessage; // error message when gameState == Failed
    };

    RetroAchievementsService(SharedContext &context, Settings &settings);
    ~RetroAchievementsService();

    RetroAchievementsService(const RetroAchievementsService &) = delete;
    RetroAchievementsService &operator=(const RetroAchievementsService &) = delete;

    /// @brief Creates the rc_client and the HTTP worker thread.
    void Start();

    /// @brief Stops the worker thread and destroys the rc_client. Safe to call multiple times.
    void Stop();

    /// @brief Processes pending work. Must be called regularly from the GUI thread.
    /// Applies login results to the settings and performs the automatic login with the saved token.
    void Poll();

    /// @brief Starts an asynchronous login with the given credentials.
    /// The password is only used to obtain an access token and is never stored.
    void LoginWithPassword(const std::string &username, const std::string &password);

    /// @brief Logs out and forgets the saved access token.
    void Logout();

    /// @brief Retrieves a snapshot of the current login status.
    Status GetStatus() const;

    /// @brief Retrieves a snapshot of the achievements of the loaded game (empty if there is no game loaded).
    std::vector<AchievementInfo> GetAchievements() const;

    /// @brief Retrieves the texture of an achievement badge. The image is downloaded in the background the first time
    /// it is requested. Call from the GUI thread.
    /// @return the texture ID, or 0 while the image is loading or if it could not be loaded
    ImTextureID GetImage(const std::string &url);

    /// @brief Draws the achievement unlock notifications on top of the given viewport. Call from the GUI thread.
    void DrawOverlay(const ImGuiViewport *viewport);

    /// @brief Evaluates achievements against the emulated memory. Call once after every emulated frame.
    void DoFrame();

    /// @brief Notifies that the emulated system was reset.
    void OnSystemReset();

    /// @brief Notifies that the emulator state was replaced (save state loaded, rewind). Achievement progress is
    /// reset since the memory contents jumped.
    void OnStateLoaded();

private:
    struct HttpRequest {
        std::string url;
        std::string postData;
        std::string contentType;
        void (*callback)(const rc_api_server_response_t *, void *) = nullptr;
        void *callbackData = nullptr;
    };

    struct LoginResult {
        std::string username;
        std::string token;
    };

    // rcheevos callbacks (C-style trampolines)
    static void ServerCall(const rc_api_request_t *request, void (*callback)(const rc_api_server_response_t *, void *),
                           void *callbackData, rc_client_t *client);
    static uint32_t ReadMemory(uint32_t address, uint8_t *buffer, uint32_t numBytes, rc_client_t *client);
    static void OnLoginFinished(int result, const char *errorMessage, rc_client_t *client, void *userdata);
    static void OnGameLoaded(int result, const char *errorMessage, rc_client_t *client, void *userdata);
    static void OnLogMessage(const char *message, const rc_client_t *client);
    static void OnEvent(const rc_client_event_t *event, rc_client_t *client);

    void EnqueueRequest(HttpRequest &&request);
    void WorkerThread();

    void SetStatus(LoginState state, std::string message);
    void BeginTokenLogin(const std::string &username, const std::string &token);
    void BeginLoadGame(const std::filesystem::path &path);
    void UnloadGame();
    void RefreshSummary();
    void RefreshAchievementList();

    [[maybe_unused]] SharedContext &m_context;
    Settings &m_settings;

    rc_client_t *m_client = nullptr;
    bool m_autoLoginTried = false;
    std::filesystem::path m_gamePath; // disc currently loaded (or being loaded) into rc_client; empty = none
    std::string m_gamePathUtf8;
    std::atomic<bool> m_tokenLoginInFlight = false; // set while a login with the saved token is in progress

    // Serializes calls that evaluate or destroy the loaded game (emulator thread vs. GUI thread)
    std::mutex m_frameMutex;
    std::atomic<bool> m_gameActive = false;   // a game with achievements is loaded in rc_client
    std::atomic<bool> m_summaryDirty = false; // achievement counters need to be refreshed

    // Achievement list and unlock notifications
    struct Toast {
        std::string title;
        std::string description;
        uint32_t points = 0;
        std::string iconUrl;
        std::chrono::steady_clock::time_point start;
    };

    ImageCache m_images;
    std::atomic<bool> m_listDirty = false;
    mutable std::mutex m_listMutex;
    std::vector<AchievementInfo> m_achievements;
    std::mutex m_toastMutex;
    std::deque<Toast> m_toasts;

    // HTTP worker
    std::thread m_worker;
    std::mutex m_queueMutex;
    std::condition_variable m_queueCV;
    std::deque<HttpRequest> m_queue;
    std::atomic<bool> m_stopRequested = false;
    std::string m_userAgent;

    // State shared between the worker and the GUI thread
    mutable std::mutex m_stateMutex;
    Status m_status;
    std::optional<LoginResult> m_pendingLogin; // successful login to be saved by Poll()
    bool m_clearSavedToken = false;            // saved token was rejected; Poll() must erase it
    std::string m_lastLogMessage;              // last warning/error reported by rcheevos (for diagnostics)
};

} // namespace app::services
