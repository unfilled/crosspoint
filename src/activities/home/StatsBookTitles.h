#pragma once

#include <string>
#include <vector>

// Resolves display titles for reading-stats book paths: the library index
// title (or name) when the index is already built, the path basename without
// extension otherwise. Rebuilding the index here would freeze the screen, so
// a missing index just means basename fallbacks. One chunked pass over the
// index resolves all paths at once — the cost is bounded by the library, not
// by the list. Output size == paths.size().
std::vector<std::string> resolveStatsBookTitles(const std::vector<std::string>& paths);
