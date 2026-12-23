#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace aoni {

using Key256 = std::array<uint8_t, 32>;

std::vector<uint8_t> random_bytes(size_t count);
std::string bytes_to_hex(const uint8_t* data, size_t len);
std::vector<uint8_t> hex_to_bytes(const std::string& hex);
std::string sha256_hex(const uint8_t* data, size_t len);
std::string sha256_hex(const std::string& s);

Key256 pbkdf2_sha256(const std::string& password, const std::vector<uint8_t>& salt, uint32_t iterations = 200000);

/// Reusable per-thread Windows CNG AES-256-GCM key handle (avoids per-chunk key alloc/free).
class AesGcmKey {
public:
    explicit AesGcmKey(const Key256& key);
    ~AesGcmKey();
    AesGcmKey(const AesGcmKey&) = delete;
    AesGcmKey& operator=(const AesGcmKey&) = delete;

    std::vector<uint8_t> encrypt(const uint8_t* plaintext, size_t len, const std::string& aad = "") const;
    std::vector<uint8_t> decrypt(const uint8_t* blob, size_t len, const std::string& aad = "") const;
private:
    void* hkey_ = nullptr;
};

/// AES-256-GCM encrypt via Windows CNG (hardware AES-NI).
/// Output format: [12-byte nonce][16-byte auth tag][ciphertext].
std::vector<uint8_t> aes_gcm_encrypt(
    const Key256& key,
    const uint8_t* plaintext,
    size_t len,
    const std::string& aad = "");

/// AES-256-GCM decrypt via Windows CNG. Throws std::runtime_error if tag verification fails.
std::vector<uint8_t> aes_gcm_decrypt(
    const Key256& key,
    const uint8_t* blob,
    size_t len,
    const std::string& aad = "");

std::string generate_recovery_key();
std::string generate_uuid_v4();

/// Credential storage abstraction (Windows Credential Manager in prod, in-memory in tests).
class CredentialStore {
public:
    virtual ~CredentialStore() = default;
    virtual void set_repo_key(const std::string& repo_id, const std::string& key) = 0;
    virtual std::string get_repo_key(const std::string& repo_id) = 0;
    virtual void delete_repo_key(const std::string& repo_id) = 0;
};

class WindowsCredentialStore final : public CredentialStore {
public:
    void set_repo_key(const std::string& repo_id, const std::string& key) override;
    std::string get_repo_key(const std::string& repo_id) override;
    void delete_repo_key(const std::string& repo_id) override;
private:
    std::mutex mu_;
};

/// Credential storage backed by Windows DPAPI (CRYPTPROTECT_LOCAL_MACHINE) under
/// `%ProgramData%\AoniBackup\keys` so both the Session 0 Windows Service (LocalSystem)
/// and the interactive desktop GUI can access encrypted repository keys seamlessly.
class MachineDpapiCredentialStore final : public CredentialStore {
public:
    explicit MachineDpapiCredentialStore(std::filesystem::path vault_dir);
    static std::filesystem::path default_vault_dir();

    void set_repo_key(const std::string& repo_id, const std::string& key) override;
    std::string get_repo_key(const std::string& repo_id) override;
    void delete_repo_key(const std::string& repo_id) override;

private:
    std::filesystem::path vault_dir_;
    std::mutex mu_;
    std::filesystem::path key_file_for(const std::string& repo_id) const;
};

/// Hybrid vault used when Windows Service mode is installed: writes to the shared
/// MachineDpapiCredentialStore and falls back to WindowsCredentialStore on reads
/// for repositories created before service installation.
class HybridCredentialStore final : public CredentialStore {
public:
    explicit HybridCredentialStore(std::filesystem::path vault_dir = MachineDpapiCredentialStore::default_vault_dir());

    void set_repo_key(const std::string& repo_id, const std::string& key) override;
    std::string get_repo_key(const std::string& repo_id) override;
    void delete_repo_key(const std::string& repo_id) override;

private:
    MachineDpapiCredentialStore machine_;
    WindowsCredentialStore user_;
};

/// Returns HybridCredentialStore when Windows Service mode is installed or active,
/// otherwise WindowsCredentialStore (100% compatible with standalone app mode).
std::unique_ptr<CredentialStore> create_default_credential_store();

class MemoryCredentialStore final : public CredentialStore {
public:
    void set_repo_key(const std::string& repo_id, const std::string& key) override;
    std::string get_repo_key(const std::string& repo_id) override;
    void delete_repo_key(const std::string& repo_id) override;
private:
    std::mutex mu_;
    std::unordered_map<std::string, std::string> map_;
};

} // namespace aoni
