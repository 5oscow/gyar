#pragma once

#include <chrono>
#include <functional>
#include <optional>
#include <string>

#include "absl/time/time.h"
#include "aim/common/simple_types.h"

namespace aim {

std::string EpochSecondsToString(i64 epoch_seconds);
std::string EpochSecondsToIsoDate(i64 micros, absl::TimeZone);

int IsoDateToEpochDays(std::string_view date_str);

i64 GetNowEpochMicros();
i64 GetNowEpochMillis();
i64 GetNowEpochSeconds();
i32 GetNowEpochMinutes();

constexpr inline float MicrosToSeconds(i64 micros) {
  return micros / 1000000.0f;
}

constexpr inline i64 SecondsToMicros(float seconds) {
  return seconds * 1000000;
}

std::string GetHowLongAgoStringFromEpochMicros(i64 start_epoch_micros, i64 end_epoch_micros);
std::string GetHowLongAgoStringFromEpochSeconds(i64 start_epoch_seconds, i64 end_epoch_seconds);

class Stopwatch {
 public:
  void Start();
  void Stop();

  bool IsRunning() {
    return running_;
  }

  std::chrono::steady_clock::duration GetElapsed() const;
  i64 GetElapsedMicros() const;
  float GetElapsedSeconds() const;

  void AddElapsedSeconds(float seconds);

 private:
  bool running_ = false;
  std::chrono::steady_clock::time_point start_time_;
  std::chrono::steady_clock::duration previously_elapsed_duration_{0};
};

}  // namespace aim
