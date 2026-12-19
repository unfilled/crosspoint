#include "ReadingSpeed.h"

#include <algorithm>
#include <cstdio>

namespace {
constexpr uint32_t MIN_SAMPLE_SECONDS = 60;
constexpr size_t MIN_SAMPLE_COUNT = 5;
constexpr uint16_t PROGRESS_COMPLETE_BP = 10000;
}  // namespace

bool makeReadingSpeedSample(const uint64_t fileSizeBytes, const uint32_t durationSec,
                            const uint16_t startProgressBp, const uint16_t endProgressBp, ReadingSpeedSample& out) {
  out = {};
  if (fileSizeBytes == 0 || durationSec < MIN_SAMPLE_SECONDS || endProgressBp >= PROGRESS_COMPLETE_BP ||
      endProgressBp <= startProgressBp) {
    return false;
  }
  out.bytesRead = fileSizeBytes * (endProgressBp - startProgressBp) / PROGRESS_COMPLETE_BP;
  out.durationSec = durationSec;
  return out.bytesRead > 0;
}

uint64_t readingSpeedPercentileMilliBps(const std::vector<ReadingSpeedSample>& samples, const uint8_t percentile) {
  if (percentile < 1 || percentile > 100 || samples.size() < MIN_SAMPLE_COUNT) return 0;

  std::vector<uint64_t> speeds;
  speeds.reserve(samples.size());
  for (const auto& sample : samples) {
    if (sample.bytesRead > 0 && sample.durationSec > 0) {
      speeds.push_back(sample.bytesRead * 1000 / sample.durationSec);
    }
  }
  if (speeds.size() < MIN_SAMPLE_COUNT) return 0;

  const size_t rank = (static_cast<size_t>(percentile) * speeds.size() + 99) / 100;
  std::nth_element(speeds.begin(), speeds.begin() + (rank - 1), speeds.end());
  return speeds[rank - 1];
}

bool readingSpeedRemainingSeconds(const uint64_t fileSizeBytes, const int progressPercent,
                                  const uint64_t speedMilliBps, uint64_t& secondsOut) {
  secondsOut = 0;
  if (fileSizeBytes == 0 || speedMilliBps == 0) return false;
  const int clampedProgress = std::clamp(progressPercent, 0, 100);
  const uint64_t remainingBytes = fileSizeBytes * (100 - clampedProgress) / 100;
  const uint64_t scaledBytes = remainingBytes * 1000;
  secondsOut = scaledBytes / speedMilliBps + (scaledBytes % speedMilliBps != 0 ? 1 : 0);
  return true;
}

bool formatReadingSpeedEta(const uint64_t fileSizeBytes, const int progressPercent, const uint64_t speedMilliBps,
                           std::string& out) {
  out.clear();
  if (progressPercent >= 100) return false;
  uint64_t seconds = 0;
  if (!readingSpeedRemainingSeconds(fileSizeBytes, progressPercent, speedMilliBps, seconds)) return false;
  if (seconds < 3600) {
    out = "<1 h";
    return true;
  }
  char buffer[24];
  snprintf(buffer, sizeof(buffer), "~%llu h", static_cast<unsigned long long>((seconds + 1800) / 3600));
  out = buffer;
  return true;
}
