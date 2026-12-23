#include "core/repo.hpp"
#include "core/chunker.hpp"
#include "core/vss.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <mutex>
#include <random>
#include <set>
#include <stdexcept>
#include <thread>
#include <unordered_set>

namespace aoni {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t PBKDF2_ITERATIONS = 100000;
constexpr size_t MAX_PACK_BYTES = 32 * 1024 * 1024; // 32 MiB packs
constexpr const char* VERIFIER_PLAINTEXT = "AoniRepo-v1-KeyCheck";

void write_bytes_atomic(const fs::path& target, const uint8_t* data, size_t len) {
    fs::create_directories(target.parent_path());
    fs::path tmp = target;
    tmp += L".tmp-" + utf8_to_wide(generate_uuid_v4().substr(0, 8));

    {
        std::ofstream os(tmp, std::ios::binary | std::ios::trunc);
        if (!os) throw std::runtime_error("Failed to create temp file: " + wide_to_utf8(tmp.wstring()));
        if (len > 0) {
            os.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
            if (!os) throw std::runtime_error("Failed to write temp file: " + wide_to_utf8(tmp.wstring()));
        }
        os.flush();
    }

    if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD err = GetLastError();
        std::error_code ec;
        fs::remove(tmp, ec);
        throw std::runtime_error("Atomic rename failed (Win32 error " + std::to_string(err) + ")");
    }
}

std::vector<uint8_t> read_all_bytes(const fs::path& p) {
    std::ifstream is(p, std::ios::binary | std::ios::ate);
    if (!is) throw std::runtime_error("Failed to open file: " + wide_to_utf8(p.wstring()));
    auto sz = is.tellg();
    if (sz < 0) return {};
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    is.seekg(0, std::ios::beg);
    if (!buf.empty()) {
        is.read(reinterpret_cast<char*>(buf.data()), sz);
    }
    return buf;
}

std::string get_hostname_utf8() {
    wchar_t buf[256]{};
    DWORD len = 256;
    if (GetComputerNameW(buf, &len)) {
        return wide_to_utf8(std::wstring(buf, len));
    }
    return "windows";
}

// Convert a Windows path like `C:\Clarion11\bin\a.exe` or `\\srv\share\f` into a clean
// portable snapshot path like `C/Clarion11/bin/a.exe` or `UNC/srv/share/f`.
std::string normalize_snapshot_path(const fs::path& p) {
    std::string s = wide_to_utf8(p.wstring());
    std::replace(s.begin(), s.end(), '\\', '/');
    if (s.rfind("//", 0) == 0) {
        s = "UNC/" + s.substr(2);
    } else if (s.size() >= 2 && s[1] == ':') {
        s = std::string(1, s[0]) + s.substr(2);
    }
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    return s;
}

int64_t file_mtime_ns(const fs::directory_entry& entry) {
    std::error_code ec;
    auto ft = entry.last_write_time(ec);
    if (ec) return 0;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(ft.time_since_epoch()).count();
}

bool wildcard_match_ci(const std::string& pattern, const std::string& text) {
    size_t pi = 0, ti = 0, star = std::string::npos, match = 0;
    auto lower = [](char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    };
    while (ti < text.size()) {
        if (pi < pattern.size() && (pattern[pi] == '?' || lower(pattern[pi]) == lower(text[ti]))) {
            ++pi;
            ++ti;
        } else if (pi < pattern.size() && pattern[pi] == '*') {
            star = pi++;
            match = ti;
        } else if (star != std::string::npos) {
            pi = star + 1;
            ti = ++match;
        } else {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == '*') ++pi;
    return pi == pattern.size();
}

bool is_excluded(const std::string& full_path_norm, const std::string& filename, const std::vector<std::string>& excludes) {
    for (const auto& raw : excludes) {
        if (raw.empty()) continue;
        std::string pat = raw;
        std::replace(pat.begin(), pat.end(), '\\', '/');
        if (pat.find('/') == std::string::npos) {
            if (wildcard_match_ci(pat, filename)) return true;
        } else {
            if (wildcard_match_ci(pat, full_path_norm) || wildcard_match_ci("*" + pat + "*", full_path_norm)) {
                return true;
            }
        }
    }
    return false;
}

struct PackBuilder {
    std::string pack_id;
    std::vector<uint8_t> data;
    std::vector<std::pair<std::string, ChunkLoc>> entries;
    std::unordered_set<std::string> pending_hashes;

    PackBuilder() : pack_id(generate_uuid_v4()) {
        data.reserve(MAX_PACK_BYTES);
    }

    bool empty() const { return entries.empty(); }
};

} // namespace

std::vector<std::string> default_windows_exclude_presets() {
    return {
        "$RECYCLE.BIN",
        "System Volume Information",
        "pagefile.sys",
        "hiberfil.sys",
        "swapfile.sys",
        "*.tmp",
        "*.temp",
        "Thumbs.db",
        "desktop.ini",
        "*/Temp/*",
        "*/Cache/*",
    };
}

static std::vector<std::string> load_aoniignore_file(const fs::path& dir_path) {
    std::vector<std::string> out;
    fs::path p = dir_path / L".aoniignore";
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return out;
    std::ifstream is(p, std::ios::binary);
    if (!is) return out;
    std::string line;
    while (std::getline(is, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t a = 0;
        while (a < line.size() && static_cast<unsigned char>(line[a]) <= ' ') ++a;
        size_t b = line.size();
        while (b > a && static_cast<unsigned char>(line[b - 1]) <= ' ') --b;
        if (b <= a) continue;
        std::string trimmed = line.substr(a, b - a);
        if (trimmed.front() == '#') continue;
        out.push_back(std::move(trimmed));
    }
    return out;
}

fs::path AoniRepo::pack_file_path(const std::string& pack_id) const {
    std::string sub = pack_id.size() >= 2 ? pack_id.substr(0, 2) : "00";
    return fs::path(utf8_to_wide(repo_path_)) / L"packs" / utf8_to_wide(sub) / utf8_to_wide(pack_id + ".apack");
}

std::vector<uint8_t> AoniRepo::read_encrypted_file(const fs::path& p, const std::string& aad) const {
    auto blob = read_all_bytes(p);
    return aes_gcm_decrypt(key_, blob.data(), blob.size(), aad);
}

void AoniRepo::write_encrypted_file_atomic(
    const fs::path& p,
    const uint8_t* data,
    size_t len,
    const std::string& aad) const {
    auto enc = aes_gcm_encrypt(key_, data, len, aad);
    write_bytes_atomic(p, enc.data(), enc.size());
}

void AoniRepo::init(const std::string& repo_path, const std::string& password, int zstd_level) {
    fs::path root(utf8_to_wide(repo_path));
    if (fs::exists(root / L"config.json")) {
        throw std::runtime_error("Repository already initialized at: " + repo_path);
    }

    fs::create_directories(root / L"packs");
    fs::create_directories(root / L"index");
    fs::create_directories(root / L"snapshots");
    fs::create_directories(root / L"locks");

    std::string repo_id = generate_uuid_v4();
    auto salt = random_bytes(32);
    Key256 key = pbkdf2_sha256(password, salt, PBKDF2_ITERATIONS);

    auto verifier = aes_gcm_encrypt(
        key,
        reinterpret_cast<const uint8_t*>(VERIFIER_PLAINTEXT),
        std::strlen(VERIFIER_PLAINTEXT),
        "config:" + repo_id);

    nlohmann::json cfg = {
        {"format_version", 1},
        {"repo_id", repo_id},
        {"kdf", "pbkdf2-sha256"},
        {"iterations", PBKDF2_ITERATIONS},
        {"salt_hex", bytes_to_hex(salt.data(), salt.size())},
        {"zstd_level", std::clamp(zstd_level, 1, 22)},
        {"append_only", false},
        {"verifier_hex", bytes_to_hex(verifier.data(), verifier.size())},
        {"created_at", now_utc_iso()},
    };

    std::string dump = cfg.dump(2);
    write_bytes_atomic(root / L"config.json", reinterpret_cast<const uint8_t*>(dump.data()), dump.size());
}

std::unique_ptr<AoniRepo> AoniRepo::open(const std::string& repo_path, const std::string& password) {
    fs::path root(utf8_to_wide(repo_path));
    fs::path cfg_path = root / L"config.json";
    if (!fs::is_regular_file(cfg_path)) {
        throw std::runtime_error("Not a valid AoniRepo (missing config.json): " + repo_path);
    }

    auto raw = read_all_bytes(cfg_path);
    auto cfg = nlohmann::json::parse(raw.begin(), raw.end());

    int version = cfg.value("format_version", 0);
    if (version != 1) {
        throw std::runtime_error("Unsupported repository format_version: " + std::to_string(version));
    }

    auto repo = std::make_unique<AoniRepo>();
    repo->repo_path_ = repo_path;
    repo->repo_id_ = cfg.at("repo_id").get<std::string>();
    repo->zstd_level_ = cfg.value("zstd_level", 3);
    repo->append_only_ = cfg.value("append_only", false);

    auto salt = hex_to_bytes(cfg.at("salt_hex").get<std::string>());
    uint32_t iters = cfg.value("iterations", PBKDF2_ITERATIONS);
    repo->key_ = pbkdf2_sha256(password, salt, iters);

    auto verifier_blob = hex_to_bytes(cfg.at("verifier_hex").get<std::string>());
    auto plain = aes_gcm_decrypt(repo->key_, verifier_blob.data(), verifier_blob.size(), "config:" + repo->repo_id_);
    if (std::string(plain.begin(), plain.end()) != VERIFIER_PLAINTEXT) {
        throw std::runtime_error("Invalid repository password / Recovery Key");
    }

    repo->reload_index();
    return repo;
}

void AoniRepo::set_append_only(bool enabled) {
    fs::path cfg_path = fs::path(utf8_to_wide(repo_path_)) / L"config.json";
    auto raw = read_all_bytes(cfg_path);
    auto cfg = nlohmann::json::parse(raw.begin(), raw.end());
    cfg["append_only"] = enabled;
    std::string dump = cfg.dump(2);
    write_bytes_atomic(cfg_path, reinterpret_cast<const uint8_t*>(dump.data()), dump.size());
    append_only_ = enabled;
}

std::vector<RepoLockInfo> AoniRepo::list_active_locks(int64_t stale_ttl_secs) const {
    std::vector<RepoLockInfo> out;
    fs::path lock_dir = fs::path(utf8_to_wide(repo_path_)) / L"locks";
    std::error_code ec;
    if (!fs::exists(lock_dir, ec)) return out;

    const int64_t now = now_unix_secs();
    for (const auto& entry : fs::directory_iterator(lock_dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (entry.path().extension() != L".alock") continue;
        try {
            auto raw = read_all_bytes(entry.path());
            auto j = nlohmann::json::parse(raw.begin(), raw.end());
            RepoLockInfo li;
            li.id = j.value("id", wide_to_utf8(entry.path().stem().wstring()));
            li.exclusive = j.value("exclusive", false);
            li.hostname = j.value("hostname", "");
            li.pid = j.value("pid", uint32_t{0});
            li.created_unix = j.value("created_unix", int64_t{0});
            if (stale_ttl_secs > 0 && li.created_unix > 0 && (now - li.created_unix) > stale_ttl_secs) {
                std::error_code rm_ec;
                fs::remove(entry.path(), rm_ec);
                continue;
            }
            out.push_back(std::move(li));
        } catch (...) {
            // Ignore unreadable/half-written lock files cleanly.
        }
    }
    return out;
}

RepoLockGuard AoniRepo::acquire_lock(bool exclusive, int64_t stale_ttl_secs) const {
    fs::path lock_dir = fs::path(utf8_to_wide(repo_path_)) / L"locks";
    fs::create_directories(lock_dir);

    auto existing = list_active_locks(stale_ttl_secs);
    for (const auto& li : existing) {
        if (exclusive) {
            throw std::runtime_error(
                "Repository is locked by another operation (" +
                std::string(li.exclusive ? "exclusive" : "shared") +
                " lock on " + li.hostname + ")");
        }
        if (li.exclusive) {
            throw std::runtime_error(
                "Repository is exclusively locked for maintenance on " + li.hostname);
        }
    }

    std::string lid = generate_uuid_v4();
    fs::path lock_file = lock_dir / utf8_to_wide(lid + ".alock");
    nlohmann::json doc = {
        {"id", lid},
        {"exclusive", exclusive},
        {"hostname", get_hostname_utf8()},
        {"pid", static_cast<uint32_t>(GetCurrentProcessId())},
        {"created_unix", now_unix_secs()},
    };
    std::string dump = doc.dump();
    write_bytes_atomic(lock_file, reinterpret_cast<const uint8_t*>(dump.data()), dump.size());

    // Double-check after write to resolve concurrent exclusive-lock races.
    auto check_locks = list_active_locks(stale_ttl_secs);
    for (const auto& li : check_locks) {
        if (li.id == lid) continue;
        if (exclusive || li.exclusive) {
            std::error_code ec;
            fs::remove(lock_file, ec);
            throw std::runtime_error(
                "Repository lock contention detected with " + li.hostname);
        }
    }

    return RepoLockGuard(lock_file);
}

void AoniRepo::reload_index() {
    index_.clear();
    fs::path idx_dir = fs::path(utf8_to_wide(repo_path_)) / L"index";
    if (!fs::exists(idx_dir)) return;

    for (const auto& entry : fs::directory_iterator(idx_dir)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != L".aidx") continue;
        std::string pack_id = wide_to_utf8(entry.path().stem().wstring());
        auto plain = read_encrypted_file(entry.path(), "index:" + pack_id);
        auto j = nlohmann::json::parse(plain.begin(), plain.end());
        for (const auto& item : j.at("chunks")) {
            ChunkLoc loc;
            loc.pack_id = pack_id;
            loc.offset = item.at("o").get<uint64_t>();
            loc.packed_len = item.at("p").get<uint32_t>();
            loc.raw_len = item.at("r").get<uint32_t>();
            loc.compressed = item.at("c").get<bool>();
            index_.emplace(item.at("h").get<std::string>(), std::move(loc));
        }
    }
}

std::vector<uint8_t> AoniRepo::read_chunk_raw(const std::string& chunk_hash) const {
    auto it = index_.find(chunk_hash);
    if (it == index_.end()) {
        throw std::runtime_error("Missing chunk in index: " + chunk_hash);
    }
    const ChunkLoc& loc = it->second;
    fs::path ppath = pack_file_path(loc.pack_id);

    std::ifstream is(ppath, std::ios::binary);
    if (!is) throw std::runtime_error("Missing pack file: " + loc.pack_id);
    is.seekg(static_cast<std::streamoff>(loc.offset), std::ios::beg);
    std::vector<uint8_t> enc(loc.packed_len);
    is.read(reinterpret_cast<char*>(enc.data()), static_cast<std::streamsize>(loc.packed_len));
    if (!is) throw std::runtime_error("Truncated read in pack: " + loc.pack_id);

    auto payload = aes_gcm_decrypt(key_, enc.data(), enc.size(), "chunk:" + chunk_hash);
    if (loc.compressed) {
        return zstd_decompress_exact(payload.data(), payload.size(), loc.raw_len);
    }
    return payload;
}

BackupReport AoniRepo::backup(
    const std::vector<std::string>& sources,
    const std::vector<std::string>& excludes,
    const std::vector<std::string>& tags,
    const std::string& task_id,
    const std::string& task_name,
    bool follow_symlinks,
    const ProgressCallback& on_progress,
    std::atomic<bool>* cancel_flag,
    const std::string& destination_name,
    const VssSnapshotSet* vss) {
    auto start_tp = std::chrono::steady_clock::now();
    auto repo_lock = acquire_lock(false);
    auto is_cancelled = [&]() { return cancel_flag && cancel_flag->load(std::memory_order_relaxed); };
    const bool use_vss_map = (vss != nullptr && vss->active());

    // Load parent snapshot for fast metadata-based incremental skip (same path + size + mtime_ns)
    std::unordered_map<std::string, FileEntry> parent_map;
    if (!task_id.empty()) {
        auto existing = list_snapshots(task_id);
        if (!existing.empty()) {
            try {
                auto parent = load_snapshot(existing.front().id);
                parent_map.reserve(parent.entries.size());
                for (auto& e : parent.entries) {
                    if (!e.is_dir) {
                        parent_map.emplace(e.path, std::move(e));
                    }
                }
            } catch (...) {
                // Fall back to full scan safely.
            }
        }
    }

    struct WorkItem {
        fs::path full_path;
        std::string norm_path;
        uint64_t size = 0;
        int64_t mtime_ns = 0;
        bool is_changed = false;
    };

    BackupReport report;
    std::vector<FileEntry> entries;
    std::vector<WorkItem> work_queue;

    // ---- Stage 1: Fast directory scan + metadata skip (0 disk reads for unmodified files) ----
    auto dir_opts = fs::directory_options::skip_permission_denied;
    if (follow_symlinks) dir_opts |= fs::directory_options::follow_directory_symlink;

    auto classify_file = [&](const fs::path& read_path, const fs::path& logical_path, const fs::directory_entry& dentry,
                             const std::vector<std::string>& extra_excludes) {
        std::string norm = normalize_snapshot_path(logical_path);
        std::string fname = wide_to_utf8(logical_path.filename().wstring());
        if (is_excluded(norm, fname, excludes) || is_excluded(norm, fname, extra_excludes)) return;

        std::error_code ec;
        uint64_t fsize = dentry.file_size(ec);
        if (ec) return;
        int64_t mtime = file_mtime_ns(dentry);

        report.total_files_processed++;
        report.total_bytes_processed += fsize;

        auto pit = parent_map.find(norm);
        if (pit != parent_map.end() && pit->second.size == fsize && pit->second.mtime_ns == mtime) {
            bool all_present = true;
            for (const auto& ch : pit->second.chunks) {
                if (index_.find(ch) == index_.end()) {
                    all_present = false;
                    break;
                }
            }
            if (all_present) {
                report.files_unmodified++;
                entries.push_back(pit->second);
                return;
            }
        }

        WorkItem wi;
        wi.full_path = read_path;
        wi.norm_path = std::move(norm);
        wi.size = fsize;
        wi.mtime_ns = mtime;
        wi.is_changed = (pit != parent_map.end());
        if (wi.is_changed) report.files_changed++;
        else report.files_new++;
        work_queue.push_back(std::move(wi));
    };

    std::function<void(const fs::path&, const std::vector<std::string>&)> scan_dir =
        [&](const fs::path& read_dir, const std::vector<std::string>& inherited_ignores) {
            std::vector<std::string> active_ignores = inherited_ignores;
            auto local_ignores = load_aoniignore_file(read_dir);
            if (!local_ignores.empty()) {
                active_ignores.insert(active_ignores.end(), local_ignores.begin(), local_ignores.end());
            }

            std::error_code ec;
            for (fs::directory_iterator it(read_dir, dir_opts, ec), end; !ec && it != end; it.increment(ec)) {
                if (is_cancelled()) throw BackupCancelledError();
                const auto& dentry = *it;
                std::error_code tec;
                bool is_sym = dentry.is_symlink(tec);
                if (is_sym && !follow_symlinks) continue;

                fs::path logical_path = use_vss_map ? vss->untranslate_path(dentry.path()) : dentry.path();
                std::string norm = normalize_snapshot_path(logical_path);
                std::string fname = wide_to_utf8(logical_path.filename().wstring());
                if (is_excluded(norm, fname, excludes) || is_excluded(norm, fname, active_ignores)) continue;

                if (dentry.is_directory(tec)) {
                    FileEntry de;
                    de.path = std::move(norm);
                    de.is_dir = true;
                    de.mtime_ns = file_mtime_ns(dentry);
                    entries.push_back(std::move(de));
                    scan_dir(dentry.path(), active_ignores);
                } else if (dentry.is_regular_file(tec)) {
                    classify_file(dentry.path(), logical_path, dentry, active_ignores);
                }
            }
        };

    for (const auto& src_str : sources) {
        if (is_cancelled()) throw BackupCancelledError();
        fs::path logical_src(utf8_to_wide(src_str));
        fs::path read_src = use_vss_map ? vss->translate_path(logical_src) : logical_src;
        std::error_code ec;
        if (!fs::exists(read_src, ec)) continue;

        if (fs::is_regular_file(read_src, ec)) {
            classify_file(read_src, logical_src, fs::directory_entry(read_src), {});
            continue;
        }

        scan_dir(read_src, {});
    }

    // ---- Stage 2: Multithreaded chunking, BLAKE3, zstd, and AES-256-GCM ----
    uint64_t bytes_unmodified = report.total_bytes_processed;
    for (const auto& wi : work_queue) bytes_unmodified -= wi.size;

    std::atomic<uint64_t> files_done{report.files_unmodified};
    std::atomic<uint64_t> files_failed{0};
    std::atomic<uint64_t> bytes_done{bytes_unmodified};
    std::atomic<uint64_t> bytes_packed{0};
    std::atomic<uint64_t> data_added{0};
    std::atomic<size_t> next_work{0};

    std::mutex pack_mu;
    std::mutex progress_mu;
    std::mutex failed_mu;
    auto last_progress_tp = start_tp;

    PackBuilder active_pack;
    std::unordered_set<std::string> known_hashes;
    known_hashes.reserve(index_.size() + work_queue.size());
    for (const auto& [h, _] : index_) known_hashes.insert(h);

    auto flush_pack_locked = [&]() {
        if (active_pack.empty()) return;
        write_bytes_atomic(pack_file_path(active_pack.pack_id), active_pack.data.data(), active_pack.data.size());
        bytes_packed.fetch_add(active_pack.data.size(), std::memory_order_relaxed);

        nlohmann::json idx_chunks = nlohmann::json::array();
        for (const auto& [hash, loc] : active_pack.entries) {
            idx_chunks.push_back({
                {"h", hash},
                {"o", loc.offset},
                {"p", loc.packed_len},
                {"r", loc.raw_len},
                {"c", loc.compressed},
            });
            index_[hash] = loc;
        }
        nlohmann::json idx_doc = {{"pack_id", active_pack.pack_id}, {"chunks", std::move(idx_chunks)}};
        std::string idx_str = idx_doc.dump();
        fs::path idx_path = fs::path(utf8_to_wide(repo_path_)) / L"index" / utf8_to_wide(active_pack.pack_id + ".aidx");
        write_encrypted_file_atomic(
            idx_path,
            reinterpret_cast<const uint8_t*>(idx_str.data()),
            idx_str.size(),
            "index:" + active_pack.pack_id);

        active_pack = PackBuilder();
    };

    auto emit_progress = [&](const std::string& cur_file, bool force) {
        if (!on_progress) return;
        auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lk(progress_mu);
        if (!force && std::chrono::duration_cast<std::chrono::milliseconds>(now - last_progress_tp).count() < 80) {
            return;
        }
        last_progress_tp = now;
        BackupProgress prog;
        prog.destination_name = destination_name;
        prog.files_done = files_done.load(std::memory_order_relaxed);
        prog.files_total = report.total_files_processed;
        prog.bytes_done = bytes_done.load(std::memory_order_relaxed);
        prog.bytes_total = report.total_bytes_processed;
        prog.bytes_packed = bytes_packed.load(std::memory_order_relaxed);
        prog.elapsed_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - start_tp).count());
        prog.current_file = cur_file;
        on_progress(prog);
    };

    emit_progress("", true);

    std::vector<FileEntry> processed_entries(work_queue.size());
    std::vector<uint8_t> processed_ok(work_queue.size(), 0);
    std::exception_ptr worker_exc;
    std::mutex exc_mu;

    unsigned int hw = std::thread::hardware_concurrency();
    size_t num_threads = work_queue.empty()
        ? 0
        : std::min<size_t>(work_queue.size(), std::clamp<size_t>(hw == 0 ? 4 : hw, 2, 12));

    auto worker_fn = [&]() {
        try {
            ZstdCompressor compressor(zstd_level_);
            AesGcmKey aes_key(key_);
            std::vector<uint8_t> read_buf(4 * 1024 * 1024);

            struct PreparedChunk {
                std::string hash;
                std::vector<uint8_t> enc;
                uint32_t raw_len = 0;
                bool compressed = false;
            };

            while (!is_cancelled()) {
                size_t idx = next_work.fetch_add(1, std::memory_order_relaxed);
                if (idx >= work_queue.size()) break;

                const auto& wi = work_queue[idx];
                FileEntry fe;
                fe.path = wi.norm_path;
                fe.is_dir = false;
                fe.size = wi.size;
                fe.mtime_ns = wi.mtime_ns;

                if (wi.size > 0) {
                    std::ifstream is(wi.full_path, std::ios::binary);
                    if (!is) {
                        files_failed.fetch_add(1, std::memory_order_relaxed);
                        {
                            std::lock_guard<std::mutex> lk(failed_mu);
                            if (report.failed_files.size() < 10) report.failed_files.push_back(wi.norm_path);
                        }
                        files_done.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }

                    std::vector<PreparedChunk> pending_chunks;
                    while (is && !is_cancelled()) {
                        is.read(reinterpret_cast<char*>(read_buf.data()), static_cast<std::streamsize>(read_buf.size()));
                        auto got = static_cast<size_t>(is.gcount());
                        if (got == 0) break;

                        auto spans = fastcdc_split(read_buf.data(), got);
                        for (const auto& sp : spans) {
                            const uint8_t* ptr = read_buf.data() + sp.offset;
                            std::string hash = blake3_hex(ptr, sp.length);
                            fe.chunks.push_back(hash);

                            bool already_known = false;
                            {
                                std::lock_guard<std::mutex> lk(pack_mu);
                                already_known = (known_hashes.find(hash) != known_hashes.end());
                            }
                            if (!already_known) {
                                bool comp = false;
                                auto payload = compressor.compress_smart(ptr, sp.length, comp);
                                auto enc = aes_key.encrypt(payload.data(), payload.size(), "chunk:" + hash);
                                pending_chunks.push_back({std::move(hash), std::move(enc), static_cast<uint32_t>(sp.length), comp});
                            }
                        }

                        // Flush prepared chunks into active_pack in batches to keep memory bounded
                        if (!pending_chunks.empty()) {
                            std::lock_guard<std::mutex> lk(pack_mu);
                            for (auto& pc : pending_chunks) {
                                if (!known_hashes.insert(pc.hash).second) continue; // another thread just added it
                                if (!active_pack.empty() && active_pack.data.size() + pc.enc.size() > MAX_PACK_BYTES) {
                                    flush_pack_locked();
                                }
                                ChunkLoc loc;
                                loc.pack_id = active_pack.pack_id;
                                loc.offset = active_pack.data.size();
                                loc.packed_len = static_cast<uint32_t>(pc.enc.size());
                                loc.raw_len = pc.raw_len;
                                loc.compressed = pc.compressed;
                                active_pack.data.insert(active_pack.data.end(), pc.enc.begin(), pc.enc.end());
                                active_pack.entries.emplace_back(pc.hash, std::move(loc));
                                data_added.fetch_add(pc.raw_len, std::memory_order_relaxed);
                            }
                            pending_chunks.clear();
                        }
                    }
                }

                if (is_cancelled()) break;
                processed_entries[idx] = std::move(fe);
                processed_ok[idx] = 1;
                files_done.fetch_add(1, std::memory_order_relaxed);
                bytes_done.fetch_add(wi.size, std::memory_order_relaxed);
                emit_progress(wi.norm_path, false);
            }
        } catch (...) {
            std::lock_guard<std::mutex> lk(exc_mu);
            if (!worker_exc) worker_exc = std::current_exception();
        }
    };

    std::vector<std::thread> threads;
    threads.reserve(num_threads);
    for (size_t t = 0; t < num_threads; ++t) {
        threads.emplace_back(worker_fn);
    }
    for (auto& th : threads) th.join();

    if (worker_exc) std::rethrow_exception(worker_exc);
    if (is_cancelled()) throw BackupCancelledError();

    {
        std::lock_guard<std::mutex> lk(pack_mu);
        flush_pack_locked();
    }

    entries.reserve(entries.size() + work_queue.size());
    for (size_t i = 0; i < work_queue.size(); ++i) {
        if (processed_ok[i]) entries.push_back(std::move(processed_entries[i]));
    }

    report.files_failed = files_failed.load(std::memory_order_relaxed);
    report.data_added_bytes = data_added.load(std::memory_order_relaxed);
    uint64_t total_packed_written = bytes_packed.load(std::memory_order_relaxed);
    emit_progress("", true);

    // Sort entries canonically and compute deterministic Merkle tree_id (BLAKE3)
    std::sort(entries.begin(), entries.end(), [](const FileEntry& a, const FileEntry& b) {
        return a.path < b.path;
    });

    std::string tree_material;
    tree_material.reserve(entries.size() * 64);
    for (const auto& e : entries) {
        tree_material.append(e.is_dir ? "D:" : "F:");
        tree_material.append(e.path);
        tree_material.push_back(':');
        tree_material.append(std::to_string(e.size));
        for (const auto& ch : e.chunks) {
            tree_material.push_back(',');
            tree_material.append(ch);
        }
        tree_material.push_back('\n');
    }
    std::string tree_id = blake3_hex(tree_material);
    std::string snap_id = generate_uuid_v4();
    int64_t now_u = now_unix_secs();
    std::string now_iso = now_utc_iso();

    nlohmann::json jentries = nlohmann::json::array();
    for (const auto& e : entries) {
        if (e.is_dir) {
            jentries.push_back({{"p", e.path}, {"d", true}, {"m", e.mtime_ns}});
        } else {
            jentries.push_back({{"p", e.path}, {"d", false}, {"s", e.size}, {"m", e.mtime_ns}, {"c", e.chunks}});
        }
    }

    nlohmann::json snap_doc = {
        {"id", snap_id},
        {"tree_id", tree_id},
        {"time_utc", now_iso},
        {"time_unix", now_u},
        {"hostname", get_hostname_utf8()},
        {"task_id", task_id},
        {"task_name", task_name},
        {"sources", sources},
        {"tags", tags},
        {"total_files", report.total_files_processed},
        {"total_bytes", report.total_bytes_processed},
        {"entries", std::move(jentries)},
    };

    std::string snap_json = snap_doc.dump();
    bool snap_comp = false;
    auto snap_payload = zstd_compress_smart(
        reinterpret_cast<const uint8_t*>(snap_json.data()), snap_json.size(), zstd_level_, snap_comp);

    // Prepend 1-byte compression flag + 8-byte raw_len header before AES-GCM encryption
    std::vector<uint8_t> framed(9 + snap_payload.size());
    framed[0] = snap_comp ? 1 : 0;
    uint64_t raw_len = snap_json.size();
    std::memcpy(framed.data() + 1, &raw_len, 8);
    std::memcpy(framed.data() + 9, snap_payload.data(), snap_payload.size());

    fs::path snap_path = fs::path(utf8_to_wide(repo_path_)) / L"snapshots" / utf8_to_wide(snap_id + ".asnap");
    write_encrypted_file_atomic(snap_path, framed.data(), framed.size(), "snap:" + snap_id);

    auto end_tp = std::chrono::steady_clock::now();
    report.snapshot_id = snap_id;
    report.tree_id = tree_id;
    report.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(end_tp - start_tp).count());
    report.data_added_packed_bytes = total_packed_written;
    report.repo_size_bytes = dir_size_bytes(fs::path(utf8_to_wide(repo_path_)));
    return report;
}

SnapshotFull AoniRepo::load_snapshot(const std::string& snapshot_id) const {
    fs::path snap_path = fs::path(utf8_to_wide(repo_path_)) / L"snapshots" / utf8_to_wide(snapshot_id + ".asnap");
    auto framed = read_encrypted_file(snap_path, "snap:" + snapshot_id);
    if (framed.size() < 9) throw std::runtime_error("Corrupted snapshot frame: " + snapshot_id);

    bool comp = framed[0] != 0;
    uint64_t raw_len = 0;
    std::memcpy(&raw_len, framed.data() + 1, 8);
    std::vector<uint8_t> json_bytes;
    if (comp) {
        json_bytes = zstd_decompress_exact(framed.data() + 9, framed.size() - 9, static_cast<size_t>(raw_len));
    } else {
        json_bytes.assign(framed.begin() + 9, framed.end());
    }

    auto j = nlohmann::json::parse(json_bytes.begin(), json_bytes.end());
    SnapshotFull out;
    out.summary.id = j.value("id", snapshot_id);
    out.summary.short_id = out.summary.id.substr(0, std::min<size_t>(8, out.summary.id.size()));
    out.summary.tree_id = j.value("tree_id", "");
    out.summary.time_utc = j.value("time_utc", "");
    out.summary.time_unix = j.value("time_unix", int64_t{0});
    out.summary.hostname = j.value("hostname", "");
    out.summary.task_id = j.value("task_id", "");
    out.summary.task_name = j.value("task_name", "");
    if (j.contains("sources")) out.summary.sources = j["sources"].get<std::vector<std::string>>();
    if (j.contains("tags")) out.summary.tags = j["tags"].get<std::vector<std::string>>();
    out.summary.total_files = j.value("total_files", uint64_t{0});
    out.summary.total_bytes = j.value("total_bytes", uint64_t{0});

    if (j.contains("entries")) {
        out.entries.reserve(j["entries"].size());
        for (const auto& item : j["entries"]) {
            FileEntry fe;
            fe.path = item.at("p").get<std::string>();
            fe.is_dir = item.value("d", false);
            fe.size = item.value("s", uint64_t{0});
            fe.mtime_ns = item.value("m", int64_t{0});
            if (item.contains("c")) fe.chunks = item["c"].get<std::vector<std::string>>();
            out.entries.push_back(std::move(fe));
        }
    }
    return out;
}

std::vector<SnapshotSummary> AoniRepo::list_snapshots(const std::string& filter_task_id) const {
    std::vector<SnapshotSummary> out;
    fs::path snap_dir = fs::path(utf8_to_wide(repo_path_)) / L"snapshots";
    if (!fs::exists(snap_dir)) return out;

    for (const auto& entry : fs::directory_iterator(snap_dir)) {
        if (!entry.is_regular_file() || entry.path().extension() != L".asnap") continue;
        std::string sid = wide_to_utf8(entry.path().stem().wstring());
        try {
            auto full = load_snapshot(sid);
            if (!filter_task_id.empty() && full.summary.task_id != filter_task_id) continue;
            out.push_back(std::move(full.summary));
        } catch (...) {
            // Skip unreadable snapshot file
        }
    }
    std::sort(out.begin(), out.end(), [](const SnapshotSummary& a, const SnapshotSummary& b) {
        return a.time_unix > b.time_unix;
    });
    return out;
}

std::tuple<std::vector<uint8_t>, uint64_t, double> AoniRepo::read_file_bytes(
    const std::string& snapshot_id,
    const std::string& file_path,
    uint64_t offset,
    size_t max_bytes) const {
    auto start_tp = std::chrono::steady_clock::now();
    auto snap = load_snapshot(snapshot_id);

    const FileEntry* target = nullptr;
    for (const auto& e : snap.entries) {
        if (!e.is_dir && e.path == file_path) {
            target = &e;
            break;
        }
    }
    if (!target) throw std::runtime_error("File not found in snapshot: " + file_path);

    std::vector<uint8_t> out;
    uint64_t cursor = 0;
    for (const auto& ch : target->chunks) {
        if (out.size() >= max_bytes) break;
        auto raw = read_chunk_raw(ch);
        uint64_t chunk_end = cursor + raw.size();
        if (chunk_end > offset) {
            size_t start_in_chunk = offset > cursor ? static_cast<size_t>(offset - cursor) : 0;
            size_t take = std::min(raw.size() - start_in_chunk, max_bytes - out.size());
            out.insert(out.end(), raw.begin() + start_in_chunk, raw.begin() + start_in_chunk + take);
        }
        cursor = chunk_end;
    }

    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_tp).count();
    return {std::move(out), target->size, ms};
}

std::tuple<fs::path, uint64_t, double> AoniRepo::extract_file_ephemeral(
    const std::string& snapshot_id,
    const std::string& file_path) const {
    auto start_tp = std::chrono::steady_clock::now();
    auto snap = load_snapshot(snapshot_id);

    const FileEntry* target = nullptr;
    for (const auto& e : snap.entries) {
        if (!e.is_dir && e.path == file_path) {
            target = &e;
            break;
        }
    }
    if (!target) throw std::runtime_error("File not found in snapshot: " + file_path);

    fs::path temp_dir = fs::temp_directory_path() / L"AoniBackup-Open" / utf8_to_wide(generate_uuid_v4());
    fs::create_directories(temp_dir);
    fs::path fname = fs::path(utf8_to_wide(file_path)).filename();
    if (fname.empty()) fname = L"aoni-preview.bin";
    fs::path out_path = temp_dir / fname;

    {
        std::ofstream os(out_path, std::ios::binary | std::ios::trunc);
        if (!os) throw std::runtime_error("Failed to create temp preview file");
        for (const auto& ch : target->chunks) {
            auto raw = read_chunk_raw(ch);
            if (!raw.empty()) {
                os.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
            }
        }
    }

    SetFileAttributesW(out_path.c_str(), FILE_ATTRIBUTE_READONLY);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_tp).count();
    return {out_path, target->size, ms};
}

RestoreReport AoniRepo::restore(
    const std::string& snapshot_id,
    const std::string& subpath,
    const fs::path& destination) const {
    auto start_tp = std::chrono::steady_clock::now();
    auto snap = load_snapshot(snapshot_id);
    fs::create_directories(destination);

    RestoreReport rep;
    rep.destination = wide_to_utf8(destination.wstring());

    std::string prefix = subpath;
    if (!prefix.empty() && prefix.back() != '/') prefix.push_back('/');

    for (const auto& e : snap.entries) {
        if (!subpath.empty() && e.path != subpath && e.path.rfind(prefix, 0) != 0) {
            continue;
        }
        fs::path rel(utf8_to_wide(e.path));
        fs::path out_p = destination / rel;

        if (e.is_dir) {
            fs::create_directories(out_p);
            continue;
        }

        fs::create_directories(out_p.parent_path());
        std::ofstream os(out_p, std::ios::binary | std::ios::trunc);
        if (!os) throw std::runtime_error("Failed to create restored file: " + wide_to_utf8(out_p.wstring()));
        for (const auto& ch : e.chunks) {
            auto raw = read_chunk_raw(ch);
            if (!raw.empty()) {
                os.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
            }
        }
        rep.files_restored++;
        rep.bytes_restored += e.size;
    }

    rep.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    return rep;
}

SnapshotDiffReport AoniRepo::diff_snapshots(
    const std::string& base_snapshot_id,
    const std::string& target_snapshot_id) const {
    auto start_tp = std::chrono::steady_clock::now();
    auto base = load_snapshot(base_snapshot_id);
    auto target = load_snapshot(target_snapshot_id);

    std::unordered_map<std::string, const FileEntry*> base_map;
    for (const auto& e : base.entries) {
        if (!e.is_dir) base_map.emplace(e.path, &e);
    }

    SnapshotDiffReport rep;
    rep.base_snapshot_id = base_snapshot_id;
    rep.target_snapshot_id = target_snapshot_id;

    std::unordered_set<std::string> seen_in_target;
    for (const auto& e : target.entries) {
        if (e.is_dir) continue;
        seen_in_target.insert(e.path);
        auto it = base_map.find(e.path);
        if (it == base_map.end()) {
            rep.entries.push_back({DiffKind::Added, e.path, 0, e.size});
            ++rep.added;
        } else if (e.size != it->second->size || e.chunks != it->second->chunks) {
            rep.entries.push_back({DiffKind::Modified, e.path, it->second->size, e.size});
            ++rep.modified;
        }
    }

    for (const auto& [path, ptr] : base_map) {
        if (!seen_in_target.count(path)) {
            rep.entries.push_back({DiffKind::Removed, path, ptr->size, 0});
            ++rep.removed;
        }
    }

    std::sort(rep.entries.begin(), rep.entries.end(), [](const SnapshotDiffEntry& a, const SnapshotDiffEntry& b) {
        return a.path < b.path;
    });
    rep.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    return rep;
}

size_t AoniRepo::delete_snapshots_and_prune(const std::vector<std::string>& snapshot_ids) {
    if (snapshot_ids.empty()) return 0;
    if (append_only_) {
        throw std::runtime_error("Repository is in append-only mode: destructive operations are disabled.");
    }
    auto repo_lock = acquire_lock(true);

    fs::path snap_dir = fs::path(utf8_to_wide(repo_path_)) / L"snapshots";
    size_t deleted = 0;
    for (const auto& sid : snapshot_ids) {
        fs::path p = snap_dir / utf8_to_wide(sid + ".asnap");
        std::error_code ec;
        if (fs::remove(p, ec)) deleted++;
    }

    // Collect all chunks still referenced by remaining snapshots
    std::unordered_set<std::string> live_chunks;
    for (const auto& s : list_snapshots()) {
        auto full = load_snapshot(s.id);
        for (const auto& e : full.entries) {
            for (const auto& ch : e.chunks) live_chunks.insert(ch);
        }
    }

    // Remove packs that have ZERO live chunks (fast, crash-safe pack-level GC)
    std::unordered_map<std::string, bool> pack_has_live;
    for (const auto& [hash, loc] : index_) {
        if (live_chunks.count(hash)) {
            pack_has_live[loc.pack_id] = true;
        } else {
            pack_has_live.try_emplace(loc.pack_id, false);
        }
    }

    fs::path idx_dir = fs::path(utf8_to_wide(repo_path_)) / L"index";
    for (const auto& [pack_id, alive] : pack_has_live) {
        if (!alive) {
            std::error_code ec;
            fs::remove(pack_file_path(pack_id), ec);
            fs::remove(idx_dir / utf8_to_wide(pack_id + ".aidx"), ec);
        }
    }

    reload_index();
    return deleted;
}

CompactReport AoniRepo::compact(double min_dead_ratio) {
    if (append_only_) {
        throw std::runtime_error("Repository is in append-only mode: compaction is disabled.");
    }
    auto start_tp = std::chrono::steady_clock::now();
    auto repo_lock = acquire_lock(true);
    reload_index();

    fs::path packs_dir = fs::path(utf8_to_wide(repo_path_)) / L"packs";
    fs::path idx_dir = fs::path(utf8_to_wide(repo_path_)) / L"index";

    CompactReport rep;
    rep.bytes_before = dir_size_bytes(packs_dir);

    std::unordered_set<std::string> live_chunks;
    for (const auto& s : list_snapshots()) {
        auto full = load_snapshot(s.id);
        for (const auto& e : full.entries) {
            for (const auto& ch : e.chunks) live_chunks.insert(ch);
        }
    }

    struct PackStats {
        uint64_t total_bytes = 0;
        uint64_t live_bytes = 0;
        std::vector<std::pair<std::string, ChunkLoc>> live_entries;
    };
    std::unordered_map<std::string, PackStats> by_pack;
    for (const auto& [hash, loc] : index_) {
        auto& ps = by_pack[loc.pack_id];
        ps.total_bytes += loc.packed_len;
        if (live_chunks.count(hash)) {
            ps.live_bytes += loc.packed_len;
            ps.live_entries.emplace_back(hash, loc);
        }
    }

    rep.packs_scanned = by_pack.size();
    std::vector<std::string> packs_to_delete;
    PackBuilder out_pack;
    size_t packs_created = 0;

    auto flush_out_pack = [&]() {
        if (out_pack.empty()) return;
        write_bytes_atomic(pack_file_path(out_pack.pack_id), out_pack.data.data(), out_pack.data.size());
        nlohmann::json jchunks = nlohmann::json::array();
        for (const auto& [h, loc] : out_pack.entries) {
            jchunks.push_back({{"h", h}, {"o", loc.offset}, {"p", loc.packed_len}, {"r", loc.raw_len}, {"c", loc.compressed}});
        }
        std::string dump = nlohmann::json({{"pack_id", out_pack.pack_id}, {"chunks", std::move(jchunks)}}).dump();
        write_encrypted_file_atomic(
            idx_dir / utf8_to_wide(out_pack.pack_id + ".aidx"),
            reinterpret_cast<const uint8_t*>(dump.data()),
            dump.size(),
            "index:" + out_pack.pack_id);
        ++packs_created;
        out_pack = PackBuilder{};
    };

    const double threshold = std::clamp(min_dead_ratio, 0.01, 0.99);
    for (const auto& [pack_id, ps] : by_pack) {
        if (ps.live_bytes == 0) {
            packs_to_delete.push_back(pack_id);
            ++rep.packs_removed_empty;
            continue;
        }
        double dead_ratio = ps.total_bytes > 0
            ? (1.0 - static_cast<double>(ps.live_bytes) / static_cast<double>(ps.total_bytes))
            : 0.0;
        if (dead_ratio < threshold) continue;

        // Copy already-encrypted chunk ciphertexts directly (zero re-compression / re-encryption).
        fs::path src_path = pack_file_path(pack_id);
        std::ifstream is(src_path, std::ios::binary);
        if (!is) {
            throw std::runtime_error("Missing pack file during compaction: " + pack_id);
        }
        for (const auto& [hash, loc] : ps.live_entries) {
            is.seekg(static_cast<std::streamoff>(loc.offset), std::ios::beg);
            std::vector<uint8_t> enc(loc.packed_len);
            is.read(reinterpret_cast<char*>(enc.data()), static_cast<std::streamsize>(loc.packed_len));
            if (!is) {
                throw std::runtime_error("Truncated read during compaction in pack: " + pack_id);
            }
            if (!out_pack.empty() && out_pack.data.size() + enc.size() > MAX_PACK_BYTES) {
                flush_out_pack();
            }
            ChunkLoc nloc;
            nloc.pack_id = out_pack.pack_id;
            nloc.offset = out_pack.data.size();
            nloc.packed_len = loc.packed_len;
            nloc.raw_len = loc.raw_len;
            nloc.compressed = loc.compressed;
            out_pack.data.insert(out_pack.data.end(), enc.begin(), enc.end());
            out_pack.entries.emplace_back(hash, std::move(nloc));
            ++rep.live_chunks_moved;
        }
        packs_to_delete.push_back(pack_id);
        ++rep.packs_repacked;
    }

    // Write all replacement packs and indices atomically before removing old packs.
    flush_out_pack();
    rep.packs_created = packs_created;

    for (const auto& old_id : packs_to_delete) {
        std::error_code ec;
        fs::remove(pack_file_path(old_id), ec);
        fs::remove(idx_dir / utf8_to_wide(old_id + ".aidx"), ec);
    }

    reload_index();
    rep.bytes_after = dir_size_bytes(packs_dir);
    rep.bytes_reclaimed = (rep.bytes_before > rep.bytes_after) ? (rep.bytes_before - rep.bytes_after) : 0;
    rep.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    return rep;
}

CheckReport AoniRepo::check(bool read_data, int sample_percent) const {
    auto start_tp = std::chrono::steady_clock::now();
    CheckReport rep;
    rep.read_data = read_data;
    rep.ok = true;

    std::unordered_set<std::string> unique_set;
    std::vector<std::string> unique_chunks;
    std::string errors;

    auto snaps = list_snapshots();
    for (const auto& s : snaps) {
        rep.snapshots_checked++;
        try {
            auto full = load_snapshot(s.id);
            for (const auto& e : full.entries) {
                for (const auto& ch : e.chunks) {
                    if (index_.find(ch) == index_.end()) {
                        rep.ok = false;
                        errors += "Missing chunk " + ch + " in snapshot " + s.short_id + "\n";
                        continue;
                    }
                    if (read_data && unique_set.insert(ch).second) {
                        unique_chunks.push_back(ch);
                    }
                }
            }
        } catch (const std::exception& ex) {
            rep.ok = false;
            errors += "Snapshot " + s.short_id + " error: " + ex.what() + "\n";
        }
    }

    if (read_data && !unique_chunks.empty()) {
        int pct = std::clamp(sample_percent, 1, 100);
        size_t target_count = unique_chunks.size();
        if (pct < 100) {
            auto seed_bytes = random_bytes(8);
            uint64_t seed = 0;
            std::memcpy(&seed, seed_bytes.data(), sizeof(seed));
            std::mt19937_64 rng(seed);
            std::shuffle(unique_chunks.begin(), unique_chunks.end(), rng);
            target_count = std::max<size_t>(
                1,
                (unique_chunks.size() * static_cast<size_t>(pct) + 99) / 100);
        }

        for (size_t i = 0; i < target_count; ++i) {
            const std::string& ch = unique_chunks[i];
            try {
                auto raw = read_chunk_raw(ch);
                if (blake3_hex(raw.data(), raw.size()) != ch) {
                    rep.ok = false;
                    errors += "BLAKE3 mismatch for chunk " + ch + "\n";
                }
            } catch (const std::exception& ex) {
                rep.ok = false;
                errors += "Chunk " + ch + " read error: " + ex.what() + "\n";
            }
            rep.chunks_checked++;
        }
    }

    rep.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    if (rep.ok) {
        if (read_data) {
            rep.details = "Verified " + std::to_string(rep.snapshots_checked) + " snapshot(s) and " +
                          std::to_string(rep.chunks_checked) + "/" + std::to_string(unique_chunks.size()) + " chunk(s).";
        } else {
            rep.details = "All snapshots and chunk indices verified cleanly.";
        }
    } else {
        rep.details = errors;
    }
    return rep;
}

uint64_t AoniRepo::dir_size_bytes(const fs::path& dir) {
    uint64_t total = 0;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return 0;
    for (const auto& e : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
        if (e.is_regular_file(ec)) {
            total += e.file_size(ec);
        }
    }
    return total;
}

} // namespace aoni
