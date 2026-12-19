#pragma once

#include <cstdint>
#include <map>
#include <string>

// Opens each source at most once within the supplied screen-lifetime cache.
uint64_t readingSpeedSourceFileSize(const std::string& path, std::map<std::string, uint64_t>& fileSizes);

// Rebuilds and persists the speed cache from the two-month raw stats window.
// Returns zero when there are too few valid samples or the clock is untrusted.
uint64_t refreshReadingSpeedCache(std::map<std::string, uint64_t>& fileSizes);

// Returns the persisted speed without touching stats or source books. Only a
// missing cache (or one for a different percentile) triggers a recalculation.
uint64_t cachedOrCalculatedReadingSpeed(std::map<std::string, uint64_t>& fileSizes);
