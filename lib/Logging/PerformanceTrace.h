#pragma once

#include <cstdint>

namespace perftrace {

bool isEnabled();
// resetLog should be true only for an explicit user start. Boot-time resume
// appends to the previous capture so a sleep dump survives the wake reset.
void setEnabled(bool enabled, bool resetLog = false);
void record(const char* event, uint32_t durationMs = 0, int32_t detail = 0);
void recordElapsed(const char* event, uint32_t startedAtMs, int32_t detail = 0);
bool flush();

class Scope {
 public:
  explicit Scope(const char* event, int32_t detail = 0);
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  const char* event = nullptr;
  uint32_t startedAtMs = 0;
  int32_t detail = 0;
};

}  // namespace perftrace

#define PERF_TRACE_CONCAT_INNER(a, b) a##b
#define PERF_TRACE_CONCAT(a, b) PERF_TRACE_CONCAT_INNER(a, b)
#define PERF_TRACE_SCOPE(event) PERF_TRACE_SCOPE_DETAIL(event, 0)
#define PERF_TRACE_SCOPE_DETAIL(event, detail) \
  perftrace::Scope PERF_TRACE_CONCAT(perfTraceScope_, __LINE__){event, detail}
