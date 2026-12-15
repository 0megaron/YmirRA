#include "retroachievements_service.hpp"

#include <rc_api_request.h>
#include <rc_client.h>
#include <rc_error.h>

#include <curl/curl.h>

#include <fmt/format.h>

#include <utility>

namespace app::services {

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

    char clause[64]{};
    rc_client_get_user_agent_clause(m_client, clause, sizeof(clause));
    m_userAgent = fmt::format("Ymir/{} {}", Ymir_VERSION, clause);

    m_stopRequested = false;
    m_worker = std::thread([this] { WorkerThread(); });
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

    rc_client_destroy(m_client);
    m_client = nullptr;

    curl_global_cleanup();

    SetStatus(LoginState::LoggedOut, "");
}

// -----------------------------------------------------------------------------
// GUI thread API

void RetroAchievementsService::Poll() {
    if (m_client == nullptr) {
        return;
    }

    rc_client_idle(m_client);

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
    rc_client_logout(m_client);

    auto &ra = m_settings.retroAchievements;
    ra.token.clear();
    m_settings.MakeDirty();
    m_autoLoginTried = true; // don't log back in automatically after an explicit logout
    m_tokenLoginInFlight = false;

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

uint32_t RetroAchievementsService::ReadMemory(uint32_t, uint8_t *, uint32_t, rc_client_t *) {
    // Not needed until games are loaded into rc_client (later stage)
    return 0;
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
        req.callback(&response, req.callbackData);
    }

    curl_easy_cleanup(curl);
}

} // namespace app::services
