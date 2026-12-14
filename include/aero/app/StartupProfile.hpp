#pragma once

#include "aero/core/StartupTrace.hpp"

#include <chrono>

namespace aero::app {

void BeginStartupProfile(std::chrono::steady_clock::time_point start);
void EndStartupProfile();

} // namespace aero::app
