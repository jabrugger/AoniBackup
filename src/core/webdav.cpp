#include "core/webdav.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cctype>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace aoni {

namespace {

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string url_decode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hex(s[i + 1]);
            int lo = hex(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string url_encode_segment(const std::string& seg) {
    static constexpr char HEX[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(seg.size() * 2);
    for (unsigned char c : seg) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(HEX[(c >> 4) & 0xF]);
            out.push_back(HEX[c & 0xF]);
        }
    }
    return out;
}

std::string xml_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string format_http_date(int64_t unix_sec) {
    static constexpr const char* DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static constexpr const char* MONS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    std::time_t tt = static_cast<std::time_t>(unix_sec > 0 ? unix_sec : 0);
    std::tm gmt{};
    gmtime_s(&gmt, &tt);
    std::ostringstream os;
    os << DAYS[std::clamp(gmt.tm_wday, 0, 6)] << ", "
       << std::setw(2) << std::setfill('0') << gmt.tm_mday << " "
       << MONS[std::clamp(gmt.tm_mon, 0, 11)] << " "
       << (gmt.tm_year + 1900) << " "
       << std::setw(2) << std::setfill('0') << gmt.tm_hour << ":"
       << std::setw(2) << std::setfill('0') << gmt.tm_min << ":"
       << std::setw(2) << std::setfill('0') << gmt.tm_sec << " GMT";
    return os.str();
}

std::string format_iso_date(int64_t unix_sec) {
    std::time_t tt = static_cast<std::time_t>(unix_sec > 0 ? unix_sec : 0);
    std::tm gmt{};
    gmtime_s(&gmt, &tt);
    std::ostringstream os;
    os << (gmt.tm_year + 1900) << "-"
       << std::setw(2) << std::setfill('0') << (gmt.tm_mon + 1) << "-"
       << std::setw(2) << std::setfill('0') << gmt.tm_mday << "T"
       << std::setw(2) << std::setfill('0') << gmt.tm_hour << ":"
       << std::setw(2) << std::setfill('0') << gmt.tm_min << ":"
       << std::setw(2) << std::setfill('0') << gmt.tm_sec << "Z";
    return os.str();
}

bool send_all(SOCKET sock, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = ::send(sock, data + sent, static_cast<int>(std::min<size_t>(len - sent, 1 << 20)), 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool send_str(SOCKET sock, const std::string& s) {
    return send_all(sock, s.data(), s.size());
}

struct HttpRequest {
    std::string method;
    std::string target;
    std::unordered_map<std::string, std::string> headers; // lowercase keys
};

bool read_http_request(SOCKET sock, HttpRequest& req) {
    std::string buf;
    buf.reserve(4096);
    char tmp[2048];
    size_t header_end = std::string::npos;

    while (header_end == std::string::npos) {
        int n = ::recv(sock, tmp, sizeof(tmp), 0);
        if (n <= 0) return false;
        buf.append(tmp, static_cast<size_t>(n));
        header_end = buf.find("\r\n\r\n");
        if (buf.size() > 65536) return false;
    }

    std::string head = buf.substr(0, header_end);
    std::istringstream iss(head);
    std::string req_line;
    if (!std::getline(iss, req_line)) return false;
    if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();

    std::istringstream rl(req_line);
    std::string version;
    if (!(rl >> req.method >> req.target >> version)) return false;

    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string k = to_lower_ascii(line.substr(0, colon));
            std::string v = line.substr(colon + 1);
            size_t first = v.find_first_not_of(" \t");
            if (first != std::string::npos) v = v.substr(first);
            else v.clear();
            req.headers[std::move(k)] = std::move(v);
        }
    }

    // Drain any request body (e.g., PROPFIND XML body) so keep-alive stays synchronized
    auto cl_it = req.headers.find("content-length");
    if (cl_it != req.headers.end()) {
        size_t content_len = 0;
        try { content_len = std::stoull(cl_it->second); } catch (...) {}
        if (content_len > 1024 * 1024) return false;
        size_t already = buf.size() - (header_end + 4);
        while (already < content_len) {
            size_t want = std::min<size_t>(sizeof(tmp), content_len - already);
            int n = ::recv(sock, tmp, static_cast<int>(want), 0);
            if (n <= 0) return false;
            already += static_cast<size_t>(n);
        }
    }
    return true;
}

std::string build_href(const std::string& base_prefix, const std::vector<std::string>& parts, bool is_dir) {
    std::string href = base_prefix;
    for (const auto& p : parts) {
        if (!href.empty() && href.back() != '/') href.push_back('/');
        href += url_encode_segment(p);
    }
    if (is_dir && (href.empty() || href.back() != '/')) href.push_back('/');
    return href;
}

} // namespace

WebDavMount::~WebDavMount() {
    stop();
}

std::string WebDavMount::unc_path() const {
    if (!is_running() || port_ == 0) return {};
    return "\\\\localhost@" + std::to_string(port_) + "\\aoni";
}

std::string WebDavMount::http_url() const {
    if (!is_running() || port_ == 0) return {};
    return "http://127.0.0.1:" + std::to_string(port_) + "/aoni/";
}

void WebDavMount::build_tree(const SnapshotFull& snap) {
    root_ = std::make_unique<VNode>();
    root_->name = "aoni";
    root_->is_dir = true;
    root_->mtime_unix = snap.summary.time_unix;

    auto get_or_create_dir = [&](VNode* parent, const std::string& seg, int64_t mtime_u) -> VNode* {
        std::string key = to_lower_ascii(seg);
        auto it = parent->children_lower.find(key);
        if (it != parent->children_lower.end()) return it->second;
        auto node = std::make_unique<VNode>();
        node->name = seg;
        node->is_dir = true;
        node->mtime_unix = mtime_u;
        VNode* ptr = node.get();
        parent->children_lower.emplace(std::move(key), ptr);
        parent->children.push_back(std::move(node));
        return ptr;
    };

    for (const auto& e : snap.entries) {
        if (e.path.empty()) continue;
        std::vector<std::string> segs;
        std::string cur;
        for (char c : e.path) {
            if (c == '/' || c == '\\') {
                if (!cur.empty()) { segs.push_back(cur); cur.clear(); }
            } else {
                cur.push_back(c);
            }
        }
        if (!cur.empty()) segs.push_back(cur);
        if (segs.empty()) continue;

        int64_t mtime_u = (e.mtime_ns > 0) ? (e.mtime_ns / 1000000000LL) : snap.summary.time_unix;
        VNode* parent = root_.get();
        for (size_t i = 0; i + 1 < segs.size(); ++i) {
            parent = get_or_create_dir(parent, segs[i], snap.summary.time_unix);
        }

        const std::string& leaf = segs.back();
        if (e.is_dir) {
            VNode* d = get_or_create_dir(parent, leaf, mtime_u);
            d->mtime_unix = mtime_u;
        } else {
            std::string key = to_lower_ascii(leaf);
            auto it = parent->children_lower.find(key);
            if (it == parent->children_lower.end()) {
                auto node = std::make_unique<VNode>();
                node->name = leaf;
                node->snapshot_path = e.path;
                node->is_dir = false;
                node->size = e.size;
                node->mtime_unix = mtime_u;
                VNode* ptr = node.get();
                parent->children_lower.emplace(std::move(key), ptr);
                parent->children.push_back(std::move(node));
            }
        }
    }

    // Sort children (directories first, then alphabetical) recursively
    auto sort_rec = [](auto&& self, VNode* n) -> void {
        std::sort(n->children.begin(), n->children.end(), [](const auto& a, const auto& b) {
            if (a->is_dir != b->is_dir) return a->is_dir > b->is_dir;
            return to_lower_ascii(a->name) < to_lower_ascii(b->name);
        });
        for (auto& ch : n->children) {
            if (ch->is_dir) self(self, ch.get());
        }
    };
    sort_rec(sort_rec, root_.get());
}

const WebDavMount::VNode* WebDavMount::resolve_path(const std::string& rel_utf8) const {
    if (!root_) return nullptr;
    const VNode* cur = root_.get();
    std::string seg;
    auto step = [&]() -> bool {
        if (seg.empty()) return true;
        auto it = cur->children_lower.find(to_lower_ascii(seg));
        if (it == cur->children_lower.end()) return false;
        cur = it->second;
        seg.clear();
        return true;
    };
    for (char c : rel_utf8) {
        if (c == '/' || c == '\\') {
            if (!step()) return nullptr;
        } else {
            seg.push_back(c);
        }
    }
    if (!step()) return nullptr;
    return cur;
}

void WebDavMount::start(std::shared_ptr<AoniRepo> repo, const std::string& snapshot_id, uint16_t preferred_port) {
    stop();
    if (!repo) throw std::runtime_error("WebDavMount: repository is null");

    auto snap = repo->load_snapshot(snapshot_id);
    repo_ = std::move(repo);
    snapshot_id_ = snapshot_id;
    build_tree(snap);

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        throw std::runtime_error("WebDavMount: WSAStartup failed");
    }
    wsa_started_ = true;

    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        stop();
        throw std::runtime_error("WebDavMount: socket() failed");
    }

    int opt = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1 only (strictly local!)
    addr.sin_port = htons(preferred_port);

    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::closesocket(s);
        stop();
        throw std::runtime_error("WebDavMount: bind(127.0.0.1) failed");
    }

    if (::listen(s, SOMAXCONN) != 0) {
        ::closesocket(s);
        stop();
        throw std::runtime_error("WebDavMount: listen() failed");
    }

    int namelen = sizeof(addr);
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&addr), &namelen) != 0) {
        ::closesocket(s);
        stop();
        throw std::runtime_error("WebDavMount: getsockname() failed");
    }

    listen_sock_ = static_cast<uintptr_t>(s);
    port_ = ntohs(addr.sin_port);
    running_.store(true, std::memory_order_release);
    accept_thread_ = std::thread(&WebDavMount::accept_loop, this);
}

void WebDavMount::stop() noexcept {
    running_.store(false, std::memory_order_release);
    if (listen_sock_ != static_cast<uintptr_t>(INVALID_SOCKET)) {
        ::closesocket(static_cast<SOCKET>(listen_sock_));
        listen_sock_ = static_cast<uintptr_t>(INVALID_SOCKET);
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    port_ = 0;
    root_.reset();
    repo_.reset();
    snapshot_id_.clear();
    if (wsa_started_) {
        WSACleanup();
        wsa_started_ = false;
    }
}

void WebDavMount::accept_loop() {
    while (running_.load(std::memory_order_relaxed)) {
        SOCKET ls = static_cast<SOCKET>(listen_sock_);
        if (ls == INVALID_SOCKET) break;
        sockaddr_in client_addr{};
        int len = sizeof(client_addr);
        SOCKET cs = ::accept(ls, reinterpret_cast<sockaddr*>(&client_addr), &len);
        if (cs == INVALID_SOCKET) {
            if (!running_.load(std::memory_order_relaxed)) break;
            continue;
        }
        std::thread([this, cs]() { handle_client(static_cast<uintptr_t>(cs)); }).detach();
    }
}

void WebDavMount::handle_client(uintptr_t client_sock_raw) {
    SOCKET sock = static_cast<SOCKET>(client_sock_raw);
    DWORD timeout_ms = 10000;
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    ::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

    while (running_.load(std::memory_order_relaxed)) {
        HttpRequest req;
        if (!read_http_request(sock, req)) break;

        bool keep_alive = true;
        auto conn_it = req.headers.find("connection");
        if (conn_it != req.headers.end() && to_lower_ascii(conn_it->second) == "close") {
            keep_alive = false;
        }
        const std::string conn_hdr = keep_alive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";

        // Strip query string and decode path
        std::string raw_target = req.target;
        size_t qpos = raw_target.find('?');
        if (qpos != std::string::npos) raw_target = raw_target.substr(0, qpos);
        std::string decoded = url_decode(raw_target);

        // Support both `/aoni/...` and `/` (Windows WebClient probes `/` first!)
        std::string base_prefix = "/aoni";
        std::string rel;
        if (decoded == "/" || decoded.empty()) {
            base_prefix = "";
            rel = "";
        } else if (decoded == "/aoni" || decoded == "/aoni/") {
            base_prefix = "/aoni";
            rel = "";
        } else if (decoded.size() > 6 && to_lower_ascii(decoded.substr(0, 6)) == "/aoni/") {
            base_prefix = "/aoni";
            rel = decoded.substr(6);
        } else {
            // Also allow direct path under `/` if requested
            base_prefix = "";
            rel = (!decoded.empty() && decoded[0] == '/') ? decoded.substr(1) : decoded;
        }
        while (!rel.empty() && rel.back() == '/') rel.pop_back();

        if (req.method == "OPTIONS") {
            std::string resp =
                "HTTP/1.1 200 OK\r\n"
                "DAV: 1\r\n"
                "MS-Author-Via: DAV\r\n"
                "Allow: OPTIONS, PROPFIND, GET, HEAD\r\n"
                "Content-Length: 0\r\n" +
                conn_hdr + "\r\n";
            if (!send_str(sock, resp)) break;
        } else if (req.method == "PROPFIND") {
            // Special case: Windows WebClient asks PROPFIND on `/` to discover `/aoni`
            const VNode* node = resolve_path(rel);
            if (!node) {
                std::string resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n" + conn_hdr + "\r\n";
                if (!send_str(sock, resp)) break;
            } else {
                int depth = 1;
                auto dit = req.headers.find("depth");
                if (dit != req.headers.end() && dit->second == "0") depth = 0;

                // Split `rel` into path segments for href building
                std::vector<std::string> parts;
                std::string seg;
                for (char c : rel) {
                    if (c == '/') { if (!seg.empty()) { parts.push_back(seg); seg.clear(); } }
                    else seg.push_back(c);
                }
                if (!seg.empty()) parts.push_back(seg);

                std::ostringstream xml;
                xml << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                    << "<D:multistatus xmlns:D=\"DAV:\">\n";

                auto emit_node = [&](const VNode* n, const std::vector<std::string>& p) {
                    std::string href = build_href(base_prefix.empty() ? "" : base_prefix, p, n->is_dir);
                    if (href.empty() || href[0] != '/') href = "/" + href;
                    xml << "  <D:response>\n"
                        << "    <D:href>" << xml_escape(href) << "</D:href>\n"
                        << "    <D:propstat>\n"
                        << "      <D:prop>\n"
                        << "        <D:displayname>" << xml_escape(n->name) << "</D:displayname>\n"
                        << "        <D:creationdate>" << format_iso_date(n->mtime_unix) << "</D:creationdate>\n"
                        << "        <D:getlastmodified>" << format_http_date(n->mtime_unix) << "</D:getlastmodified>\n";
                    if (n->is_dir) {
                        xml << "        <D:resourcetype><D:collection/></D:resourcetype>\n";
                    } else {
                        xml << "        <D:resourcetype/>\n"
                            << "        <D:getcontentlength>" << n->size << "</D:getcontentlength>\n"
                            << "        <D:getcontenttype>application/octet-stream</D:getcontenttype>\n"
                            << "        <D:getetag>\"" << std::hex << n->size << "-" << n->mtime_unix << std::dec << "\"</D:getetag>\n";
                    }
                    xml << "      </D:prop>\n"
                        << "      <D:status>HTTP/1.1 200 OK</D:status>\n"
                        << "    </D:propstat>\n"
                        << "  </D:response>\n";
                };

                emit_node(node, parts);
                if (depth > 0 && node->is_dir) {
                    for (const auto& ch : node->children) {
                        auto cp = parts;
                        cp.push_back(ch->name);
                        emit_node(ch.get(), cp);
                    }
                }
                xml << "</D:multistatus>\n";
                std::string body = xml.str();

                std::ostringstream hdr;
                hdr << "HTTP/1.1 207 Multi-Status\r\n"
                    << "Content-Type: application/xml; charset=\"utf-8\"\r\n"
                    << "Content-Length: " << body.size() << "\r\n"
                    << conn_hdr << "\r\n";
                if (!send_str(sock, hdr.str()) || !send_str(sock, body)) break;
            }
        } else if (req.method == "GET" || req.method == "HEAD") {
            const VNode* node = resolve_path(rel);
            if (!node || node->is_dir) {
                std::string resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n" + conn_hdr + "\r\n";
                if (!send_str(sock, resp)) break;
            } else {
                uint64_t total = node->size;
                uint64_t start = 0;
                uint64_t end = (total > 0) ? (total - 1) : 0;
                bool is_range = false;

                auto rit = req.headers.find("range");
                if (rit != req.headers.end() && rit->second.rfind("bytes=", 0) == 0 && total > 0) {
                    std::string spec = rit->second.substr(6);
                    size_t dash = spec.find('-');
                    if (dash != std::string::npos) {
                        std::string s1 = spec.substr(0, dash);
                        std::string s2 = spec.substr(dash + 1);
                        try {
                            if (!s1.empty()) {
                                start = std::stoull(s1);
                                end = s2.empty() ? (total - 1) : std::min<uint64_t>(total - 1, std::stoull(s2));
                                is_range = (start <= end && start < total);
                            } else if (!s2.empty()) {
                                uint64_t suffix = std::stoull(s2);
                                start = (suffix >= total) ? 0 : (total - suffix);
                                end = total - 1;
                                is_range = true;
                            }
                        } catch (...) {
                            is_range = false;
                        }
                    }
                }

                uint64_t send_len = (total == 0) ? 0 : (end - start + 1);
                std::ostringstream hdr;
                hdr << (is_range ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n")
                    << "Content-Type: application/octet-stream\r\n"
                    << "Accept-Ranges: bytes\r\n"
                    << "Last-Modified: " << format_http_date(node->mtime_unix) << "\r\n"
                    << "Content-Length: " << send_len << "\r\n";
                if (is_range) {
                    hdr << "Content-Range: bytes " << start << "-" << end << "/" << total << "\r\n";
                }
                hdr << conn_hdr << "\r\n";
                if (!send_str(sock, hdr.str())) break;

                if (req.method == "GET" && send_len > 0) {
                    uint64_t pos = start;
                    uint64_t remaining = send_len;
                    bool ok = true;
                    while (remaining > 0 && running_.load(std::memory_order_relaxed)) {
                        size_t slice = static_cast<size_t>(std::min<uint64_t>(remaining, 2 * 1024 * 1024));
                        try {
                            auto [bytes, tot, ms] = repo_->read_file_bytes(snapshot_id_, node->snapshot_path, pos, slice);
                            (void)tot; (void)ms;
                            if (bytes.empty()) { ok = false; break; }
                            if (!send_all(sock, reinterpret_cast<const char*>(bytes.data()), bytes.size())) {
                                ok = false;
                                break;
                            }
                            pos += bytes.size();
                            remaining -= bytes.size();
                        } catch (...) {
                            ok = false;
                            break;
                        }
                    }
                    if (!ok) break;
                }
            }
        } else {
            // Strictly read-only: reject PUT, DELETE, MKCOL, MOVE, COPY, LOCK, PROPPATCH, etc.
            std::string resp =
                "HTTP/1.1 403 Forbidden\r\n"
                "Allow: OPTIONS, PROPFIND, GET, HEAD\r\n"
                "Content-Length: 0\r\n" +
                conn_hdr + "\r\n";
            if (!send_str(sock, resp)) break;
        }

        if (!keep_alive) break;
    }

    ::closesocket(sock);
}

} // namespace aoni
