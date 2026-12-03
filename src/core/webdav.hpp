#pragma once

#include "core/repo.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace aoni {

/// Lightweight, 100% read-only local WebDAV (RFC 4918) server bound to 127.0.0.1
/// that exposes an encrypted AoniRepo snapshot directly to Windows Explorer
/// as `\\localhost@<port>\aoni` with zero kernel drivers and zero full extraction.
class WebDavMount {
public:
    WebDavMount() = default;
    ~WebDavMount();

    WebDavMount(const WebDavMount&) = delete;
    WebDavMount& operator=(const WebDavMount&) = delete;

    /// Mount `snapshot_id` from `repo` on 127.0.0.1 (port 0 = OS-assigned ephemeral port).
    /// Throws std::runtime_error on failure.
    void start(std::shared_ptr<AoniRepo> repo, const std::string& snapshot_id, uint16_t preferred_port = 0);

    /// Cleanly stop the server and close the listening socket.
    void stop() noexcept;

    bool is_running() const { return running_.load(std::memory_order_relaxed); }
    uint16_t port() const { return port_; }
    const std::string& snapshot_id() const { return snapshot_id_; }

    /// Windows Explorer UNC path via built-in WebClient mini-redirector: `\\localhost@<port>\aoni`
    std::string unc_path() const;

    /// Direct HTTP URL: `http://127.0.0.1:<port>/aoni/`
    std::string http_url() const;

private:
    struct VNode {
        std::string name;
        std::string snapshot_path; // exact FileEntry::path for files
        bool is_dir = false;
        uint64_t size = 0;
        int64_t mtime_unix = 0;
        std::vector<std::unique_ptr<VNode>> children;
        std::unordered_map<std::string, VNode*> children_lower;
    };

    std::shared_ptr<AoniRepo> repo_;
    std::string snapshot_id_;
    std::unique_ptr<VNode> root_;

    std::atomic<bool> running_{false};
    uint16_t port_ = 0;
    uintptr_t listen_sock_ = ~uintptr_t(0); // INVALID_SOCKET without leaking <winsock2.h>
    bool wsa_started_ = false;
    std::thread accept_thread_;

    void build_tree(const SnapshotFull& snap);
    const VNode* resolve_path(const std::string& rel_utf8) const;
    void accept_loop();
    void handle_client(uintptr_t client_sock);
};

} // namespace aoni
