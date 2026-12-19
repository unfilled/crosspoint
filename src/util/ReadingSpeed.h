#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct ReadingSpeedSample {
  uint64_t bytesRead = 0;
  uint32_t durationSec = 0;
};

// Builds one source-bytes-per-time sample. Very short sessions, backwards or
// empty progress, and sessions that reached the end do not describe ordinary
// reading speed and are excluded.
bool makeReadingSpeedSample(uint64_t fileSizeBytes, uint32_t durationSec, uint16_t startProgressBp,
                            uint16_t endProgressBp, ReadingSpeedSample& out);

// Nearest-rank percentile of per-session speeds, returned in milli-bytes per
// second to keep the calculation integer-only. Zero means unavailable: fewer
// than five valid samples, an invalid percentile, or a rounded zero speed.
uint64_t readingSpeedPercentileMilliBps(const std::vector<ReadingSpeedSample>& samples, uint8_t percentile);

// Estimates the remaining time from source-file bytes and the saved display
// percentage. The caller treats false as "no estimate" rather than zero time.
bool readingSpeedRemainingSeconds(uint64_t fileSizeBytes, int progressPercent, uint64_t speedMilliBps,
                                  uint64_t& secondsOut);

// Formats the remaining-time estimate as "~N h" (nearest hour), or "<1 h"
// below one hour. False means unavailable, including an already-finished book.
bool formatReadingSpeedEta(uint64_t fileSizeBytes, int progressPercent, uint64_t speedMilliBps, std::string& out);
