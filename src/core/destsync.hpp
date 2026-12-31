#pragma once

#include "core/crypto.hpp"
#include "core/store.hpp"

#include <atomic>
#include <string>
#include <vector>

namespace aoni {

/// A run that reached some destination but not `dest_id`.
struct PendingSync {
    std::string run_id;
    std::string dest_id;
    bool confirm = false; // destinations were the only thing that failed
};

std::vector<PendingSync> pending_syncs(const Store& store, const std::string& task_id);
void add_pending_sync(Store& store, const std::string& task_id, const PendingSync& item);

/// Copies the missed runs of a task from a destination that has them. What cannot be reached
/// stays pending. Returns the number of snapshots copied.
size_t sync_pending_destinations(
    Store& store, CredentialStore& creds, const std::string& task_id,
    std::atomic<bool>* cancel_flag = nullptr);

/// Goes through every task even if one fails, then throws with what failed.
size_t sync_all_pending(Store& store, CredentialStore& creds, std::atomic<bool>* cancel_flag = nullptr);

} // namespace aoni
