#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "studio_live_server.h"
#include "agent/agent_json.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>

namespace sdf_studio {
namespace {

std::string make_random_hex_token() {
    std::random_device rd;
    const uint64_t a = (uint64_t(rd()) << 32) ^ uint64_t(rd()) ^
                       uint64_t(std::chrono::high_resolution_clock::now().time_since_epoch().count());
    const uint64_t b = (uint64_t(rd()) << 32) ^ uint64_t(rd()) ^ uint64_t(GetCurrentProcessId());
    char buf[33]{};
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(a),
                  static_cast<unsigned long long>(b));
    return std::string(buf);
}

std::string query_window_station_name() {
    HWINSTA ws = GetProcessWindowStation();
    if (!ws) return "";
    wchar_t wbuf[128]{};
    DWORD need = 0;
    if (GetUserObjectInformationW(ws, UOI_NAME, wbuf, sizeof(wbuf), &need)) {
        int len = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, nullptr, 0, nullptr, nullptr);
        if (len > 1) {
            std::string s(static_cast<size_t>(len - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, s.data(), len, nullptr, nullptr);
            return s;
        }
    }
    return "";
}

bool atomic_write_text_file(const std::filesystem::path& path, std::string_view content) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    static std::atomic<uint64_t> seq{0ull};
    const auto tmp = path.parent_path() /
        (path.filename().wstring() + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
         std::to_wstring(seq.fetch_add(1ull, std::memory_order_relaxed)));
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
        f.flush();
        if (!f.good()) {
            f.close();
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

std::string trim_http(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

bool iequals_ascii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        if (std::tolower(ca) != std::tolower(cb)) return false;
    }
    return true;
}

const char* http_status_text(int code) noexcept {
    switch (code) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 422: return "Unprocessable Entity";
    case 504: return "Gateway Timeout";
    default: return "Internal Server Error";
    }
}

void send_http_json(SOCKET s, int code, const std::string& json_body) {
    char hdr[256];
    const int n = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: application/json; charset=utf-8\r\n"
        "Content-Length: %zu\r\nConnection: close\r\n\r\n",
        code, http_status_text(code), json_body.size());
    if (n > 0) send(s, hdr, n, 0);
    if (!json_body.empty()) {
        size_t sent = 0;
        while (sent < json_body.size()) {
            const int r = send(s, json_body.data() + sent, static_cast<int>(json_body.size() - sent), 0);
            if (r <= 0) break;
            sent += static_cast<size_t>(r);
        }
    }
}

} // namespace

std::filesystem::path StudioLiveServer::default_instances_dir() {
    if (const char* env_dir = std::getenv("SDF_LIVE_INSTANCES_DIR")) {
        if (env_dir[0] != '\0') return std::filesystem::path(env_dir);
    }
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    for (auto cur = cwd; !cur.empty(); cur = cur.parent_path()) {
        if (std::filesystem::exists(cur / ".work", ec) || std::filesystem::exists(cur / "engine" / "CMakeLists.txt", ec)) {
            return cur / ".work" / "live_instances";
        }
        if (cur == cur.parent_path()) break;
    }
    const std::filesystem::path fallback("M:/Neyrosety/Conept-Art-3D-Modeler/.work/live_instances");
    if (std::filesystem::exists(fallback.parent_path(), ec)) return fallback;
    return cwd / ".work" / "live_instances";
}

StudioLiveServer::~StudioLiveServer() {
    stop();
}

bool StudioLiveServer::start(StudioApp& app,
                             uint16_t preferred_port,
                             std::filesystem::path instances_dir) {
    stop();
    app_ = &app;
    instances_dir_ = instances_dir.empty() ? default_instances_dir() : std::move(instances_dir);

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return false;
    }
    wsa_init_.store(true, std::memory_order_release);

    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        stop();
        return false;
    }

    auto try_bind = [&](uint16_t port_num) -> bool {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        addr.sin_port = htons(port_num);
        return bind(ls, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0;
    };

    if (!try_bind(preferred_port) && (preferred_port == 0u || !try_bind(0u))) {
        closesocket(ls);
        stop();
        return false;
    }

    sockaddr_in actual{};
    int actual_len = sizeof(actual);
    if (getsockname(ls, reinterpret_cast<sockaddr*>(&actual), &actual_len) != 0 ||
        listen(ls, 8) != 0) {
        closesocket(ls);
        stop();
        return false;
    }

    bound_port_ = ntohs(actual.sin_port);
    listen_sock_ = static_cast<uintptr_t>(ls);
    token_ = make_random_hex_token();
    registry_file_ = instances_dir_ / ("studio_" + std::to_string(GetCurrentProcessId()) + ".json");
    last_registered_doc_ = app.current_doc_path().generic_string();
    write_registry_file();

    running_.store(true, std::memory_order_release);
    thread_ = std::jthread([this](std::stop_token) { accept_loop(); });
    return true;
}

void StudioLiveServer::stop() {
    running_.store(false, std::memory_order_release);
    if (listen_sock_ != ~uintptr_t(0)) {
        closesocket(static_cast<SOCKET>(listen_sock_));
        listen_sock_ = ~uintptr_t(0);
    }
    if (thread_.joinable()) {
        thread_.request_stop();
        thread_.join();
    }
    {
        std::lock_guard<std::mutex> lk(queue_mtx_);
        while (!queue_.empty()) {
            PendingTask* t = queue_.front();
            queue_.pop_front();
            t->done.set_value({503, R"({"ok":false,"error":"server_stopping"})"});
        }
    }
    if (!registry_file_.empty()) {
        std::error_code ec;
        std::filesystem::remove(registry_file_, ec);
        registry_file_.clear();
    }
    if (wsa_init_.exchange(false, std::memory_order_acq_rel)) {
        WSACleanup();
    }
    app_ = nullptr;
    bound_port_ = 0u;
}

void StudioLiveServer::write_registry_file() {
    if (!app_ || registry_file_.empty()) return;
    agent::JsonValue reg = agent::JsonValue::object();
    reg.set("pid", agent::JsonValue::integer(GetCurrentProcessId()));
    reg.set("port", agent::JsonValue::integer(bound_port_));
    reg.set("token", agent::JsonValue::string(token_));
    reg.set("doc_path", agent::JsonValue::string(app_->current_doc_path().generic_string()));
    reg.set("doc_name", agent::JsonValue::string(app_->loaded_doc_name()));
    reg.set("window_station", agent::JsonValue::string(query_window_station_name()));
    atomic_write_text_file(registry_file_, agent::dump_json(reg, true));
}

void StudioLiveServer::pump() {
    if (!app_ || !is_running()) return;

    const std::string cur_doc = app_->current_doc_path().generic_string();
    if (cur_doc != last_registered_doc_) {
        last_registered_doc_ = cur_doc;
        write_registry_file();
    }

    std::deque<PendingTask*> local;
    {
        std::lock_guard<std::mutex> lk(queue_mtx_);
        local.swap(queue_);
    }

    for (PendingTask* task : local) {
        if (!task) continue;
        if (task->kind == PendingTask::Kind::Status) {
            agent::JsonValue res = agent::JsonValue::object();
            res.set("ok", agent::JsonValue::boolean(true));
            res.set("pid", agent::JsonValue::integer(GetCurrentProcessId()));
            res.set("port", agent::JsonValue::integer(bound_port_));
            res.set("doc_path", agent::JsonValue::string(app_->current_doc_path().generic_string()));
            res.set("loaded_doc_name", agent::JsonValue::string(app_->loaded_doc_name()));
            res.set("dirty", agent::JsonValue::boolean(app_->is_dirty()));
            res.set("object_count", agent::JsonValue::integer(static_cast<int64_t>(app_->document().objects.size())));
            res.set("edit_count", agent::JsonValue::integer(static_cast<int64_t>(app_->compiled_scene().world_edits.size())));
            agent::JsonValue cam = agent::JsonValue::object();
            cam.set("target_yup", agent::JsonValue::vec3(app_->camera().target()));
            cam.set("yaw_rad", agent::JsonValue::number(app_->camera().yaw_rad()));
            cam.set("pitch_rad", agent::JsonValue::number(app_->camera().pitch_rad()));
            cam.set("distance_mm", agent::JsonValue::number(app_->camera().distance_mm()));
            cam.set("ortho", agent::JsonValue::boolean(app_->camera().is_ortho()));
            res.set("camera", std::move(cam));
            task->done.set_value({200, agent::dump_json(res)});
            continue;
        }

        agent::JsonValue req{};
        std::string jerr;
        if (!task->body_json.empty() && !agent::parse_json(task->body_json, req, &jerr)) {
            agent::JsonValue err = agent::JsonValue::object();
            err.set("ok", agent::JsonValue::boolean(false));
            err.set("error", agent::JsonValue::string("invalid_json: " + jerr));
            task->done.set_value({400, agent::dump_json(err)});
            continue;
        }
        if (task->body_json.empty()) req = agent::JsonValue::object();

        if (task->kind == PendingTask::Kind::Reload) {
            std::string path_str = req.str("path");
            if (path_str.empty()) path_str = app_->current_doc_path().generic_string();
            const bool preserve_cam = req.flag("preserve_camera", true);
            const bool preserve_sel = req.flag("preserve_selection", true);
            const bool force_dirty = req.flag("force_if_dirty", false);
            if (path_str.empty()) {
                agent::JsonValue err = agent::JsonValue::object();
                err.set("ok", agent::JsonValue::boolean(false));
                err.set("error", agent::JsonValue::string("missing_path"));
                task->done.set_value({400, agent::dump_json(err)});
                continue;
            }
            std::string rerr;
            bool dirty_conflict = false;
            const bool ok = app_->hot_reload_document_file(
                std::filesystem::path(path_str), preserve_cam, preserve_sel, force_dirty, &rerr, &dirty_conflict);
            if (!ok) {
                agent::JsonValue err = agent::JsonValue::object();
                err.set("ok", agent::JsonValue::boolean(false));
                err.set("dirty_conflict", agent::JsonValue::boolean(dirty_conflict));
                err.set("error", agent::JsonValue::string(rerr));
                task->done.set_value({dirty_conflict ? 409 : 422, agent::dump_json(err)});
                continue;
            }
            last_registered_doc_ = app_->current_doc_path().generic_string();
            write_registry_file();

            agent::JsonValue res = agent::JsonValue::object();
            res.set("ok", agent::JsonValue::boolean(true));
            res.set("doc_path", agent::JsonValue::string(app_->current_doc_path().generic_string()));
            res.set("loaded_doc_name", agent::JsonValue::string(app_->loaded_doc_name()));
            res.set("object_count", agent::JsonValue::integer(static_cast<int64_t>(app_->document().objects.size())));
            res.set("edit_count", agent::JsonValue::integer(static_cast<int64_t>(app_->compiled_scene().world_edits.size())));
            res.set("sync_ms", agent::JsonValue::number(app_->last_sync_ms()));
            res.set("status", agent::JsonValue::string(app_->last_status_message()));
            task->done.set_value({200, agent::dump_json(res)});
            continue;
        }

        if (task->kind == PendingTask::Kind::Focus) {
            std::array<float, 3> target{};
            if (const auto* tv = req.get("target_yup"); tv && tv->read_vec3(target)) {
                const float yaw = req.flt("yaw_rad", app_->camera().yaw_rad());
                const float pitch = req.flt("pitch_rad", app_->camera().pitch_rad());
                const float dist = req.flt("distance_mm", app_->camera().distance_mm());
                app_->camera().set_pose(target, yaw, pitch, dist);
            } else if (app_->compiled_scene().has_bounds) {
                app_->camera().focus_bounds(app_->compiled_scene().bounds_min, app_->compiled_scene().bounds_max);
            }
            if (const auto* ov = req.get("ortho"); ov && ov->is_bool()) {
                app_->camera().set_ortho(ov->as_bool());
            }
            app_->reset_render_accumulation();
            agent::JsonValue res = agent::JsonValue::object();
            res.set("ok", agent::JsonValue::boolean(true));
            res.set("target_yup", agent::JsonValue::vec3(app_->camera().target()));
            res.set("distance_mm", agent::JsonValue::number(app_->camera().distance_mm()));
            task->done.set_value({200, agent::dump_json(res)});
            continue;
        }
    }
}

std::pair<int, std::string> StudioLiveServer::execute_on_main(PendingTask::Kind kind, std::string body_json) {
    PendingTask task{};
    task.kind = kind;
    task.body_json = std::move(body_json);
    auto fut = task.done.get_future();
    {
        std::lock_guard<std::mutex> lk(queue_mtx_);
        if (!running_.load(std::memory_order_acquire)) {
            return {503, R"({"ok":false,"error":"server_stopped"})"};
        }
        queue_.push_back(&task);
    }
    if (fut.wait_for(std::chrono::seconds(6)) != std::future_status::ready) {
        std::lock_guard<std::mutex> lk(queue_mtx_);
        auto it = std::find(queue_.begin(), queue_.end(), &task);
        if (it != queue_.end()) {
            queue_.erase(it);
            return {504, R"({"ok":false,"error":"ui_thread_timeout"})"};
        }
    }
    return fut.get();
}

void StudioLiveServer::accept_loop() {
    SOCKET ls = static_cast<SOCKET>(listen_sock_);
    while (running_.load(std::memory_order_acquire)) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(ls, &rfds);
        timeval tv{0, 100000}; // 100 ms
        const int r = select(0, &rfds, nullptr, nullptr, &tv);
        if (r <= 0) continue;
        SOCKET cs = accept(ls, nullptr, nullptr);
        if (cs != INVALID_SOCKET) {
            handle_client(static_cast<uintptr_t>(cs));
            closesocket(cs);
        }
    }
}

void StudioLiveServer::handle_client(uintptr_t sock_handle) {
    SOCKET s = static_cast<SOCKET>(sock_handle);
    DWORD rcv_to = 3000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_to), sizeof(rcv_to));

    std::string raw;
    char buf[4096];
    size_t hdr_end = std::string::npos;
    size_t content_len = 0;
    while (raw.size() < 262144u) {
        const int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
        if (hdr_end == std::string::npos) {
            const size_t p = raw.find("\r\n\r\n");
            if (p != std::string::npos) {
                hdr_end = p + 4u;
                std::string hdrs = raw.substr(0, p);
                size_t line_start = 0;
                while (line_start < hdrs.size()) {
                    size_t line_end = hdrs.find("\r\n", line_start);
                    if (line_end == std::string::npos) line_end = hdrs.size();
                    const std::string line = hdrs.substr(line_start, line_end - line_start);
                    const size_t col = line.find(':');
                    if (col != std::string::npos) {
                        const std::string k = trim_http(line.substr(0, col));
                        if (iequals_ascii(k, "Content-Length")) {
                            content_len = static_cast<size_t>(std::strtoul(trim_http(line.substr(col + 1)).c_str(), nullptr, 10));
                        }
                    }
                    line_start = line_end + 2u;
                }
            }
        }
        if (hdr_end != std::string::npos && raw.size() >= hdr_end + content_len) {
            break;
        }
    }

    if (hdr_end == std::string::npos) {
        send_http_json(s, 400, R"({"ok":false,"error":"malformed_http"})");
        return;
    }

    const std::string hdrs = raw.substr(0, hdr_end - 4u);
    const std::string body = (raw.size() >= hdr_end + content_len) ? raw.substr(hdr_end, content_len) : raw.substr(hdr_end);
    const size_t first_nl = hdrs.find("\r\n");
    const std::string req_line = (first_nl == std::string::npos) ? hdrs : hdrs.substr(0, first_nl);
    const size_t sp1 = req_line.find(' ');
    const size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : req_line.find(' ', sp1 + 1);
    const std::string method = (sp1 == std::string::npos) ? "" : req_line.substr(0, sp1);
    std::string target = (sp1 == std::string::npos) ? "" : req_line.substr(sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
    const size_t qm = target.find('?');
    if (qm != std::string::npos) target.resize(qm);

    bool has_origin = false;
    std::string supplied_token;
    if (first_nl != std::string::npos) {
        size_t pos = first_nl + 2u;
        while (pos < hdrs.size()) {
            size_t le = hdrs.find("\r\n", pos);
            if (le == std::string::npos) le = hdrs.size();
            const std::string line = hdrs.substr(pos, le - pos);
            const size_t col = line.find(':');
            if (col != std::string::npos) {
                const std::string k = trim_http(line.substr(0, col));
                const std::string v = trim_http(line.substr(col + 1));
                if (iequals_ascii(k, "Origin")) has_origin = true;
                if (iequals_ascii(k, "X-SDF-Token")) supplied_token = v;
            }
            pos = le + 2u;
        }
    }

    if (has_origin) {
        send_http_json(s, 403, R"({"ok":false,"error":"origin_rejected"})");
        return;
    }

    if (method == "GET" && target == "/live/status") {
        const auto [code, json] = execute_on_main(PendingTask::Kind::Status, {});
        send_http_json(s, code, json);
        return;
    }

    if (method == "POST" && (target == "/live/reload" || target == "/live/focus")) {
        if (supplied_token != token_) {
            send_http_json(s, 401, R"({"ok":false,"error":"invalid_token"})");
            return;
        }
        const auto kind = (target == "/live/reload") ? PendingTask::Kind::Reload : PendingTask::Kind::Focus;
        const auto [code, json] = execute_on_main(kind, body);
        send_http_json(s, code, json);
        return;
    }

    send_http_json(s, 404, R"({"ok":false,"error":"not_found"})");
}

} // namespace sdf_studio
