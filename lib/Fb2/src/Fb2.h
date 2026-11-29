#pragma once

// FB2 book orchestration: converts a .fb2 into a synthetic EPUB inside the
// per-book cache directory and hands the stock reader pipeline that EPUB.
// The synthetic filename embeds the source size+mtime, so a changed book
// converts to a new file and the Epub-side cache keys change with it.

#include <cstdint>
#include <string>

class Fb2 {
 public:
  // Cache directory for this book: <cacheRoot>/fb2_<hash(path)>.
  static std::string cacheDirFor(const std::string& fb2Path, const std::string& cacheRoot);

  // Path of the synthetic EPUB for the current source fingerprint, or "" when
  // the book cannot be converted (*error carries the reason). The optional
  // progress callback fires only when a conversion actually runs (never on a
  // cache hit) and receives monotonic 0..100 percentages.
  static std::string ensureEpub(const std::string& fb2Path, const std::string& cacheRoot,
                                std::string* error = nullptr,
                                void (*progress)(void* ctx, uint8_t pct) = nullptr, void* progressCtx = nullptr);

  // The would-be synthetic EPUB path for the current source fingerprint,
  // WITHOUT an existence check. After a finished-book cache prune the
  // conversion itself may be gone while its Epub-side cache (progress,
  // covers, metadata) still answers for the book — cache-only lookups
  // (badge, home cover, sleep cover) must key off the expected path, not
  // the file.
  static std::string expectedEpubPath(const std::string& fb2Path, const std::string& cacheRoot);
};
