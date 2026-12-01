#pragma once

#include "studio_app.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <mutex>
#include <string>
#include <thread>

namespace sdf_studio {

class StudioLiveServer {
public:
    StudioLiveServer() = default;
    ~StudioLiveServer();

    StudioLiveServer(const StudioLiveServer&) = delete;
    StudioLiveServer& operator=(const StudioLiveServer&) = delete;

    bool start(StudioApp& app,
               uint16_t preferred_port = 8795u,
               std::filesystem::path instances_dir = {});
    void stop();

    // Must be called once per frame on the Studio main/UI thread before/around tick_frame.
    void pump();

    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    uint16_t port() const noexcept { return bound_port_; }
    const std::string& token() const noexcept { return token_; }
    const std::filesystem::path& registry_file() const noexcept { return registry_file_; }

    static std::filesystem::path default_instances_dir();

private:
    struct PendingTask {
        enum class Kind : uint8_t { Status = 0, Reload, Focus };
        Kind kind = Kind::Status;
        std::string body_json;
        std::promise<std::pair<int, std::string>> done;
    };

    void accept_loop();
    void handle_client(uintptr_t sock_handle);
    std::pair<int, std::string> execute_on_main(PendingTask::Kind kind, std::string body_json);
    void write_registry_file();

    StudioApp* app_ = nullptr;
    uintptr_t listen_sock_ = ~uintptr_t(0);
    std::atomic<bool> running_{false};
    std::atomic<bool> wsa_init_{false};
    uint16_t bound_port_ = 0u;
    std::string token_;
    std::filesystem::path instances_dir_;
    std::filesystem::path registry_file_;
    std::string last_registered_doc_;
    std::jthread thread_;

    std::mutex queue_mtx_;
    std::deque<PendingTask*> queue_;
};

} // namespace sdf_studio
