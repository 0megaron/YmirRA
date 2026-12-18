#include "retroachievements_images.hpp"

#include <app/services/graphics_service.hpp>

#include <curl/curl.h>

#include <stb_image.h>

#include <cstring>

namespace app::services {

namespace {

    // Badges are tiny (a few KB). Anything bigger than this is not a badge.
    constexpr size_t kMaxDownloadSize = 2 * 1024 * 1024;
    constexpr int kMaxImageDimension = 1024;

    struct DownloadBuffer {
        std::string data;
        bool tooBig = false;
    };

} // namespace

ImageCache::~ImageCache() {
    Stop();
}

void ImageCache::Start(std::string userAgent) {
    if (m_worker.joinable()) {
        return;
    }
    m_userAgent = std::move(userAgent);
    m_stopRequested = false;
    m_worker = std::thread([this] { WorkerThread(); });
}

void ImageCache::Stop() {
    m_stopRequested = true;
    m_cv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

std::optional<ImageCache::DecodedImage> ImageCache::Download(const std::string &url, const std::string &userAgent,
                                                             const std::atomic<bool> *stop) {
    CURL *curl = curl_easy_init();
    if (curl == nullptr) {
        return std::nullopt;
    }

    DownloadBuffer buffer;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CA_CACHE_TIMEOUT, 604800L);
    curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, userAgent.c_str());
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L); // HTTP errors (404, ...) count as failures
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
    curl_easy_setopt(
        curl, CURLOPT_WRITEFUNCTION, +[](char *data, size_t size, size_t nmemb, void *clientp) -> size_t {
            auto *buf = static_cast<DownloadBuffer *>(clientp);
            if (buf->data.size() + size * nmemb > kMaxDownloadSize) {
                buf->tooBig = true;
                return 0; // abort the transfer
            }
            buf->data.append(data, size * nmemb);
            return size * nmemb;
        });
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool> *>(stop));
    curl_easy_setopt(
        curl, CURLOPT_XFERINFOFUNCTION, +[](void *clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
            const auto *flag = static_cast<const std::atomic<bool> *>(clientp);
            return (flag != nullptr && flag->load()) ? 1 : 0;
        });

    const CURLcode result = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (result != CURLE_OK || buffer.tooBig || buffer.data.empty()) {
        return std::nullopt;
    }

    int width = 0, height = 0, channels = 0;
    stbi_uc *pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc *>(buffer.data.data()),
                                            static_cast<int>(buffer.data.size()), &width, &height, &channels, 4);
    if (pixels == nullptr) {
        return std::nullopt;
    }
    if (width <= 0 || height <= 0 || width > kMaxImageDimension || height > kMaxImageDimension) {
        stbi_image_free(pixels);
        return std::nullopt;
    }

    DecodedImage image;
    image.width = width;
    image.height = height;
    image.rgba.assign(pixels, pixels + static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    stbi_image_free(pixels);
    return image;
}

void ImageCache::WorkerThread() {
    while (true) {
        std::string url;
        {
            std::unique_lock lock{m_mutex};
            m_cv.wait(lock, [&] { return m_stopRequested.load() || !m_requests.empty(); });
            if (m_stopRequested) {
                return;
            }
            url = std::move(m_requests.front());
            m_requests.pop_front();
        }

        auto image = Download(url, m_userAgent, &m_stopRequested);

        std::lock_guard lock{m_mutex};
        m_results.push_back({std::move(url), std::move(image)});
    }
}

ImTextureID ImageCache::Get(const GraphicsService &graphics, const std::string &url) {
    if (url.empty()) {
        return 0;
    }

    auto it = m_entries.find(url);
    if (it == m_entries.end()) {
        m_entries.emplace(url, Entry{});
        {
            std::lock_guard lock{m_mutex};
            m_requests.push_back(url);
        }
        m_cv.notify_one();
        return 0;
    }

    if (it->second.state != Entry::State::Ready) {
        return 0;
    }
    return graphics.GetImGuiTextureID(it->second.texture);
}

void ImageCache::Poll(GraphicsService &graphics) {
    std::vector<Result> results;
    {
        std::lock_guard lock{m_mutex};
        results.swap(m_results);
    }

    for (auto &result : results) {
        Entry &entry = m_entries[result.url];
        if (!result.image) {
            entry.state = Entry::State::Failed;
            continue;
        }

        // The setup function can be invoked again if the graphics backend is recreated, so it keeps its own copy
        auto pixels = std::make_shared<std::vector<uint8_t>>(std::move(result.image->rgba));
        const int width = result.image->width;
        const int height = result.image->height;

        auto created = graphics.CreateTexture(
            {
                .width = static_cast<uint32_t>(width),
                .height = static_cast<uint32_t>(height),
                .format = gfx::PixelFormat::R8G8B8A8_UNORM,
                .access = gfx::TextureAccess::Static,
                .name = "[Ymir] RetroAchievements image",
            },
            [pixels, width, height](gfx::GUITextureHandle, bool, void *data, size_t pitch) {
                auto *bytes = static_cast<char *>(data);
                for (int y = 0; y < height; ++y) {
                    std::memcpy(bytes + static_cast<size_t>(y) * pitch,
                                pixels->data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4,
                                static_cast<size_t>(width) * 4);
                }
            });
        if (created) {
            entry.texture = created.Value();
            entry.state = Entry::State::Ready;
        } else {
            entry.state = Entry::State::Failed;
        }
    }
}

} // namespace app::services
