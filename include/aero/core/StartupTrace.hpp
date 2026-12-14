#pragma once

namespace aero::startup {

// The CLI installs this only on the loading thread. Libraries need no process
// metrics backend or clock reads when startup diagnostics are disabled.
inline thread_local void (*onStage)(const char*) = nullptr;

inline void Mark(const char* stage) {
    if (onStage) onStage(stage);
}

} // namespace aero::startup
