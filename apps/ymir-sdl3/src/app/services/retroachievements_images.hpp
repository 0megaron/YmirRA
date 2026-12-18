#pragma once

#include <imgui.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace app::services {

class GraphicsService;

/// @brief Downloads images (achievement badges) from the web and exposes them as ImGui textures.
///
/// Downloading and decoding happen on a worker thread. Textures are created from `Poll()` (GUI thread), since texture
/// creation must happen on the thread that owns the graphics context.
class ImageCache {
public:
    struct DecodedImage {
        int width = 0;
        int height = 0;
        std::vector<uint8_t> rgba; // 4 bytes per pixel
    };

    ImageCache() = default;
    ~ImageCache();

    ImageCache(const ImageCache &) = delete;
    ImageCache &operator=(const ImageCache &) = delete;

    /// @brief Starts the download thread.
    void Start(std::string userAgent);

    /// @brief Stops the download thread. Textures are owned by the graphics service and are released with it.
    void Stop();

    /// @brief Retrieves the texture of the image at the given URL, requesting its download if it wasn't requested yet.
    /// @return the texture ID, or 0 while the image is still loading or if it could not be loaded
    ImTextureID Get(const GraphicsService &graphics, const std::string &url);

    /// @brief Creates textures for the images that finished downloading. Call from the GUI thread.
    void Poll(GraphicsService &graphics);

    /// @brief Downloads and decodes one image. Blocking; used by the worker thread (and by tests).
    /// @param[in] stop optional flag that aborts the transfer when set
    static std::optional<DecodedImage> Download(const std::string &url, const std::string &userAgent,
                                                const std::atomic<bool> *stop = nullptr);

private:
    struct Entry {
        enum class State { Loading, Ready, Failed };
        State state = State::Loading;
        uint32_t texture = 0;
    };

    struct Result {
        std::string url;
        std::optional<DecodedImage> image;
    };

    void WorkerThread();

    std::string m_userAgent;
    std::thread m_worker;
    std::atomic<bool> m_stopRequested = false;

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<std::string> m_requests; // URLs waiting to be downloaded
    std::vector<Result> m_results;      // downloaded images waiting for their texture to be created

    std::unordered_map<std::string, Entry> m_entries; // GUI thread only
};

} // namespace app::services
