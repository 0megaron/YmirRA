#include "retroachievements_service.hpp"
#include "retroachievements_hash.hpp"

#include <app/imgui_data.hpp>
#include <app/services/graphics_service.hpp>

#include <rc_api_request.h>
#include <rc_client.h>
#include <rc_consoles.h>
#include <rc_error.h>
#include <rc_hash.h>

#include <ymir/media/disc.hpp>
#include <ymir/media/loader/loader.hpp>
#include <ymir/sys/saturn.hpp>

#include <curl/curl.h>

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstring>
#include <iostream>
#include <memory>
#include <utility>

namespace app::services {

// -----------------------------------------------------------------------------
// Disc reader for rcheevos
//
// rcheevos reads discs through a small set of callbacks. Instead of letting it parse CUE/BIN files by itself (it can't
// read CHD at all), these callbacks use Ymir's own disc loader, so every format supported by the emulator also works
// for achievements.
//
// Sector numbers used by rcheevos are absolute logical block addresses (LBA), where LBA 0 is the first sector of the
// first track. Ymir uses frame addresses (FAD), which are LBA + 150 (the 2 second lead-in).

namespace cdreader {

inline constexpr uint32_t kFADOffset = 150;

struct TrackHandle {
    ymir::media::Disc disc;
    const ymir::media::Track *track = nullptr;
};

static std::filesystem::path PathFromUtf8(const char *path) {
    const char *end = path + std::strlen(path);
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t *>(path),
                                               reinterpret_cast<const char8_t *>(end)));
}

static std::string PathToUtf8(const std::filesystem::path &path) {
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
}

static bool IsDataTrack(const ymir::media::Track &track) {
    return track.controlADR != 0x00 && (track.controlADR & 0x40) != 0;
}

static const ymir::media::Track *SelectTrack(const ymir::media::Disc &disc, uint32_t trackNumber) {
    if (disc.sessions.empty()) {
        return nullptr;
    }
    const auto &session = disc.sessions.front();

    auto exists = [](const ymir::media::Track &t) { return t.controlADR != 0x00; };

    switch (trackNumber) {
    case RC_HASH_CDTRACK_FIRST_DATA:
        for (const auto &t : session.tracks) {
            if (exists(t) && IsDataTrack(t)) {
                return &t;
            }
        }
        return nullptr;
    case RC_HASH_CDTRACK_LAST: {
        const ymir::media::Track *last = nullptr;
        for (const auto &t : session.tracks) {
            if (exists(t)) {
                last = &t;
            }
        }
        return last;
    }
    case RC_HASH_CDTRACK_LARGEST: {
        const ymir::media::Track *largest = nullptr;
        for (const auto &t : session.tracks) {
            if (exists(t) && (largest == nullptr || (t.endFrameAddress - t.startFrameAddress) >
                                                        (largest->endFrameAddress - largest->startFrameAddress))) {
                largest = &t;
            }
        }
        return largest;
    }
    case RC_HASH_CDTRACK_FIRST_OF_SECOND_SESSION:
        if (disc.sessions.size() < 2) {
            return nullptr;
        }
        {
            const auto &second = disc.sessions[1];
            const auto &t = second.tracks[std::min<uint32_t>(second.firstTrackIndex, 98)];
            return exists(t) ? &t : nullptr;
        }
    default:
        if (trackNumber >= 1 && trackNumber <= session.tracks.size() && exists(session.tracks[trackNumber - 1])) {
            return &session.tracks[trackNumber - 1];
        }
        return nullptr;
    }
}

static void *OpenTrack(const char *path, uint32_t trackNumber) {
    auto handle = std::make_unique<TrackHandle>();
    const bool ok = ymir::media::LoadDisc(PathFromUtf8(path), handle->disc, false,
                                          [](ymir::media::MessageType, std::string) {});
    if (!ok) {
        return nullptr;
    }
    handle->track = SelectTrack(handle->disc, trackNumber);
    if (handle->track == nullptr) {
        return nullptr;
    }
    return handle.release();
}

static size_t ReadSector(void *trackHandle, uint32_t sector, void *buffer, size_t requestedBytes) {
    const auto *handle = static_cast<const TrackHandle *>(trackHandle);
    if (handle == nullptr || handle->track == nullptr || buffer == nullptr) {
        return 0;
    }

    std::array<uint8_t, 2048> data{};
    if (!handle->track->ReadSectorUserData(sector + kFADOffset, data)) {
        return 0;
    }

    const size_t count = std::min<size_t>(requestedBytes, data.size());
    std::memcpy(buffer, data.data(), count);
    return count;
}

static void CloseTrack(void *trackHandle) {
    delete static_cast<TrackHandle *>(trackHandle);
}

static uint32_t FirstTrackSector(void *trackHandle) {
    const auto *handle = static_cast<const TrackHandle *>(trackHandle);
    if (handle == nullptr || handle->track == nullptr) {
        return 0;
    }
    const uint32_t fad = handle->track->index01FrameAddress;
    return fad >= kFADOffset ? fad - kFADOffset : 0;
}

} // namespace cdreader

// -----------------------------------------------------------------------------
// Standalone disc hashing (used by the command line tool)

std::optional<std::string> ComputeSaturnDiscHash(const std::filesystem::path &path) {
    const std::string pathUtf8 = cdreader::PathToUtf8(path);

    rc_hash_callbacks_t callbacks{};
    callbacks.cdreader.open_track = &cdreader::OpenTrack;
    callbacks.cdreader.read_sector = &cdreader::ReadSector;
    callbacks.cdreader.close_track = &cdreader::CloseTrack;
    callbacks.cdreader.first_track_sector = &cdreader::FirstTrackSector;

    rc_hash_iterator_t iterator;
    rc_hash_initialize_iterator(&iterator, pathUtf8.c_str(), nullptr, 0);
    // Replace the whole reader (rcheevos installs a default one that takes precedence over individual callbacks)
    iterator.callbacks.cdreader = callbacks.cdreader;

    char hash[33]{};
    const int ok = rc_hash_generate(hash, RC_CONSOLE_SATURN, &iterator);
    rc_hash_destroy_iterator(&iterator);

    if (!ok || hash[0] == '\0') {
        return std::nullopt;
    }
    return std::string(hash);
}

int RunHashTool(std::istream &in, std::ostream &out) {
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        const auto hash = ComputeSaturnDiscHash(cdreader::PathFromUtf8(line.c_str()));
        if (hash) {
            out << "OK\t" << *hash << '\t' << line << '\n';
        } else {
            out << "ERR\t\t" << line << '\n';
        }
        out.flush();
    }
    return 0;
}

// -----------------------------------------------------------------------------
// Construction / lifetime

RetroAchievementsService::RetroAchievementsService(SharedContext &context, Settings &settings)
    : m_context(context)
    , m_settings(settings) {}

RetroAchievementsService::~RetroAchievementsService() {
    Stop();
}

void RetroAchievementsService::Start() {
    if (m_client != nullptr) {
        return;
    }

    curl_global_init(CURL_GLOBAL_ALL);

    m_client = rc_client_create(&RetroAchievementsService::ReadMemory, &RetroAchievementsService::ServerCall);
    rc_client_set_userdata(m_client, this);

    // Hardcore mode restrictions are not implemented yet
    rc_client_set_hardcore_enabled(m_client, 0);

    rc_client_set_event_handler(m_client, &RetroAchievementsService::OnEvent);

    // Read discs (including CHD) with Ymir's own loader
    rc_hash_callbacks_t hashCallbacks{};
    hashCallbacks.cdreader.open_track = &cdreader::OpenTrack;
    hashCallbacks.cdreader.read_sector = &cdreader::ReadSector;
    hashCallbacks.cdreader.close_track = &cdreader::CloseTrack;
    hashCallbacks.cdreader.first_track_sector = &cdreader::FirstTrackSector;
    rc_client_set_hash_callbacks(m_client, &hashCallbacks);

    // Keep the last warning/error around to explain failures in the UI
    rc_client_enable_logging(m_client, RC_CLIENT_LOG_LEVEL_WARN, &RetroAchievementsService::OnLogMessage);

    char clause[64]{};
    rc_client_get_user_agent_clause(m_client, clause, sizeof(clause));
    m_userAgent = fmt::format("Ymir/{} {}", Ymir_VERSION, clause);

    m_stopRequested = false;
    m_worker = std::thread([this] { WorkerThread(); });
    m_images.Start(m_userAgent);
}

void RetroAchievementsService::Stop() {
    if (m_client == nullptr) {
        return;
    }

    // Stop the worker first so no callbacks can reach the client while it is being destroyed
    m_stopRequested = true;
    m_queueCV.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    {
        std::lock_guard lock{m_queueMutex};
        m_queue.clear();
    }
    m_images.Stop();

    {
        std::lock_guard frameLock{m_frameMutex};
        m_gameActive = false;
        rc_client_destroy(m_client);
        m_client = nullptr;
    }
    m_gamePath.clear();
    m_gamePathUtf8.clear();

    curl_global_cleanup();

    SetStatus(LoginState::LoggedOut, "");
}

// -----------------------------------------------------------------------------
// GUI thread API

void RetroAchievementsService::Poll() {
    if (m_client == nullptr) {
        return;
    }

    {
        std::lock_guard lock{m_frameMutex};
        rc_client_idle(m_client);
    }

    if (m_summaryDirty.exchange(false)) {
        RefreshSummary();
    }
    if (m_listDirty.exchange(false)) {
        RefreshAchievementList();
    }
    m_images.Poll(m_context.serviceLocator.GetRequired<GraphicsService>());

    // Apply results produced by the worker thread
    std::optional<LoginResult> login;
    bool clearToken = false;
    {
        std::lock_guard lock{m_stateMutex};
        login = std::move(m_pendingLogin);
        m_pendingLogin.reset();
        clearToken = std::exchange(m_clearSavedToken, false);
    }
    auto &ra = m_settings.retroAchievements;
    if (login) {
        ra.username = login->username;
        ra.token = login->token;
        m_settings.MakeDirty();
        m_autoLoginTried = true; // we are already logged in; no need to log in again with the new token
    }
    if (clearToken) {
        ra.token.clear();
        m_settings.MakeDirty();
    }

    // Automatic login with the saved token (once per session)
    if (!m_autoLoginTried && ra.enabled && !ra.username.empty() && !ra.token.empty()) {
        m_autoLoginTried = true;
        BeginTokenLogin(ra.username, ra.token);
    }

    // Keep the game loaded in rc_client in sync with the disc loaded in the emulator
    const std::filesystem::path discPath = ra.enabled ? m_context.state.loadedDiscImagePath : std::filesystem::path{};
    if (!m_gamePath.empty() && m_gamePath != discPath) {
        UnloadGame();
    }
    if (m_gamePath.empty() && !discPath.empty() && GetStatus().state == LoginState::LoggedIn) {
        BeginLoadGame(discPath);
    }
}

void RetroAchievementsService::LoginWithPassword(const std::string &username, const std::string &password) {
    if (m_client == nullptr || username.empty() || password.empty()) {
        return;
    }
    m_tokenLoginInFlight = false;
    SetStatus(LoginState::LoggingIn, "");
    // rc_client builds the request immediately, so the strings don't need to outlive this call
    rc_client_begin_login_with_password(m_client, username.c_str(), password.c_str(),
                                        &RetroAchievementsService::OnLoginFinished, this);
}

void RetroAchievementsService::Logout() {
    if (m_client == nullptr) {
        return;
    }
    {
        std::lock_guard frameLock{m_frameMutex};
        m_gameActive = false;
        rc_client_logout(m_client);
    }

    auto &ra = m_settings.retroAchievements;
    ra.token.clear();
    m_settings.MakeDirty();
    m_autoLoginTried = true; // don't log back in automatically after an explicit logout
    m_tokenLoginInFlight = false;
    m_gamePath.clear();
    m_gamePathUtf8.clear();
    {
        std::lock_guard listLock{m_listMutex};
        m_achievements.clear();
    }

    std::lock_guard lock{m_stateMutex};
    m_pendingLogin.reset();
    m_status = Status{};
}

RetroAchievementsService::Status RetroAchievementsService::GetStatus() const {
    std::lock_guard lock{m_stateMutex};
    return m_status;
}

// -----------------------------------------------------------------------------
// Internals

void RetroAchievementsService::DoFrame() {
    if (!m_gameActive) {
        return;
    }
    std::lock_guard lock{m_frameMutex};
    if (m_client != nullptr && m_gameActive) {
        rc_client_do_frame(m_client);
    }
}

void RetroAchievementsService::OnSystemReset() {
    if (!m_gameActive) {
        return;
    }
    std::lock_guard lock{m_frameMutex};
    if (m_client != nullptr && m_gameActive) {
        rc_client_reset(m_client);
    }
}

void RetroAchievementsService::OnStateLoaded() {
    // Same treatment as a reset: the memory contents just jumped, so conditions that were half-way done are void
    OnSystemReset();
}

std::vector<RetroAchievementsService::AchievementInfo> RetroAchievementsService::GetAchievements() const {
    std::lock_guard lock{m_listMutex};
    return m_achievements;
}

ImTextureID RetroAchievementsService::GetImage(const std::string &url) {
    return m_images.Get(m_context.serviceLocator.GetRequired<GraphicsService>(), url);
}

void RetroAchievementsService::RefreshAchievementList() {
    std::vector<AchievementInfo> list;
    {
        std::lock_guard frameLock{m_frameMutex};
        if (m_client == nullptr || !m_gameActive) {
            return;
        }
        rc_client_achievement_list_t *raList = rc_client_create_achievement_list(
            m_client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
        if (raList == nullptr) {
            return;
        }
        for (uint32_t b = 0; b < raList->num_buckets; ++b) {
            const rc_client_achievement_bucket_t &bucket = raList->buckets[b];
            for (uint32_t i = 0; i < bucket.num_achievements; ++i) {
                const rc_client_achievement_t *a = bucket.achievements[i];
                AchievementInfo info;
                info.id = a->id;
                info.title = a->title ? a->title : "";
                info.description = a->description ? a->description : "";
                info.points = a->points;
                info.unlocked = a->unlocked != 0 || a->state == RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED;
                const char *url = info.unlocked ? a->badge_url : a->badge_locked_url;
                info.iconUrl = url ? url : "";
                list.push_back(std::move(info));
            }
        }
        rc_client_destroy_achievement_list(raList);
    }

    std::lock_guard lock{m_listMutex};
    m_achievements = std::move(list);
}

void RetroAchievementsService::DrawOverlay(const ImGuiViewport *viewport) {
    using namespace std::chrono_literals;
    constexpr auto kDisplayDuration = 6s;
    constexpr auto kFadeDuration = 1s;
    constexpr size_t kMaxToasts = 3;

    const auto now = std::chrono::steady_clock::now();
    std::vector<Toast> toasts;
    {
        std::lock_guard lock{m_toastMutex};
        while (!m_toasts.empty() && now >= m_toasts.front().start + kDisplayDuration + kFadeDuration) {
            m_toasts.pop_front();
        }
        const size_t first = m_toasts.size() > kMaxToasts ? m_toasts.size() - kMaxToasts : 0;
        toasts.assign(m_toasts.begin() + first, m_toasts.end());
    }
    if (toasts.empty()) {
        return;
    }

    const YmirImGuiData *imguiData = GetYmirImGuiData();
    const float scale = imguiData->displayScale;
    const float iconSize = 64.0f * scale;
    const float pad = 10.0f * scale;
    const float width = 380.0f * scale;
    const float textWidth = width - iconSize - pad * 3.0f;
    const float titleSize = imguiData->fontSizes.large * scale;
    const float descSize = imguiData->fontSizes.small * scale;

    auto *drawList = ImGui::GetForegroundDrawList();
    const float left = viewport->WorkPos.x + viewport->WorkSize.x - width - pad;
    float bottom = viewport->WorkPos.y + viewport->WorkSize.y - pad;

    // Newest notification at the bottom
    for (auto it = toasts.rbegin(); it != toasts.rend(); ++it) {
        const Toast &toast = *it;

        float alpha = 1.0f;
        if (now >= toast.start + kDisplayDuration) {
            const float elapsed = std::chrono::duration<float>(now - toast.start - kDisplayDuration).count();
            alpha = 1.0f - elapsed / std::chrono::duration<float>(kFadeDuration).count();
        }
        alpha = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);

        const std::string title = toast.title + "  (" + std::to_string(toast.points) + " pts)";
        const ImVec2 titleExtent =
            imguiData->fonts.sansSerif.bold->CalcTextSizeA(titleSize, FLT_MAX, textWidth, title.c_str());
        const ImVec2 descExtent =
            imguiData->fonts.sansSerif.regular->CalcTextSizeA(descSize, FLT_MAX, textWidth, toast.description.c_str());
        const float contentHeight = titleExtent.y + 4.0f * scale + descExtent.y;
        const float height = (contentHeight > iconSize ? contentHeight : iconSize) + pad * 2.0f;

        const ImVec2 rectMin(left, bottom - height);
        const ImVec2 rectMax(left + width, bottom);
        drawList->AddRectFilled(rectMin, rectMax, ImGui::GetColorU32(ImVec4(0.06f, 0.06f, 0.09f, 0.88f * alpha)),
                                8.0f * scale);
        drawList->AddRect(rectMin, rectMax, ImGui::GetColorU32(ImVec4(0.96f, 0.62f, 0.04f, 0.9f * alpha)), 8.0f * scale,
                          0, 1.5f * scale);

        const ImVec2 iconMin(rectMin.x + pad, rectMin.y + pad);
        const ImVec2 iconMax(iconMin.x + iconSize, iconMin.y + iconSize);
        if (const ImTextureID texture = GetImage(toast.iconUrl); texture != 0) {
            drawList->AddImageRounded(texture, iconMin, iconMax, ImVec2(0, 0), ImVec2(1, 1),
                                      ImGui::GetColorU32(ImVec4(1, 1, 1, alpha)), 6.0f * scale);
        } else {
            drawList->AddRectFilled(iconMin, iconMax, ImGui::GetColorU32(ImVec4(0.3f, 0.3f, 0.35f, 0.6f * alpha)),
                                    6.0f * scale);
        }

        const float textX = iconMax.x + pad;
        drawList->AddText(imguiData->fonts.sansSerif.bold, titleSize, ImVec2(textX, rectMin.y + pad),
                          ImGui::GetColorU32(ImVec4(1.0f, 0.85f, 0.35f, alpha)), title.c_str(), nullptr, textWidth);
        drawList->AddText(imguiData->fonts.sansSerif.regular, descSize,
                          ImVec2(textX, rectMin.y + pad + titleExtent.y + 4.0f * scale),
                          ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, alpha)), toast.description.c_str(), nullptr,
                          textWidth);

        bottom = rectMin.y - pad * 0.5f;
    }
}

void RetroAchievementsService::RefreshSummary() {
    rc_client_user_game_summary_t summary{};
    {
        std::lock_guard frameLock{m_frameMutex};
        if (m_client == nullptr || !m_gameActive) {
            return;
        }
        rc_client_get_user_game_summary(m_client, &summary);
    }

    std::lock_guard lock{m_stateMutex};
    m_status.numAchievements = summary.num_core_achievements;
    m_status.numUnlocked = summary.num_unlocked_achievements;
    m_status.totalPoints = summary.points_core;
}

void RetroAchievementsService::SetStatus(LoginState state, std::string message) {
    std::lock_guard lock{m_stateMutex};
    m_status.state = state;
    m_status.message = std::move(message);
    if (state != LoginState::LoggedIn) {
        m_status.displayName.clear();
        m_status.score = 0;
    }
}

void RetroAchievementsService::BeginTokenLogin(const std::string &username, const std::string &token) {
    m_tokenLoginInFlight = true;
    SetStatus(LoginState::LoggingIn, "");
    rc_client_begin_login_with_token(m_client, username.c_str(), token.c_str(),
                                     &RetroAchievementsService::OnLoginFinished, this);
}

void RetroAchievementsService::BeginLoadGame(const std::filesystem::path &path) {
    m_gamePath = path;
    m_gamePathUtf8 = cdreader::PathToUtf8(path);
    {
        std::lock_guard lock{m_stateMutex};
        m_status.gameState = GameState::Loading;
        m_status.gameId = 0;
        m_status.gameTitle.clear();
        m_status.gameMessage.clear();
        m_status.numAchievements = m_status.numUnlocked = m_status.totalPoints = 0;
        m_lastLogMessage.clear();
    }
    std::lock_guard frameLock{m_frameMutex};
    m_gameActive = false;
    rc_client_begin_identify_and_load_game(m_client, RC_CONSOLE_SATURN, m_gamePathUtf8.c_str(), nullptr, 0,
                                           &RetroAchievementsService::OnGameLoaded, this);
}

void RetroAchievementsService::UnloadGame() {
    // Aborts any load in progress (its callback is invoked with RC_ABORTED and ignored)
    {
        std::lock_guard frameLock{m_frameMutex};
        m_gameActive = false;
        rc_client_unload_game(m_client);
    }
    m_gamePath.clear();
    m_gamePathUtf8.clear();
    {
        std::lock_guard listLock{m_listMutex};
        m_achievements.clear();
    }

    std::lock_guard lock{m_stateMutex};
    m_status.gameState = GameState::None;
    m_status.gameId = 0;
    m_status.gameTitle.clear();
    m_status.gameMessage.clear();
    m_status.numAchievements = m_status.numUnlocked = m_status.totalPoints = 0;
}

void RetroAchievementsService::EnqueueRequest(HttpRequest &&request) {
    {
        std::lock_guard lock{m_queueMutex};
        m_queue.push_back(std::move(request));
    }
    m_queueCV.notify_one();
}

// -----------------------------------------------------------------------------
// rcheevos callbacks

void RetroAchievementsService::ServerCall(const rc_api_request_t *request,
                                          void (*callback)(const rc_api_server_response_t *, void *),
                                          void *callbackData, rc_client_t *client) {
    auto *self = static_cast<RetroAchievementsService *>(rc_client_get_userdata(client));

    HttpRequest req{};
    req.url = request->url ? request->url : "";
    req.postData = request->post_data ? request->post_data : "";
    req.contentType = request->content_type ? request->content_type : "";
    req.callback = callback;
    req.callbackData = callbackData;
    self->EnqueueRequest(std::move(req));
}

uint32_t RetroAchievementsService::ReadMemory(uint32_t address, uint8_t *buffer, uint32_t numBytes,
                                              rc_client_t *client) {
    // May be called from the emulator thread (every frame) or from the HTTP worker thread (when validating the
    // achievement set right after it was downloaded). It only reads plain bytes from fixed-size arrays.
    //
    // RetroAchievements memory map for the Sega Saturn:
    //   0x000000-0x0FFFFF  Work RAM Low  (Saturn address 0x00200000)
    //   0x100000-0x1FFFFF  Work RAM High (Saturn address 0x06000000)
    //
    // Achievement sets for this console were authored using the Beetle Saturn core, which exposes memory swapped in
    // 16-bit units: the byte the achievement addresses as `X` is the byte the SH-2 sees at `X ^ 1`. This makes 16-bit
    // reads (little-endian in rcheevos) return the same value the big-endian SH-2 sees. Ymir keeps RAM in the SH-2's
    // natural byte order, so the same swap is applied here.
    auto *self = static_cast<RetroAchievementsService *>(rc_client_get_userdata(client));
    if (self == nullptr || !self->m_context.saturn.instance) {
        return 0;
    }
    const auto &mem = self->m_context.saturn.instance->mem;

    constexpr uint32_t kLowSize = 0x100000;
    constexpr uint32_t kHighSize = 0x100000;

    uint32_t count = 0;
    for (; count < numBytes; ++count) {
        const uint32_t ra = address + count;
        if (ra < kLowSize) {
            buffer[count] = mem.WRAMLow[ra ^ 1u];
        } else if (ra - kLowSize < kHighSize) {
            buffer[count] = mem.WRAMHigh[(ra - kLowSize) ^ 1u];
        } else {
            break;
        }
    }
    return count;
}

void RetroAchievementsService::OnLoginFinished(int result, const char *errorMessage, rc_client_t *client,
                                               void *userdata) {
    // Runs on the HTTP worker thread (or on the calling thread if the request fails immediately)
    auto *self = static_cast<RetroAchievementsService *>(userdata);
    const bool wasTokenLogin = self->m_tokenLoginInFlight.exchange(false);

    if (result == RC_OK) {
        const rc_client_user_t *user = rc_client_get_user_info(client);
        if (user == nullptr) {
            self->SetStatus(LoginState::Failed, "Login succeeded but no user information was returned");
            return;
        }

        std::lock_guard lock{self->m_stateMutex};
        self->m_status.state = LoginState::LoggedIn;
        self->m_status.message.clear();
        self->m_status.displayName = user->display_name ? user->display_name : user->username;
        self->m_status.score = user->score;
        self->m_pendingLogin = LoginResult{user->username ? user->username : "", user->token ? user->token : ""};
        return;
    }

    const std::string message = errorMessage ? errorMessage : "Unknown error";
    if (result == RC_INVALID_CREDENTIALS) {
        // The saved token is no longer valid (e.g. password changed or token reset)
        std::lock_guard lock{self->m_stateMutex};
        self->m_status.state = LoginState::Failed;
        self->m_status.message = fmt::format("Login failed: {}", message);
        self->m_status.displayName.clear();
        self->m_status.score = 0;
        if (wasTokenLogin) {
            self->m_clearSavedToken = true;
        }
        return;
    }

    self->SetStatus(LoginState::Failed, fmt::format("Login failed: {}", message));
}

void RetroAchievementsService::OnGameLoaded(int result, const char *errorMessage, rc_client_t *client,
                                            void *userdata) {
    // Runs on the HTTP worker thread (or on the calling thread if loading fails immediately)
    auto *self = static_cast<RetroAchievementsService *>(userdata);

    if (result == RC_ABORTED) {
        return; // the game was unloaded while loading; the new state has already been set
    }

    const rc_client_game_t *game = result == RC_OK ? rc_client_get_game_info(client) : nullptr;
    if (game != nullptr && game->id != 0) {
        rc_client_user_game_summary_t summary{};
        rc_client_get_user_game_summary(client, &summary);

        std::lock_guard lock{self->m_stateMutex};
        self->m_status.gameState = GameState::Loaded;
        self->m_status.gameId = game->id;
        self->m_status.gameTitle = game->title ? game->title : "";
        self->m_status.numAchievements = summary.num_core_achievements;
        self->m_status.numUnlocked = summary.num_unlocked_achievements;
        self->m_status.totalPoints = summary.points_core;
        self->m_status.gameMessage.clear();
        self->m_gameActive = true;
        self->m_listDirty = true;
        return;
    }

    std::string message = errorMessage ? errorMessage : "Game not recognized by RetroAchievements";
    std::lock_guard lock{self->m_stateMutex};
    if (!self->m_lastLogMessage.empty() && self->m_lastLogMessage != message) {
        message += fmt::format(" ({})", self->m_lastLogMessage);
    }
    self->m_gameActive = false;
    self->m_status.gameState = GameState::Failed;
    self->m_status.gameId = 0;
    self->m_status.gameTitle.clear();
    self->m_status.gameMessage = std::move(message);
}

void RetroAchievementsService::OnEvent(const rc_client_event_t *event, rc_client_t *client) {
    // Runs on the emulator thread (inside rc_client_do_frame) or on the HTTP worker thread.
    // SharedContext::DisplayMessage is safe to call from any thread.
    auto *self = static_cast<RetroAchievementsService *>(rc_client_get_userdata(client));
    if (self == nullptr) {
        return;
    }

    switch (event->type) {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
        if (event->achievement != nullptr) {
            {
                // The achievement is only valid during this callback, so everything is copied
                Toast toast;
                toast.title = event->achievement->title ? event->achievement->title : "";
                toast.description = event->achievement->description ? event->achievement->description : "";
                toast.points = event->achievement->points;
                toast.iconUrl = event->achievement->badge_url ? event->achievement->badge_url : "";
                toast.start = std::chrono::steady_clock::now();
                std::lock_guard lock{self->m_toastMutex};
                self->m_toasts.push_back(std::move(toast));
            }
            self->m_context.DisplayMessage(fmt::format("Achievement unlocked: {} ({} points)",
                                                       event->achievement->title ? event->achievement->title : "?",
                                                       event->achievement->points));
        }
        self->m_summaryDirty = true;
        self->m_listDirty = true;
        break;
    case RC_CLIENT_EVENT_GAME_COMPLETED: {
        const rc_client_game_t *game = rc_client_get_game_info(client);
        self->m_context.DisplayMessage(fmt::format("Congratulations! You have unlocked every achievement in {}",
                                                   (game && game->title) ? game->title : "this game"));
        self->m_summaryDirty = true;
        break;
    }
    case RC_CLIENT_EVENT_SERVER_ERROR:
        if (event->server_error != nullptr) {
            self->m_context.DisplayMessage(fmt::format("RetroAchievements server error ({}): {}",
                                                       event->server_error->api ? event->server_error->api : "?",
                                                       event->server_error->error_message
                                                           ? event->server_error->error_message
                                                           : "unknown error"));
        }
        break;
    case RC_CLIENT_EVENT_DISCONNECTED:
        self->m_context.DisplayMessage("RetroAchievements: connection lost, unlocks will be sent when it is back");
        break;
    case RC_CLIENT_EVENT_RECONNECTED:
        self->m_context.DisplayMessage("RetroAchievements: connection restored");
        break;
    default: break;
    }
}

void RetroAchievementsService::OnLogMessage(const char *message, const rc_client_t *client) {
    auto *self = static_cast<RetroAchievementsService *>(rc_client_get_userdata(client));
    if (self == nullptr || message == nullptr) {
        return;
    }
    std::lock_guard lock{self->m_stateMutex};
    self->m_lastLogMessage = message;
}

// -----------------------------------------------------------------------------
// HTTP worker thread

void RetroAchievementsService::WorkerThread() {
    CURL *curl = curl_easy_init();
    if (curl == nullptr) {
        return;
    }

    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CA_CACHE_TIMEOUT, 604800L);
    curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, m_userAgent.c_str());
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(
        curl, CURLOPT_WRITEFUNCTION, +[](char *data, size_t size, size_t nmemb, void *clientp) -> size_t {
            static_cast<std::string *>(clientp)->append(data, size * nmemb);
            return size * nmemb;
        });
    // Abort transfers quickly when shutting down
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &m_stopRequested);
    curl_easy_setopt(
        curl, CURLOPT_XFERINFOFUNCTION,
        +[](void *clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
            return static_cast<std::atomic<bool> *>(clientp)->load() ? 1 : 0;
        });

    while (true) {
        HttpRequest req;
        {
            std::unique_lock lock{m_queueMutex};
            m_queueCV.wait(lock, [&] { return m_stopRequested.load() || !m_queue.empty(); });
            if (m_stopRequested) {
                break;
            }
            req = std::move(m_queue.front());
            m_queue.pop_front();
        }

        std::string body;
        curl_slist *headers = nullptr;

        curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        if (!req.postData.empty()) {
            if (!req.contentType.empty()) {
                headers = curl_slist_append(headers, fmt::format("Content-Type: {}", req.contentType).c_str());
            }
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req.postData.c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(req.postData.size()));
        } else {
            curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
        }
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

        const CURLcode err = curl_easy_perform(curl);

        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);

        if (m_stopRequested) {
            break;
        }

        rc_api_server_response_t response{};
        if (err == CURLE_OK) {
            response.body = body.c_str();
            response.body_length = body.size();
            response.http_status_code = static_cast<int>(status);
        } else {
            // Network failure: let rcheevos know that it may retry later
            body = curl_easy_strerror(err);
            response.body = body.c_str();
            response.body_length = body.size();
            response.http_status_code = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
        }
        {
            // rcheevos expects its API calls (including the completion of server requests) not to overlap with
            // loading/unloading games or evaluating frames, so this uses the same lock as those operations.
            // Lock order is always m_frameMutex -> rcheevos' internal mutex.
            std::lock_guard frameLock{m_frameMutex};
            if (m_client != nullptr) {
                req.callback(&response, req.callbackData);
            }
        }
    }

    curl_easy_cleanup(curl);
}

} // namespace app::services
