#include "aim/core/frame_trace.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>

#include "aim/core/display_clock.h"
#include "aim/graphics/present_timing.h"

namespace aim::trace {
namespace {

constexpr const char* kPhaseNames[kNumPhases] = {
    "tick_start", "raw_mouse",   "pump",         "events",   "window_size", "interface",
    "compositing", "pre_update", "update",       "should_render", "hud",    "imgui_render",
    "acquire_cmd", "acquire_swapchain", "prepare_draw", "draw_scene", "motion_blur", "submit",
    "gpu_wait",    "tick_rest",  "screen_stack", "capture",
};

struct Record {
  u64 start_ns = 0;
  u32 total_us = 0;
  u32 phase_us[kNumPhases] = {};
  u32 loops_since_last = 0;
  u32 max_skipped_loop_us = 0;
  u32 inputs = 0;
  // Render start minus the oldest / newest movement applied since the last drawn frame.
  u32 oldest_input_age_us = 0;
  u32 newest_input_age_us = 0;
  bool rendered = false;
  bool accumulated = false;
  // Where in the display's refresh the frame started (0..1), -1 when unknown.
  float refresh_phase = -1;
  double refresh_period_ms = 0;
};

void NotePhase(Record* r) {
  std::optional<DisplayTiming> timing = GetDisplayTiming();
  if (!timing) {
    return;
  }
  double x = (HostSeconds() - timing->vsync_seconds) / timing->period_seconds;
  r->refresh_phase = (float)(x - std::floor(x));
  r->refresh_period_ms = timing->period_seconds * 1000;
}

struct State {
  bool enabled = false;
  const char* path = nullptr;
  std::vector<Record> records;
  Record current;
  u64 last_mark_ns = 0;
  u64 phase_ns[kNumPhases] = {};
  // Since the last drawn frame.
  u32 loops_since_last = 0;
  u32 max_skipped_loop_us = 0;
  u32 inputs = 0;
  u64 oldest_input_ns = 0;
  u64 newest_input_ns = 0;
  u64 render_start_ns = 0;
  u64 total_loops = 0;
};

State& S() {
  static State* state = [] {
    auto* s = new State();
    const char* path = std::getenv("GYAR_FRAME_TRACE");
    if (path != nullptr && path[0] != '\0') {
      s->enabled = true;
      s->path = path;
      s->records.reserve(1 << 20);
    }
    return s;
  }();
  return *state;
}

}  // namespace

bool Enabled() {
  return S().enabled;
}

void BeginLoop() {
  State& s = S();
  if (!s.enabled) {
    return;
  }
  s.current = Record{};
  std::fill(std::begin(s.phase_ns), std::end(s.phase_ns), 0);
  s.current.start_ns = SDL_GetTicksNS();
  s.last_mark_ns = s.current.start_ns;
  s.render_start_ns = 0;
}

void Mark(Phase phase) {
  State& s = S();
  if (!s.enabled) {
    return;
  }
  u64 now = SDL_GetTicksNS();
  s.phase_ns[phase] += now - s.last_mark_ns;
  s.last_mark_ns = now;
}

void SetRendered() {
  State& s = S();
  if (!s.enabled) {
    return;
  }
  s.current.rendered = true;
  s.render_start_ns = SDL_GetTicksNS();
  NotePhase(&s.current);
}

void SetAccumulated() {
  State& s = S();
  if (!s.enabled) {
    return;
  }
  s.current.accumulated = true;
  NotePhase(&s.current);
}

void NoteInput(u64 timestamp_ns) {
  State& s = S();
  if (!s.enabled || timestamp_ns == 0) {
    return;
  }
  if (s.inputs == 0 || timestamp_ns < s.oldest_input_ns) {
    s.oldest_input_ns = timestamp_ns;
  }
  s.newest_input_ns = std::max(s.newest_input_ns, timestamp_ns);
  ++s.inputs;
}

void EndLoop() {
  State& s = S();
  if (!s.enabled) {
    return;
  }
  u64 now = SDL_GetTicksNS();
  Record& r = s.current;
  r.total_us = (u32)((now - r.start_ns) / 1000);
  ++s.total_loops;
  if (!r.rendered) {
    ++s.loops_since_last;
    s.max_skipped_loop_us = std::max(s.max_skipped_loop_us, r.total_us);
    if (r.total_us < 1000 && !r.accumulated) {
      return;
    }
  }
  for (int i = 0; i < kNumPhases; ++i) {
    r.phase_us[i] = (u32)(s.phase_ns[i] / 1000);
  }
  if (r.rendered) {
    r.loops_since_last = s.loops_since_last;
    r.max_skipped_loop_us = s.max_skipped_loop_us;
    r.inputs = s.inputs;
    if (s.inputs > 0) {
      r.oldest_input_age_us = (u32)((s.render_start_ns - std::min(s.render_start_ns, s.oldest_input_ns)) / 1000);
      r.newest_input_age_us = (u32)((s.render_start_ns - std::min(s.render_start_ns, s.newest_input_ns)) / 1000);
    }
    s.loops_since_last = 0;
    s.max_skipped_loop_us = 0;
    s.inputs = 0;
    s.oldest_input_ns = 0;
    s.newest_input_ns = 0;
  }
  if (s.records.size() < s.records.capacity()) {
    s.records.push_back(r);
  }
}

void Dump() {
  State& s = S();
  if (!s.enabled || s.records.empty()) {
    return;
  }
  FILE* f = std::fopen(s.path, "w");
  if (f == nullptr) {
    return;
  }
  std::fprintf(f, "start_ms,total_us,rendered,loops_since_last,max_skipped_loop_us,inputs,"
                  "oldest_input_age_us,newest_input_age_us,accumulated,refresh_phase,"
                  "refresh_period_ms");
  for (const char* name : kPhaseNames) {
    std::fprintf(f, ",%s", name);
  }
  std::fprintf(f, "\n");
  for (const Record& r : s.records) {
    std::fprintf(f, "%.3f,%u,%d,%u,%u,%u,%u,%u,%d,%.5f,%.6f", r.start_ns / 1e6, r.total_us,
                 r.rendered ? 1 : 0, r.loops_since_last, r.max_skipped_loop_us, r.inputs,
                 r.oldest_input_age_us, r.newest_input_age_us, r.accumulated ? 1 : 0,
                 r.refresh_phase, r.refresh_period_ms);
    for (u32 us : r.phase_us) {
      std::fprintf(f, ",%u", us);
    }
    std::fprintf(f, "\n");
  }
  std::fclose(f);
  std::fprintf(stderr, "frame trace: %zu records of %llu loops -> %s\n", s.records.size(),
               (unsigned long long)s.total_loops, s.path);
}

}  // namespace aim::trace
