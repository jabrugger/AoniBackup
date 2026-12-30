#pragma once

#include "core/crypto.hpp"
#include "core/models.hpp"

#include <optional>
#include <string>

namespace aoni {

/// "\\server\share" for a UNC path; nullopt for local paths.
std::optional<std::string> share_root(const std::string& path);

/// Credential store entry holding the network password of a destination.
std::string net_password_id(const std::string& repo_id);

/// Authenticates this logon session against the share of `path`. Throws if Windows rejects it.
void connect_share(const std::string& path, const std::string& user, const std::string& password);

/// Connects with the destination's saved credentials; does nothing when it has none.
void ensure_destination_access(const RepositoryConfig& cfg, CredentialStore& creds);

} // namespace aoni
