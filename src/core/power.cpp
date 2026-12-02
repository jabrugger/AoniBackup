#include "core/power.hpp"

#include <windows.h>

namespace aoni {

KeepAwake::KeepAwake() {
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
}

KeepAwake::~KeepAwake() {
    SetThreadExecutionState(ES_CONTINUOUS);
}

} // namespace aoni
