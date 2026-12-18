#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

// Fixed-capacity CSV storage. The caller owns the memory; a full buffer drops
// complete records and counts them instead of growing or writing partial lines.
class PerfTraceBuffer {
 public:
  void reset(char* storage, size_t capacity) {
    this->storage = storage;
    this->capacity = capacity;
    clear();
  }

  void clear() {
    used = 0;
    records = 0;
    dropped = 0;
  }

  bool append(uint32_t uptimeMs, const char* event, uint32_t durationMs, int32_t detail) {
    if (!storage || !event || used >= capacity) {
      ++dropped;
      return false;
    }
    const int written = snprintf(storage + used, capacity - used, "%lu,%s,%lu,%ld\n", static_cast<unsigned long>(uptimeMs),
                                 event, static_cast<unsigned long>(durationMs), static_cast<long>(detail));
    if (written < 0 || static_cast<size_t>(written) >= capacity - used) {
      ++dropped;
      return false;
    }
    used += static_cast<size_t>(written);
    ++records;
    return true;
  }

  const char* data() const { return storage; }
  size_t size() const { return used; }
  size_t recordCount() const { return records; }
  uint32_t droppedCount() const { return dropped; }

 private:
  char* storage = nullptr;
  size_t capacity = 0;
  size_t used = 0;
  size_t records = 0;
  uint32_t dropped = 0;
};
