#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace aim {

// Startup and shutdown timing. Set GYAR_BOOT_TRACE=1 to print each step, with the time since
// main() started, to stderr. Costs nothing when the variable is not set.
inline std::chrono::steady_clock::time_point BootTraceStart() {
  static const auto start = std::chrono::steady_clock::now();
  return start;
}

inline bool BootTraceEnabled() {
  static const bool enabled = std::getenv("GYAR_BOOT_TRACE") != nullptr;
  return enabled;
}

inline void BootTrace(const char* label) {
  if (!BootTraceEnabled()) {
    return;
  }
  double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                        BootTraceStart())
                  .count();
  std::fprintf(stderr, "[boot] %8.1f ms  %s\n", ms, label);
}

}  // namespace aim
