#include "PerformanceTrace.h"

#include <Arduino.h>
#include <BoardConfig.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <freertos/semphr.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>

#include "PerfTraceBuffer.h"

namespace perftrace {
namespace {

constexpr char PERF_LOG_PATH[] = "/.crosspoint/perf.log";
constexpr size_t PSRAM_BUFFER_BYTES = 16 * 1024;
constexpr size_t INTERNAL_BUFFER_BYTES = 4 * 1024;

std::atomic<bool> enabled{false};
SemaphoreHandle_t traceMutex = nullptr;
HalMemory::PsramBuffer psramStorage;
std::unique_ptr<uint8_t[]> internalStorage;
PerfTraceBuffer buffer;

bool openLog(HalFile& file, bool truncate) {
  if (truncate) return Storage.openFileForWrite("PERF", PERF_LOG_PATH, file);
  file = Storage.open(PERF_LOG_PATH, O_RDWR | O_CREAT | O_APPEND);
  if (!file) LOG_ERR("PERF", "Cannot open %s", PERF_LOG_PATH);
  return static_cast<bool>(file);
}

void beginSessionLog(bool resetLog, size_t capacity) {
  HalFile file;
  if (!openLog(file, resetLog)) return;
  char header[192];
  const int length = snprintf(header, sizeof(header),
                              "# PERF_TRACE v1\n# session board=%s uptime_ms=%lu capacity=%u reset=%u\n"
                              "uptime_ms,event,duration_ms,detail\n",
                              BoardConfig::ACTIVE.name, millis(), static_cast<unsigned>(capacity), resetLog ? 1u : 0u);
  if (length > 0 && static_cast<size_t>(length) < sizeof(header)) {
    file.write(header, static_cast<size_t>(length));
  }
}

bool flushLocked() {
  if (buffer.size() == 0 && buffer.droppedCount() == 0) return true;
  const uint32_t startedAtMs = millis();
  HalFile file;
  if (!openLog(file, false)) return false;

  const size_t bytes = buffer.size();
  const size_t records = buffer.recordCount();
  const uint32_t dropped = buffer.droppedCount();
  const bool payloadWritten = file.write(buffer.data(), bytes) == bytes;
  file.flush();
  const uint32_t payloadWriteMs = millis() - startedAtMs;
  char footer[192];
  const int length = snprintf(footer, sizeof(footer),
                              "# dump uptime_ms=%lu records=%u dropped=%lu payload_bytes=%u payload_write_ms=%lu ok=%u\n",
                              millis(), static_cast<unsigned>(records), static_cast<unsigned long>(dropped),
                              static_cast<unsigned>(bytes), payloadWriteMs, payloadWritten ? 1u : 0u);
  const bool footerWritten = length > 0 && static_cast<size_t>(length) < sizeof(footer) &&
                             file.write(footer, static_cast<size_t>(length)) == static_cast<size_t>(length);
  file.flush();
  file.close();
  if (!payloadWritten || !footerWritten) {
    LOG_ERR("PERF", "Failed to dump trace (%u bytes)", static_cast<unsigned>(bytes));
    return false;
  }
  buffer.clear();
  return true;
}

void releaseStorage() {
  buffer.reset(nullptr, 0);
  psramStorage.reset();
  internalStorage.reset();
}

}  // namespace

bool isEnabled() { return enabled.load(std::memory_order_acquire); }

void setEnabled(const bool enable, const bool resetLog) {
  if (enable) {
    if (isEnabled()) return;
    traceMutex = xSemaphoreCreateMutex();
    if (!traceMutex) {
      LOG_ERR("PERF", "Cannot allocate trace mutex");
      return;
    }
    psramStorage = HalMemory::allocatePsram(PSRAM_BUFFER_BYTES);
    size_t capacity = PSRAM_BUFFER_BYTES;
    char* storage = reinterpret_cast<char*>(psramStorage.get());
    if (!storage) {
      capacity = INTERNAL_BUFFER_BYTES;
      internalStorage = makeUniqueNoThrow<uint8_t[]>(capacity);
      storage = reinterpret_cast<char*>(internalStorage.get());
    }
    if (!storage) {
      LOG_ERR("PERF", "Cannot allocate trace buffer (%u bytes)", static_cast<unsigned>(capacity));
      vSemaphoreDelete(traceMutex);
      traceMutex = nullptr;
      return;
    }
    buffer.reset(storage, capacity);
    beginSessionLog(resetLog, capacity);
    enabled.store(true, std::memory_order_release);
    return;
  }

  if (!traceMutex) return;
  enabled.store(false, std::memory_order_release);
  xSemaphoreTake(traceMutex, portMAX_DELAY);
  flushLocked();
  xSemaphoreGive(traceMutex);
  vSemaphoreDelete(traceMutex);
  traceMutex = nullptr;
  releaseStorage();
}

void record(const char* event, const uint32_t durationMs, const int32_t detail) {
  if (!isEnabled() || !traceMutex) return;
  xSemaphoreTake(traceMutex, portMAX_DELAY);
  if (isEnabled()) buffer.append(millis(), event, durationMs, detail);
  xSemaphoreGive(traceMutex);
}

void recordElapsed(const char* event, const uint32_t startedAtMs, const int32_t detail) {
  if (isEnabled()) record(event, millis() - startedAtMs, detail);
}

bool flush() {
  if (!traceMutex) return true;
  xSemaphoreTake(traceMutex, portMAX_DELAY);
  const bool result = flushLocked();
  xSemaphoreGive(traceMutex);
  return result;
}

Scope::Scope(const char* event, const int32_t detail) : detail(detail) {
  if (isEnabled()) {
    this->event = event;
    startedAtMs = millis();
  }
}

Scope::~Scope() {
  if (event) recordElapsed(event, startedAtMs, detail);
}

}  // namespace perftrace
