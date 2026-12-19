#include "ReadingSpeedCache.h"

#include <HalStorage.h>
#include <TrustedTime.h>

#include <vector>

#include "CrossPointSettings.h"
#include "util/ReadingSpeed.h"
#include "util/ReadingStats.h"

uint64_t readingSpeedSourceFileSize(const std::string& path, std::map<std::string, uint64_t>& fileSizes) {
  auto [it, inserted] = fileSizes.emplace(path, 0);
  if (!inserted) return it->second;
  HalFile file;
  if (Storage.openFileForRead("SPEED", path.c_str(), file)) {
    it->second = file.fileSize();
    file.close();
  }
  return it->second;
}

uint64_t refreshReadingSpeedCache(std::map<std::string, uint64_t>& fileSizes) {
  const int64_t now = trustedtime::trustedNow();
  if (now <= 0) return 0;
  const int32_t tz = readingStatsTzOffsetSec(now);
  std::vector<ReadingSessionRecord> records;
  if (!READING_STATS_STORE.loadRawSessions(records)) return 0;

  const auto currentMonth = readingStatsLocalYearMonth(now, tz);
  const auto previousMonth = currentMonth.second == 1
                                 ? std::make_pair(static_cast<uint16_t>(currentMonth.first - 1), static_cast<uint8_t>(12))
                                 : std::make_pair(currentMonth.first, static_cast<uint8_t>(currentMonth.second - 1));
  std::vector<ReadingSpeedSample> samples;
  samples.reserve(records.size());
  for (const auto& record : records) {
    const auto month = readingStatsLocalYearMonth(record.startEpoch, tz);
    if (month != currentMonth && month != previousMonth) continue;
    ReadingSpeedSample sample;
    if (makeReadingSpeedSample(readingSpeedSourceFileSize(record.bookPath, fileSizes), record.durationSec,
                               record.startProgressBp, record.endProgressBp, sample)) {
      samples.push_back(sample);
    }
  }

  SETTINGS.readingSpeedCacheMilliBps = readingSpeedPercentileMilliBps(samples, SETTINGS.readingSpeedPercentile);
  SETTINGS.readingSpeedCachePercentile = SETTINGS.readingSpeedPercentile;
  SETTINGS.saveToFile();
  return SETTINGS.readingSpeedCacheMilliBps;
}

uint64_t cachedOrCalculatedReadingSpeed(std::map<std::string, uint64_t>& fileSizes) {
  if (SETTINGS.readingSpeedCachePercentile == SETTINGS.readingSpeedPercentile) {
    return SETTINGS.readingSpeedCacheMilliBps;
  }
  return refreshReadingSpeedCache(fileSizes);
}
