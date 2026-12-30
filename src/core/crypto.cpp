#include "core/crypto.hpp"
#include "core/models.hpp"
#include "core/service.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <wincred.h>

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace aoni {

// ---- UTF-8 <-> UTF-16 & time helpers ----

std::wstring utf8_to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
    return out;
}

std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), len, nullptr, nullptr);
    return out;
}

int64_t now_unix_secs() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::string now_utc_iso() {
    auto t = static_cast<std::time_t>(now_unix_secs());
    std::tm tm_utc{};
    gmtime_s(&tm_utc, &t);
    std::ostringstream os;
    os << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%SZ");
    return os.str();
}

std::string format_unix_local(int64_t unix_secs) {
    auto t = static_cast<std::time_t>(unix_secs);
    std::tm tm_loc{};
    localtime_s(&tm_loc, &t);
    std::ostringstream os;
    os << std::put_time(&tm_loc, "%d/%m/%Y %H:%M:%S");
    return os.str();
}

std::string year_month_local(int64_t unix_secs) {
    auto t = static_cast<std::time_t>(unix_secs);
    std::tm tm_loc{};
    localtime_s(&tm_loc, &t);
    std::ostringstream os;
    os << std::put_time(&tm_loc, "%Y-%m");
    return os.str();
}

// ---- JSON model serialization ----

nlohmann::json to_json_schedule(const ScheduleConfig& s) {
    switch (s.kind) {
        case ScheduleKind::Daily:
            return {{"kind", "daily"}, {"hour", s.hour}, {"minute", s.minute}, {"run_if_missed", s.run_if_missed}};
        case ScheduleKind::Weekly:
            return {{"kind", "weekly"}, {"days", s.days}, {"hour", s.hour}, {"minute", s.minute}, {"run_if_missed", s.run_if_missed}};
        case ScheduleKind::Interval:
            return {{"kind", "interval"}, {"minutes", s.interval_minutes}, {"run_if_missed", s.run_if_missed}};
        default:
            return {{"kind", "manual"}};
    }
}

ScheduleConfig from_json_schedule(const nlohmann::json& j) {
    ScheduleConfig s;
    std::string k = j.value("kind", "manual");
    if (k == "daily") {
        s.kind = ScheduleKind::Daily;
        s.hour = j.value("hour", 18);
        s.minute = j.value("minute", 0);
    } else if (k == "weekly") {
        s.kind = ScheduleKind::Weekly;
        s.hour = j.value("hour", 18);
        s.minute = j.value("minute", 0);
        if (j.contains("days") && j["days"].is_array()) {
            s.days = j["days"].get<std::vector<int>>();
        }
    } else if (k == "interval") {
        s.kind = ScheduleKind::Interval;
        s.interval_minutes = j.value("minutes", 60);
    }
    s.run_if_missed = j.value("run_if_missed", true);
    return s;
}

static nlohmann::json to_json_hook(const HookConfig& h) {
    return {
        {"command", h.command},
        {"args", h.args},
        {"timeout_secs", h.timeout_secs},
        {"partial_exit_codes", h.partial_exit_codes},
        {"cancel_on_error", h.cancel_on_error},
        {"skip_on_error", h.skip_on_error},
    };
}

static HookConfig from_json_hook(const nlohmann::json& j) {
    HookConfig h;
    h.command = j.value("command", "");
    if (j.contains("args")) h.args = j["args"].get<std::vector<std::string>>();
    h.timeout_secs = j.value("timeout_secs", uint64_t{3600});
    if (j.contains("partial_exit_codes")) h.partial_exit_codes = j["partial_exit_codes"].get<std::vector<int>>();
    h.cancel_on_error = j.value("cancel_on_error", true);
    h.skip_on_error = j.value("skip_on_error", true);
    return h;
}

nlohmann::json to_json_task(const TaskConfig& t) {
    nlohmann::json pre = nlohmann::json::array();
    for (const auto& h : t.pre_hooks) pre.push_back(to_json_hook(h));
    nlohmann::json post = nlohmann::json::array();
    for (const auto& h : t.post_hooks) post.push_back(to_json_hook(h));
    return {
        {"id", t.id},
        {"name", t.name},
        {"enabled", t.enabled},
        {"sources", t.sources},
        {"excludes", t.excludes},
        {"verify_files", t.verify_files},
        {"use_vss", t.use_vss},
        {"repository_ids", t.repository_ids},
        {"schedule", to_json_schedule(t.schedule)},
        {"retention", {
            {"daily_min_days", t.retention.daily_min_days},
            {"monthly_distinct_keep", t.retention.monthly_distinct_keep},
            {"auto_prune", t.retention.auto_prune},
        }},
        {"pre_hooks", pre},
        {"post_hooks", post},
        {"created_at", t.created_at},
        {"updated_at", t.updated_at},
    };
}

TaskConfig from_json_task(const nlohmann::json& j) {
    TaskConfig t;
    t.id = j.value("id", "");
    t.name = j.value("name", "");
    t.enabled = j.value("enabled", true);
    if (j.contains("sources")) t.sources = j["sources"].get<std::vector<std::string>>();
    if (j.contains("excludes")) t.excludes = j["excludes"].get<std::vector<std::string>>();
    if (j.contains("verify_files")) t.verify_files = j["verify_files"].get<std::vector<std::string>>();
    t.use_vss = j.value("use_vss", false);
    if (j.contains("repository_ids")) t.repository_ids = j["repository_ids"].get<std::vector<std::string>>();
    if (j.contains("schedule")) t.schedule = from_json_schedule(j["schedule"]);
    if (j.contains("retention")) {
        const auto& r = j["retention"];
        t.retention.daily_min_days = r.value("daily_min_days", 35u);
        t.retention.monthly_distinct_keep = r.value("monthly_distinct_keep", 6u);
        t.retention.auto_prune = r.value("auto_prune", true);
    }
    if (j.contains("pre_hooks")) {
        for (const auto& h : j["pre_hooks"]) t.pre_hooks.push_back(from_json_hook(h));
    }
    if (j.contains("post_hooks")) {
        for (const auto& h : j["post_hooks"]) t.post_hooks.push_back(from_json_hook(h));
    }
    t.created_at = j.value("created_at", "");
    t.updated_at = j.value("updated_at", "");
    return t;
}

nlohmann::json to_json_repo(const RepositoryConfig& r) {
    nlohmann::json j = {
        {"id", r.id},
        {"name", r.name},
        {"path", r.path},
        {"zstd_level", r.zstd_level},
        {"created_at", r.created_at},
        {"net_user", r.net_user},
    };
    if (r.min_free_bytes) j["min_free_bytes"] = *r.min_free_bytes;
    else j["min_free_bytes"] = nullptr;
    return j;
}

nlohmann::json to_json_dest_result(const DestinationRunResult& d) {
    nlohmann::json j = {
        {"repository_id", d.repository_id},
        {"repository_name", d.repository_name},
        {"repository_path", d.repository_path},
        {"status", run_status_str(d.status)},
        {"files_new", d.files_new},
        {"files_changed", d.files_changed},
        {"files_unmodified", d.files_unmodified},
        {"total_files", d.total_files},
        {"total_bytes", d.total_bytes},
        {"data_added_packed_bytes", d.data_added_packed_bytes},
        {"duration_ms", d.duration_ms},
        {"pruned_snapshots", d.pruned_snapshots},
    };
    if (d.snapshot_id) j["snapshot_id"] = *d.snapshot_id;
    if (d.tree_id) j["tree_id"] = *d.tree_id;
    if (d.error_message) j["error_message"] = *d.error_message;
    return j;
}

DestinationRunResult from_json_dest_result(const nlohmann::json& j) {
    DestinationRunResult d;
    d.repository_id = j.value("repository_id", "");
    d.repository_name = j.value("repository_name", "");
    d.repository_path = j.value("repository_path", "");
    d.status = run_status_from_str(j.value("status", "failed"));
    if (j.contains("snapshot_id") && j["snapshot_id"].is_string()) d.snapshot_id = j["snapshot_id"].get<std::string>();
    if (j.contains("tree_id") && j["tree_id"].is_string()) d.tree_id = j["tree_id"].get<std::string>();
    if (j.contains("error_message") && j["error_message"].is_string()) d.error_message = j["error_message"].get<std::string>();
    d.files_new = j.value("files_new", uint64_t{0});
    d.files_changed = j.value("files_changed", uint64_t{0});
    d.files_unmodified = j.value("files_unmodified", uint64_t{0});
    d.total_files = j.value("total_files", uint64_t{0});
    d.total_bytes = j.value("total_bytes", uint64_t{0});
    d.data_added_packed_bytes = j.value("data_added_packed_bytes", uint64_t{0});
    d.duration_ms = j.value("duration_ms", uint64_t{0});
    d.pruned_snapshots = j.value("pruned_snapshots", size_t{0});
    return d;
}

// ---- Cryptography (Windows CNG / bcrypt) ----

std::vector<uint8_t> random_bytes(size_t count) {
    std::vector<uint8_t> buf(count);
    if (count > 0) {
        NTSTATUS st = BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(count), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (st < 0) throw std::runtime_error("BCryptGenRandom failed");
    }
    return buf;
}

std::string bytes_to_hex(const uint8_t* data, size_t len) {
    static constexpr char HEX[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(HEX[data[i] >> 4]);
        out.push_back(HEX[data[i] & 0x0F]);
    }
    return out;
}

std::vector<uint8_t> hex_to_bytes(const std::string& hex) {
    if (hex.size() % 2 != 0) throw std::runtime_error("invalid hex string length");
    auto nibble = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(c - 'A' + 10);
        throw std::runtime_error("invalid hex character");
    };
    std::vector<uint8_t> out(hex.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<uint8_t>((nibble(hex[2 * i]) << 4) | nibble(hex[2 * i + 1]));
    }
    return out;
}

std::string sha256_hex(const uint8_t* data, size_t len) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        throw std::runtime_error("BCryptOpenAlgorithmProvider(SHA256) failed");
    }
    uint8_t digest[32]{};
    NTSTATUS st = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0);
    if (st >= 0 && len > 0) {
        st = BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0);
    }
    if (st >= 0) {
        st = BCryptFinishHash(hash, digest, sizeof(digest), 0);
    }
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (st < 0) throw std::runtime_error("SHA-256 hashing failed");
    return bytes_to_hex(digest, sizeof(digest));
}

std::string sha256_hex(const std::string& s) {
    return sha256_hex(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

Key256 pbkdf2_sha256(const std::string& password, const std::vector<uint8_t>& salt, uint32_t iterations) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) {
        throw std::runtime_error("BCryptOpenAlgorithmProvider(HMAC-SHA256) failed");
    }
    Key256 key{};
    NTSTATUS st = BCryptDeriveKeyPBKDF2(
        alg,
        reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())),
        static_cast<ULONG>(password.size()),
        const_cast<PUCHAR>(salt.data()),
        static_cast<ULONG>(salt.size()),
        iterations,
        key.data(),
        static_cast<ULONG>(key.size()),
        0);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (st < 0) throw std::runtime_error("BCryptDeriveKeyPBKDF2 failed");
    return key;
}

namespace {
struct AesGcmProvider {
    BCRYPT_ALG_HANDLE alg = nullptr;
    AesGcmProvider() {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) {
            throw std::runtime_error("BCryptOpenAlgorithmProvider(AES) failed");
        }
        if (BCryptSetProperty(
                alg,
                BCRYPT_CHAINING_MODE,
                reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_GCM)),
                0) < 0) {
            BCryptCloseAlgorithmProvider(alg, 0);
            throw std::runtime_error("BCryptSetProperty(GCM) failed");
        }
    }
    ~AesGcmProvider() {
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
};

const AesGcmProvider& gcm_provider() {
    static AesGcmProvider inst;
    return inst;
}
} // namespace

AesGcmKey::AesGcmKey(const Key256& key) {
    const auto& prov = gcm_provider();
    BCRYPT_KEY_HANDLE hkey = nullptr;
    NTSTATUS st = BCryptGenerateSymmetricKey(
        prov.alg, &hkey, nullptr, 0, const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0);
    if (st < 0) throw std::runtime_error("BCryptGenerateSymmetricKey failed");
    hkey_ = hkey;
}

AesGcmKey::~AesGcmKey() {
    if (hkey_) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(hkey_));
}

std::vector<uint8_t> AesGcmKey::encrypt(const uint8_t* plaintext, size_t len, const std::string& aad) const {
    auto nonce = random_bytes(12);
    std::vector<uint8_t> out(12 + 16 + len);
    std::memcpy(out.data(), nonce.data(), 12);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = out.data();
    info.cbNonce = 12;
    info.pbTag = out.data() + 12;
    info.cbTag = 16;
    if (!aad.empty()) {
        info.pbAuthData = reinterpret_cast<PUCHAR>(const_cast<char*>(aad.data()));
        info.cbAuthData = static_cast<ULONG>(aad.size());
    }

    ULONG written = 0;
    NTSTATUS st = BCryptEncrypt(
        static_cast<BCRYPT_KEY_HANDLE>(hkey_),
        const_cast<PUCHAR>(plaintext),
        static_cast<ULONG>(len),
        &info,
        nullptr,
        0,
        len > 0 ? out.data() + 28 : nullptr,
        static_cast<ULONG>(len),
        &written,
        0);
    if (st < 0) throw std::runtime_error("BCryptEncrypt(AES-256-GCM) failed");
    return out;
}

std::vector<uint8_t> AesGcmKey::decrypt(const uint8_t* blob, size_t len, const std::string& aad) const {
    if (len < 28) throw std::runtime_error("ciphertext too short for AES-GCM");
    size_t ct_len = len - 28;
    std::vector<uint8_t> plain(ct_len);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = const_cast<PUCHAR>(blob);
    info.cbNonce = 12;
    info.pbTag = const_cast<PUCHAR>(blob + 12);
    info.cbTag = 16;
    if (!aad.empty()) {
        info.pbAuthData = reinterpret_cast<PUCHAR>(const_cast<char*>(aad.data()));
        info.cbAuthData = static_cast<ULONG>(aad.size());
    }

    ULONG written = 0;
    NTSTATUS st = BCryptDecrypt(
        static_cast<BCRYPT_KEY_HANDLE>(hkey_),
        ct_len > 0 ? const_cast<PUCHAR>(blob + 28) : nullptr,
        static_cast<ULONG>(ct_len),
        &info,
        nullptr,
        0,
        ct_len > 0 ? plain.data() : nullptr,
        static_cast<ULONG>(ct_len),
        &written,
        0);
    if (st < 0) throw std::runtime_error("AES-256-GCM authentication failed (wrong key or corrupted data)");
    plain.resize(written);
    return plain;
}

std::vector<uint8_t> aes_gcm_encrypt(
    const Key256& key,
    const uint8_t* plaintext,
    size_t len,
    const std::string& aad) {
    return AesGcmKey(key).encrypt(plaintext, len, aad);
}

std::vector<uint8_t> aes_gcm_decrypt(
    const Key256& key,
    const uint8_t* blob,
    size_t len,
    const std::string& aad) {
    return AesGcmKey(key).decrypt(blob, len, aad);
}

std::string generate_recovery_key() {
    static constexpr char ALPHABET[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // no 0/1/O/I
    auto raw = random_bytes(32);
    std::string chars;
    chars.reserve(52);
    uint32_t buffer = 0;
    int bits = 0;
    for (uint8_t b : raw) {
        buffer = (buffer << 8) | b;
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            chars.push_back(ALPHABET[(buffer >> bits) & 0x1F]);
        }
    }
    if (bits > 0) {
        chars.push_back(ALPHABET[(buffer << (5 - bits)) & 0x1F]);
    }
    std::string out = "AONI";
    for (size_t i = 0; i < chars.size(); i += 5) {
        out.push_back('-');
        out.append(chars.substr(i, 5));
    }
    return out;
}

std::string generate_uuid_v4() {
    auto b = random_bytes(16);
    b[6] = static_cast<uint8_t>((b[6] & 0x0F) | 0x40);
    b[8] = static_cast<uint8_t>((b[8] & 0x3F) | 0x80);
    std::string h = bytes_to_hex(b.data(), b.size());
    return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20, 12);
}

// ---- Windows Credential Manager ----

static std::wstring cred_target_name(const std::string& repo_id) {
    return L"AoniBackup:repo:" + utf8_to_wide(repo_id);
}

void WindowsCredentialStore::set_repo_key(const std::string& repo_id, const std::string& key) {
    std::lock_guard<std::mutex> lk(mu_);
    std::wstring target = cred_target_name(repo_id);
    std::wstring user = L"AoniBackup";
    CREDENTIALW cred{};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = target.data();
    cred.UserName = user.data();
    cred.CredentialBlobSize = static_cast<DWORD>(key.size());
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(key.data()));
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    if (!CredWriteW(&cred, 0)) {
        throw std::runtime_error("CredWriteW failed (error " + std::to_string(GetLastError()) + ")");
    }
}

std::string WindowsCredentialStore::get_repo_key(const std::string& repo_id) {
    std::lock_guard<std::mutex> lk(mu_);
    std::wstring target = cred_target_name(repo_id);
    PCREDENTIALW pcred = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &pcred)) {
        throw std::runtime_error("Key not found in Windows Credential Manager for repo '" + repo_id + "'");
    }
    std::string out(reinterpret_cast<const char*>(pcred->CredentialBlob), pcred->CredentialBlobSize);
    CredFree(pcred);
    return out;
}

void WindowsCredentialStore::delete_repo_key(const std::string& repo_id) {
    std::lock_guard<std::mutex> lk(mu_);
    std::wstring target = cred_target_name(repo_id);
    CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0);
}

// ---- MachineDpapiCredentialStore (shared Service + Desktop GUI) ----

namespace {
constexpr char kMachineVaultEntropy[] = "AoniBackup-MachineVault-v1";

std::string sanitize_key_filename(const std::string& repo_id) {
    std::string out;
    out.reserve(repo_id.size());
    for (unsigned char c : repo_id) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) out = "repo";
    return out;
}
} // namespace

MachineDpapiCredentialStore::MachineDpapiCredentialStore(std::filesystem::path vault_dir)
    : vault_dir_(std::move(vault_dir)) {}

std::filesystem::path MachineDpapiCredentialStore::default_vault_dir() {
    PWSTR prog_data = nullptr;
    std::filesystem::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &prog_data))) {
        base = std::filesystem::path(prog_data);
        CoTaskMemFree(prog_data);
    } else {
        base = std::filesystem::path(L"C:\\ProgramData");
    }
    return base / L"AoniBackup" / L"keys";
}

std::filesystem::path MachineDpapiCredentialStore::key_file_for(const std::string& repo_id) const {
    return vault_dir_ / utf8_to_wide(sanitize_key_filename(repo_id) + ".key");
}

void MachineDpapiCredentialStore::set_repo_key(const std::string& repo_id, const std::string& key) {
    std::lock_guard<std::mutex> lk(mu_);
    std::filesystem::create_directories(vault_dir_);

    DATA_BLOB in_blob{};
    in_blob.cbData = static_cast<DWORD>(key.size());
    in_blob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(key.data()));

    DATA_BLOB entropy{};
    entropy.cbData = static_cast<DWORD>(sizeof(kMachineVaultEntropy) - 1);
    entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kMachineVaultEntropy));

    DATA_BLOB out_blob{};
    if (!CryptProtectData(
            &in_blob, L"AoniBackup Repo Key", &entropy,
            nullptr, nullptr,
            CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN,
            &out_blob)) {
        throw std::runtime_error("CryptProtectData failed (error " + std::to_string(GetLastError()) + ")");
    }

    auto dst = key_file_for(repo_id);
    auto tmp = dst;
    tmp += L".tmp";
    {
        std::ofstream os(tmp, std::ios::binary | std::ios::trunc);
        if (!os) {
            LocalFree(out_blob.pbData);
            throw std::runtime_error("Failed to write machine key temp file");
        }
        os.write(reinterpret_cast<const char*>(out_blob.pbData), static_cast<std::streamsize>(out_blob.cbData));
        os.flush();
    }
    LocalFree(out_blob.pbData);

    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD err = GetLastError();
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        throw std::runtime_error("MoveFileExW failed for machine key (error " + std::to_string(err) + ")");
    }
}

std::string MachineDpapiCredentialStore::get_repo_key(const std::string& repo_id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto path = key_file_for(repo_id);
    std::ifstream is(path, std::ios::binary);
    if (!is) {
        throw std::runtime_error("Key not found in machine DPAPI vault for repo '" + repo_id + "'");
    }
    std::vector<BYTE> enc((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
    if (enc.empty()) {
        throw std::runtime_error("Empty machine DPAPI key file for repo '" + repo_id + "'");
    }

    DATA_BLOB in_blob{};
    in_blob.cbData = static_cast<DWORD>(enc.size());
    in_blob.pbData = enc.data();

    DATA_BLOB entropy{};
    entropy.cbData = static_cast<DWORD>(sizeof(kMachineVaultEntropy) - 1);
    entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kMachineVaultEntropy));

    DATA_BLOB out_blob{};
    if (!CryptUnprotectData(
            &in_blob, nullptr, &entropy,
            nullptr, nullptr,
            CRYPTPROTECT_UI_FORBIDDEN,
            &out_blob)) {
        throw std::runtime_error("CryptUnprotectData failed (error " + std::to_string(GetLastError()) + ")");
    }
    std::string out(reinterpret_cast<const char*>(out_blob.pbData), out_blob.cbData);
    SecureZeroMemory(out_blob.pbData, out_blob.cbData);
    LocalFree(out_blob.pbData);
    return out;
}

void MachineDpapiCredentialStore::delete_repo_key(const std::string& repo_id) {
    std::lock_guard<std::mutex> lk(mu_);
    std::error_code ec;
    std::filesystem::remove(key_file_for(repo_id), ec);
}

// ---- HybridCredentialStore ----

HybridCredentialStore::HybridCredentialStore(std::filesystem::path vault_dir)
    : machine_(std::move(vault_dir)) {}

void HybridCredentialStore::set_repo_key(const std::string& repo_id, const std::string& key) {
    machine_.set_repo_key(repo_id, key);
}

std::string HybridCredentialStore::get_repo_key(const std::string& repo_id) {
    try {
        return machine_.get_repo_key(repo_id);
    } catch (...) {
        return user_.get_repo_key(repo_id);
    }
}

void HybridCredentialStore::delete_repo_key(const std::string& repo_id) {
    machine_.delete_repo_key(repo_id);
    user_.delete_repo_key(repo_id);
}

std::unique_ptr<CredentialStore> create_default_credential_store() {
    if (is_running_as_service() || is_service_installed()) {
        return std::make_unique<HybridCredentialStore>();
    }
    return std::make_unique<WindowsCredentialStore>();
}

// ---- MemoryCredentialStore ----

void MemoryCredentialStore::set_repo_key(const std::string& repo_id, const std::string& key) {
    std::lock_guard<std::mutex> lk(mu_);
    map_[repo_id] = key;
}

std::string MemoryCredentialStore::get_repo_key(const std::string& repo_id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(repo_id);
    if (it == map_.end()) throw std::runtime_error("Key not found for repo '" + repo_id + "'");
    return it->second;
}

void MemoryCredentialStore::delete_repo_key(const std::string& repo_id) {
    std::lock_guard<std::mutex> lk(mu_);
    map_.erase(repo_id);
}

} // namespace aoni
