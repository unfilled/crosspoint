#include "StatsBookTitles.h"

#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <LibraryIndexFile.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>

std::vector<std::string> resolveStatsBookTitles(const std::vector<std::string>& paths) {
  std::vector<std::string> titles(paths.size());

  struct LibraryReader {
    library::LibraryIndexFile index;
    library::ClixRecord record;
  };
  auto libReader = makeUniqueNoThrow<LibraryReader>();
  if (libReader && !libReader->index.open(library::libraryIndexPath())) {
    libReader.reset();
  }
  const size_t lookupCount = std::min(paths.size(), library::LibraryIndexFile::MAX_IDENTITY_LOOKUPS);
  uint16_t ascRows[library::LibraryIndexFile::MAX_IDENTITY_LOOKUPS] = {};
  if (libReader && lookupCount > 0) {
    library::BookIdentity identities[library::LibraryIndexFile::MAX_IDENTITY_LOOKUPS];
    for (size_t i = 0; i < lookupCount; i++) {
      identities[i].pathHash = library::clixPathHash(paths[i].data(), paths[i].size());
      // Size is only a lookup prefilter; 0 (stat failed, e.g. the index handle
      // is the card's one open reader) falls back to hash-only matching.
      identities[i].fileSize = 0;
      HalFile file;
      if (Storage.openFileForRead("STATS", paths[i].c_str(), file)) {
        identities[i].fileSize = static_cast<uint32_t>(file.fileSize());
      }
    }
    if (!libReader->index.recentRowsFor(identities, lookupCount, ascRows)) {
      LOG_ERR("STATS", "library title lookup failed; falling back to file names");
      libReader.reset();
    }
  }

  for (size_t i = 0; i < paths.size(); i++) {
    std::string name;
    if (libReader && i < lookupCount && ascRows[i] != 0xFFFF) {
      const uint16_t ordinal = libReader->index.ordinalForRow(library::SortOrder::RecentAsc, ascRows[i]);
      if (ordinal != 0xFFFF && libReader->index.readRecord(ordinal, libReader->record) &&
          (!libReader->index.readTitle(libReader->record, name) || name.empty())) {
        libReader->index.readName(libReader->record, name);
      }
    }
    if (name.empty()) {
      // Basename without extension, exactly as the book sits on the card.
      const auto slash = paths[i].find_last_of('/');
      name = paths[i].substr(slash == std::string::npos ? 0 : slash + 1);
      const auto dot = name.rfind('.');
      if (dot != std::string::npos && dot > 0) name.resize(dot);
    }
    titles[i] = std::move(name);
  }
  return titles;
}
