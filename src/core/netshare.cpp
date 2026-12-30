#include "core/netshare.hpp"

#include <windows.h>
#include <winnetwk.h>

#include <stdexcept>

namespace aoni {

std::optional<std::string> share_root(const std::string& path) {
    std::string p = path;
    for (auto& c : p) {
        if (c == '/') c = '\\';
    }
    if (!p.starts_with("\\\\") || p.starts_with("\\\\?\\") || p.starts_with("\\\\.\\")) return std::nullopt;
    const size_t server_end = p.find('\\', 2);
    if (server_end == std::string::npos || server_end == 2) return std::nullopt;
    const size_t share_end = p.find('\\', server_end + 1);
    const std::string root = p.substr(0, share_end);
    if (root.size() == server_end + 1) return std::nullopt;
    return root;
}

std::string net_password_id(const std::string& repo_id) {
    return "net-" + repo_id;
}

void connect_share(const std::string& path, const std::string& user, const std::string& password) {
    const auto root = share_root(path);
    if (!root) throw std::runtime_error("El usuario de red solo se usa con rutas \\\\servidor\\recurso");
    std::wstring remote = utf8_to_wide(*root);
    std::wstring wuser = utf8_to_wide(user);
    std::wstring wpass = utf8_to_wide(password);
    NETRESOURCEW res{};
    res.dwType = RESOURCETYPE_DISK;
    res.lpRemoteName = remote.data();
    const DWORD rc = WNetAddConnection2W(&res, wpass.c_str(), wuser.c_str(), CONNECT_TEMPORARY);
    SecureZeroMemory(wpass.data(), wpass.size() * sizeof(wchar_t));
    // Windows allows one identity per server and session: keep the connection that already exists.
    if (rc != NO_ERROR && rc != ERROR_SESSION_CREDENTIAL_CONFLICT && rc != ERROR_ALREADY_ASSIGNED) {
        throw std::runtime_error(
            "No se pudo conectar a " + *root + " con el usuario " + user + " (error " + std::to_string(rc) + ")");
    }
}

void ensure_destination_access(const RepositoryConfig& cfg, CredentialStore& creds) {
    if (cfg.net_user.empty()) return;
    std::string password = creds.get_repo_key(net_password_id(cfg.id));
    connect_share(cfg.path, cfg.net_user, password);
    SecureZeroMemory(password.data(), password.size());
}

} // namespace aoni
