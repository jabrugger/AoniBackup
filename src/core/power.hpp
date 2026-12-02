#pragma once

namespace aoni {

/// RAII guard preventing Windows sleep during active backups.
class KeepAwake {
public:
    KeepAwake();
    ~KeepAwake();
    KeepAwake(const KeepAwake&) = delete;
    KeepAwake& operator=(const KeepAwake&) = delete;
};

} // namespace aoni
