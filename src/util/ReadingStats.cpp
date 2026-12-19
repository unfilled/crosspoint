#include "ReadingStats.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

namespace {

constexpr char STATS_PATH[] = "/.crosspoint/reading_stats.bin";
constexpr char STATS_TMP_PATH[] = "/.crosspoint/reading_stats.tmp";
constexpr char STATS_BAK_PATH[] = "/.crosspoint/reading_stats.bak";
constexpr uint32_t FORMAT_VERSION = 2;
constexpr uint32_t FORMAT_VERSION_V1 = 1;
constexpr size_t HEADER_BYTES = 8;       // "RSB1" + u32 version
constexpr size_t RECORD_FIXED = 20;      // fields below, little-endian
constexpr size_t RECORD_FOOTER = 12;     // "RSF1" + u32 bodyBytes + u32 crc32
constexpr uint16_t MAX_PATH_BYTES = 512;
constexpr size_t MAX_RECORD_BYTES = RECORD_FIXED + MAX_PATH_BYTES + RECORD_FOOTER;
constexpr size_t TAIL_WINDOW_BYTES = 2 * MAX_RECORD_BYTES;

// Monthly rollup store (RSM1, stats v2): one record per completed month.
constexpr char MONTHLY_PATH[] = "/.crosspoint/reading_stats_monthly.bin";
constexpr char MONTHLY_TMP_PATH[] = "/.crosspoint/reading_stats_monthly.tmp";
constexpr char MONTHLY_BAK_PATH[] = "/.crosspoint/reading_stats_monthly.bak";
constexpr uint32_t MONTHLY_FORMAT_VERSION = 2;    // v2: per-book finished flag
constexpr uint32_t MONTHLY_FORMAT_VERSION_V1 = 1;
constexpr size_t MONTHLY_RECORD_FIXED = 20;       // fields below, little-endian
constexpr size_t MONTHLY_BOOK_FIXED = 7;          // u32 seconds + u8 flags + u16 pathLen
constexpr size_t MONTHLY_BOOK_FIXED_V1 = 6;       // u32 seconds + u16 pathLen
constexpr uint8_t BOOK_FLAG_FINISHED = 0x01;
// A session counts as finishing its book when it ends at 100% (basis points).
constexpr uint16_t PROGRESS_BP_COMPLETE = 10000;

void putU16(uint8_t* p, const uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

void putU32(uint8_t* p, const uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

void putU64(uint8_t* p, const uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

uint16_t getU16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

uint32_t getU32(const uint8_t* p) {
  uint32_t v = 0;
  for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}

uint64_t getU64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}

uint32_t crc32Update(uint32_t crc, const uint8_t* data, const size_t size) {
  for (size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return crc;
}

uint32_t recordCrc(const uint8_t* fixed, const char* path, const size_t pathLen) {
  uint32_t crc = crc32Update(0xFFFFFFFFu, fixed, RECORD_FIXED);
  crc = crc32Update(crc, reinterpret_cast<const uint8_t*>(path), pathLen);
  return crc ^ 0xFFFFFFFFu;
}

// Writes the store header; false when the write itself failed.
bool writeHeader(HalFile& out) {
  uint8_t header[HEADER_BYTES] = {'R', 'S', 'B', '1', 0, 0, 0, 0};
  putU32(header + 4, FORMAT_VERSION);
  return out.write(header, sizeof(header)) == sizeof(header);
}

// Serializes one record; returns false when the path is over the on-disk cap.
bool writeRecord(HalFile& out, const ReadingSessionRecord& rec) {
  if (rec.bookPath.size() > MAX_PATH_BYTES) return false;
  uint8_t fixed[RECORD_FIXED];
  putU64(fixed, static_cast<uint64_t>(rec.startEpoch));
  putU32(fixed + 8, rec.durationSec);
  putU16(fixed + 12, rec.startProgressBp);
  putU16(fixed + 14, rec.endProgressBp);
  putU16(fixed + 16, static_cast<uint16_t>(rec.bookPath.size()));
  putU16(fixed + 18, 0);
  uint8_t footer[RECORD_FOOTER] = {'R', 'S', 'F', '1', 0, 0, 0, 0, 0, 0, 0, 0};
  putU32(footer + 4, static_cast<uint32_t>(RECORD_FIXED + rec.bookPath.size()));
  putU32(footer + 8, recordCrc(fixed, rec.bookPath.data(), rec.bookPath.size()));
  if (out.write(fixed, sizeof(fixed)) != sizeof(fixed)) return false;
  if (out.write(rec.bookPath.data(), rec.bookPath.size()) != rec.bookPath.size()) return false;
  return out.write(footer, sizeof(footer)) == sizeof(footer);
}

// Reads one record; false at EOF or on a torn/corrupt tail (the caller treats
// both as end-of-data, so a half-written append is simply dropped).
bool readRecord(HalFile& in, ReadingSessionRecord& rec, const uint32_t version) {
  uint8_t fixed[RECORD_FIXED];
  if (in.read(fixed, sizeof(fixed)) != static_cast<int>(sizeof(fixed))) return false;
  const uint16_t pathLen = getU16(fixed + 16);
  if (pathLen == 0 || pathLen > MAX_PATH_BYTES) return false;
  char path[MAX_PATH_BYTES + 1];
  if (in.read(path, pathLen) != pathLen) return false;
  path[pathLen] = '\0';
  if (version == FORMAT_VERSION) {
    uint8_t footer[RECORD_FOOTER];
    if (in.read(footer, sizeof(footer)) != static_cast<int>(sizeof(footer)) ||
        std::memcmp(footer, "RSF1", 4) != 0 ||
        getU32(footer + 4) != RECORD_FIXED + pathLen ||
        getU32(footer + 8) != recordCrc(fixed, path, pathLen)) {
      return false;
    }
  }
  rec.startEpoch = static_cast<int64_t>(getU64(fixed));
  rec.durationSec = getU32(fixed + 8);
  rec.startProgressBp = getU16(fixed + 12);
  rec.endProgressBp = getU16(fixed + 14);
  rec.bookPath.assign(path, pathLen);
  return true;
}

bool readHeader(HalFile& in, uint32_t& version) {
  uint8_t header[HEADER_BYTES];
  if (in.read(header, sizeof(header)) != static_cast<int>(sizeof(header)) ||
      std::memcmp(header, "RSB1", 4) != 0) {
    return false;
  }
  version = getU32(header + 4);
  return version == FORMAT_VERSION || version == FORMAT_VERSION_V1;
}

// Finds the newest CRC-valid record in a bounded tail window. Two maximum-size
// records suffice to retain the last complete record before any torn append.
bool findValidTail(HalFile& in, const size_t fileSize, size_t& validEnd) {
  if (fileSize == HEADER_BYTES) {
    validEnd = HEADER_BYTES;
    return true;
  }
  const size_t windowBytes = std::min(fileSize - HEADER_BYTES, TAIL_WINDOW_BYTES);
  const size_t windowStart = fileSize - windowBytes;
  auto window = makeUniqueNoThrow<uint8_t[]>(windowBytes);
  if (!window) {
    LOG_ERR("STATS", "cannot allocate %u-byte tail buffer", static_cast<unsigned>(windowBytes));
    return false;
  }
  if (!in.seekSet(windowStart) || in.read(window.get(), windowBytes) != static_cast<int>(windowBytes) ||
      windowBytes < RECORD_FOOTER) {
    return false;
  }
  for (size_t footerPos = windowBytes - RECORD_FOOTER;; --footerPos) {
    const uint8_t* footer = window.get() + footerPos;
    if (std::memcmp(footer, "RSF1", 4) == 0) {
      const uint32_t bodyBytes = getU32(footer + 4);
      if (bodyBytes > RECORD_FIXED && bodyBytes <= RECORD_FIXED + MAX_PATH_BYTES && bodyBytes <= footerPos &&
          windowStart + footerPos - bodyBytes >= HEADER_BYTES) {
        const uint8_t* body = footer - bodyBytes;
        const uint16_t pathLen = getU16(body + 16);
        if (pathLen > 0 && bodyBytes == RECORD_FIXED + pathLen &&
            getU32(footer + 8) == recordCrc(body, reinterpret_cast<const char*>(body + RECORD_FIXED), pathLen)) {
          validEnd = windowStart + footerPos + RECORD_FOOTER;
          return true;
        }
      }
    }
    if (footerPos == 0) break;
  }
  return false;
}

// A missing main file with a surviving backup is the state left by a power
// cut between the two renames below. Never create a fresh store over it.
bool recoverStoreBackup(const char* path, const char* backupPath) {
  if (Storage.exists(path) || !Storage.exists(backupPath)) return true;
  if (!Storage.rename(backupPath, path)) {
    LOG_ERR("STATS", "cannot recover backup store: %s", backupPath);
    return false;
  }
  LOG_DBG("STATS", "recovered backup store: %s", backupPath);
  return true;
}

// Keep the previous complete store until the new temp file is in place. FAT
// rename cannot overwrite, so the old file temporarily lives under .bak.
bool replaceStoreFile(const char* tmpPath, const char* path, const char* backupPath) {
  if (!recoverStoreBackup(path, backupPath)) {
    Storage.remove(tmpPath);
    return false;
  }
  if (Storage.exists(path)) {
    if (Storage.exists(backupPath) && !Storage.remove(backupPath)) {
      LOG_ERR("STATS", "cannot remove stale backup store: %s", backupPath);
      Storage.remove(tmpPath);
      return false;
    }
    if (!Storage.rename(path, backupPath)) {
      LOG_ERR("STATS", "cannot back up store: %s", path);
      Storage.remove(tmpPath);
      return false;
    }
  }
  if (!Storage.rename(tmpPath, path)) {
    LOG_ERR("STATS", "cannot promote temp store: %s", tmpPath);
    if (Storage.exists(backupPath) && !Storage.exists(path) && !Storage.rename(backupPath, path)) {
      LOG_ERR("STATS", "backup retained for next recovery: %s", backupPath);
    }
    return false;
  }
  // The new main file is authoritative even if stale-backup cleanup fails.
  if (Storage.exists(backupPath) && !Storage.remove(backupPath)) {
    LOG_ERR("STATS", "cannot remove committed backup store: %s", backupPath);
  }
  return true;
}

// Full stream-rewrite through a temp file (one fixed/path buffer live at a
// time). Used by updatePath and as the addSession fallback for a foreign or
// corrupt store; stopping at the first unreadable record also drops a torn
// tail. `append` is written after the copied records; renameFrom/renameTo
// re-point a book path. Both input versions are accepted; output is current.
bool rewriteStore(const ReadingSessionRecord* append, const char* renameFrom, const char* renameTo) {
  if (!recoverStoreBackup(STATS_PATH, STATS_BAK_PATH)) return false;
  HalFile in;
  const bool haveOld = Storage.openFileForRead("STATS", STATS_PATH, in);
  HalFile out;
  if (!Storage.openFileForWrite("STATS", STATS_TMP_PATH, out)) {
    LOG_ERR("STATS", "cannot open temp store");
    if (in) in.close();
    return false;
  }
  bool ok = writeHeader(out);
  if (haveOld) {
    uint32_t version = 0;
    if (!readHeader(in, version)) {
      LOG_ERR("STATS", "unknown store format, starting fresh");
    } else {
      ReadingSessionRecord rec;
      while (readRecord(in, rec, version)) {
        if (renameFrom && rec.bookPath == renameFrom) rec.bookPath = renameTo;
        if (!writeRecord(out, rec)) {
          ok = false;
          break;
        }
      }
    }
    in.close();
  }
  if (ok && append && !writeRecord(out, *append)) ok = false;
  if (!out.close()) {
    LOG_ERR("STATS", "cannot close temp store");
    ok = false;
  }
  if (!ok) {
    Storage.remove(STATS_TMP_PATH);
    return false;
  }
  return replaceStoreFile(STATS_TMP_PATH, STATS_PATH, STATS_BAK_PATH);
}

// Writes `records` as the whole store via a recoverable temp+rename swap.
bool writeStoreRecords(const std::vector<ReadingSessionRecord>& records) {
  if (!recoverStoreBackup(STATS_PATH, STATS_BAK_PATH)) return false;
  HalFile out;
  if (!Storage.openFileForWrite("STATS", STATS_TMP_PATH, out)) {
    LOG_ERR("STATS", "cannot open temp store");
    return false;
  }
  bool ok = writeHeader(out);
  for (const auto& rec : records) {
    if (ok && !writeRecord(out, rec)) ok = false;
  }
  if (!out.close()) {
    LOG_ERR("STATS", "cannot close compacted temp store");
    ok = false;
  }
  if (!ok) {
    Storage.remove(STATS_TMP_PATH);
    return false;
  }
  return replaceStoreFile(STATS_TMP_PATH, STATS_PATH, STATS_BAK_PATH);
}

// Compaction trigger: the store must be past this many records, and merging
// must remove at least a quarter of them.
constexpr size_t COMPACT_MIN_RECORDS = 150;
constexpr size_t COMPACT_SAVINGS_DIV = 4;

// Merges sessions of the same book on the same local day into one record
// (summed duration; first start / last end progress; first-occurrence order).
// Every aggregated figure — day buckets, week/month, streak, per-book totals —
// is a per-(day, book) sum, so the summary is identical except the session
// count. On success `records` is replaced with the merged set so the caller
// aggregates exactly what the file now holds.
bool compactStore(std::vector<ReadingSessionRecord>& records, const int32_t tzOffsetSec) {
  if (records.size() <= COMPACT_MIN_RECORDS) return false;

  std::vector<ReadingSessionRecord> merged;
  std::map<std::pair<int32_t, std::string>, size_t> index;  // (day, path) -> merged row
  for (const auto& rec : records) {
    const auto key = std::make_pair(readingStatsLocalDayIndex(rec.startEpoch, tzOffsetSec), rec.bookPath);
    const auto [it, inserted] = index.emplace(key, merged.size());
    if (inserted) {
      merged.push_back(rec);
    } else {
      auto& row = merged[it->second];
      row.durationSec += rec.durationSec;
      row.endProgressBp = rec.endProgressBp;
    }
  }

  if (merged.size() > records.size() - records.size() / COMPACT_SAVINGS_DIV) return false;

  if (!writeStoreRecords(merged)) return false;
  LOG_DBG("STATS", "compacted store: %u -> %u records", static_cast<unsigned>(records.size()),
          static_cast<unsigned>(merged.size()));
  records.swap(merged);
  return true;
}

int32_t localDayIndex(const int64_t epoch, const int32_t tzOffsetSec) {
  return readingStatsLocalDayIndex(epoch, tzOffsetSec);
}

// Local (year, month) of an epoch — the shared header inline.
std::pair<uint16_t, uint8_t> localYearMonth(const int64_t epoch, const int32_t tzOffsetSec) {
  return readingStatsLocalYearMonth(epoch, tzOffsetSec);
}

// Stats v2 rollover: folds raw records of months older than the previous
// one into the RSM1 rollup store and rewrites the raw store without them
// (raw data covers the current and previous month only — the rollup file
// carries the history). Runs from loadSummary, so the once-a-month cost is
// paid with the same load that used to compact. `rollups` is the freshly
// loaded rollup list (in/out): it is updated only when the rollover fully
// commits, so the caller never aggregates rollups whose write failed (that
// would double-count against the still-present raw rows). Idempotent: a
// month already present in the rollup store is never merged again — its raw
// rows are just dropped. That trades a theoretical clock-set-backwards loss
// for guaranteed no-double-count when the raw-store rewrite fails after the
// rollup write. Other failures leave the stores untouched as far as
// possible; the rollover then retries on the next load.
void rolloverCompletedMonths(std::vector<ReadingSessionRecord>& records,
                             std::vector<ReadingStatsMonthRollup>& rollups, const int64_t nowEpoch,
                             const int32_t tzOffsetSec) {
  if (nowEpoch <= 0) return;  // wall clock not trusted: no month boundary
  const auto [curYear, curMonth] = localYearMonth(nowEpoch, tzOffsetSec);
  const uint16_t prevYear = curMonth == 1 ? curYear - 1 : curYear;
  const uint8_t prevMonth = curMonth == 1 ? 12 : curMonth - 1;

  auto isOld = [&](const int64_t epoch) {
    const auto [y, m] = localYearMonth(epoch, tzOffsetSec);
    return y < prevYear || (y == prevYear && m < prevMonth);
  };
  std::set<std::pair<uint16_t, uint8_t>> oldMonths;
  for (const auto& rec : records) {
    if (isOld(rec.startEpoch)) oldMonths.insert(localYearMonth(rec.startEpoch, tzOffsetSec));
  }
  if (oldMonths.empty()) return;

  // Working copy: published to the caller only when the rollover commits.
  std::vector<ReadingStatsMonthRollup> updated = rollups;
  bool rollupsChanged = false;
  for (const auto& [y, m] : oldMonths) {
    const auto existing = std::find_if(updated.begin(), updated.end(),
                                       [&](const ReadingStatsMonthRollup& r) { return r.year == y && r.month == m; });
    if (existing != updated.end()) {
      LOG_DBG("STATS", "month %u-%02u already rolled up, dropping raw rows", y, m);
      continue;
    }
    updated.push_back(buildMonthRollup(records, y, m, tzOffsetSec));
    rollupsChanged = true;
  }
  if (rollupsChanged) {
    std::sort(updated.begin(), updated.end(), [](const ReadingStatsMonthRollup& a, const ReadingStatsMonthRollup& b) {
      return a.year != b.year ? a.year < b.year : a.month < b.month;
    });
    // Rollup first: if this write fails the raw store stays untouched and
    // the rollover retries next load.
    if (!ReadingStatsStore::getInstance().storeMonthRollups(updated)) return;
  }

  std::vector<ReadingSessionRecord> kept;
  kept.reserve(records.size());
  for (const auto& rec : records) {
    if (!isOld(rec.startEpoch)) kept.push_back(rec);
  }
  if (!writeStoreRecords(kept)) {
    LOG_ERR("STATS", "cannot drop rolled-up raw rows");  // harmless: skipped on the next load
    return;
  }
  LOG_DBG("STATS", "rolled up %u months, raw rows %u -> %u", static_cast<unsigned>(oldMonths.size()),
          static_cast<unsigned>(records.size()), static_cast<unsigned>(kept.size()));
  records.swap(kept);
  rollups.swap(updated);
}

bool readRawRecords(std::vector<ReadingSessionRecord>& recordsOut) {
  recordsOut.clear();
  HalFile in;
  if (!Storage.openFileForRead("STATS", STATS_PATH, in)) return false;
  uint32_t version = 0;
  if (readHeader(in, version)) {
    ReadingSessionRecord rec;
    while (readRecord(in, rec, version)) recordsOut.push_back(std::move(rec));
  } else {
    LOG_ERR("STATS", "unknown store format, ignoring");
  }
  in.close();
  return true;
}

bool hasRecordsBeforeRawWindow(const std::vector<ReadingSessionRecord>& records, const int64_t nowEpoch,
                               const int32_t tzOffsetSec) {
  if (nowEpoch <= 0) return false;
  const auto [curYear, curMonth] = localYearMonth(nowEpoch, tzOffsetSec);
  const uint16_t prevYear = curMonth == 1 ? curYear - 1 : curYear;
  const uint8_t prevMonth = curMonth == 1 ? 12 : curMonth - 1;
  for (const auto& rec : records) {
    const auto [y, m] = localYearMonth(rec.startEpoch, tzOffsetSec);
    if (y < prevYear || (y == prevYear && m < prevMonth)) return true;
  }
  return false;
}

// Home needs only month masks to extend the current streak. Skip every book
// path instead of allocating the complete multi-year history on each entry.
bool loadMonthRollupHeaders(std::vector<ReadingStatsMonthRollup>& out) {
  out.clear();
  if (!recoverStoreBackup(MONTHLY_PATH, MONTHLY_BAK_PATH)) return false;
  HalFile in;
  if (!Storage.openFileForRead("STATS", MONTHLY_PATH, in)) return false;
  const size_t size = in.size();
  auto invalid = [&]() {
    in.close();
    out.clear();
    LOG_ERR("STATS", "unknown monthly rollup format, ignoring");
    return false;
  };

  uint8_t header[HEADER_BYTES];
  if (in.read(header, sizeof(header)) != static_cast<int>(sizeof(header)) ||
      std::memcmp(header, "RSM1", 4) != 0) {
    return invalid();
  }
  const uint32_t version = getU32(header + 4);
  if (version != MONTHLY_FORMAT_VERSION && version != MONTHLY_FORMAT_VERSION_V1) return invalid();
  const size_t bookFixed = version == MONTHLY_FORMAT_VERSION_V1 ? MONTHLY_BOOK_FIXED_V1 : MONTHLY_BOOK_FIXED;

  size_t pos = HEADER_BYTES;
  std::vector<ReadingStatsMonthRollup> parsed;
  parsed.reserve(24);
  while (pos < size) {
    uint8_t fixed[MONTHLY_RECORD_FIXED];
    if (size - pos < sizeof(fixed) || in.read(fixed, sizeof(fixed)) != static_cast<int>(sizeof(fixed))) {
      return invalid();
    }
    ReadingStatsMonthRollup r;
    r.year = getU16(fixed);
    r.month = fixed[2];
    r.totalSeconds = getU32(fixed + 4);
    r.sessionCount = getU32(fixed + 8);
    r.dayMask = getU32(fixed + 12);
    r.maxStreakDays = getU16(fixed + 16);
    const uint16_t bookCount = getU16(fixed + 18);
    pos += sizeof(fixed);
    if (r.month < 1 || r.month > 12) return invalid();

    for (uint16_t i = 0; i < bookCount; ++i) {
      uint8_t book[MONTHLY_BOOK_FIXED];
      if (size - pos < bookFixed || in.read(book, bookFixed) != static_cast<int>(bookFixed)) return invalid();
      const uint16_t pathLen = getU16(book + bookFixed - 2);
      pos += bookFixed;
      if (pathLen == 0 || pathLen > MAX_PATH_BYTES || size - pos < pathLen || !in.seekCur(pathLen)) {
        return invalid();
      }
      pos += pathLen;
    }
    parsed.push_back(std::move(r));
  }
  in.close();
  out.swap(parsed);
  return true;
}

}  // namespace

ReadingStatsSummary aggregateReadingStats(const std::vector<ReadingSessionRecord>& records, const int64_t nowEpoch,
                                          const int32_t tzOffsetSec) {
  ReadingStatsSummary summary;
  if (nowEpoch <= 0) return summary;

  const int32_t today = localDayIndex(nowEpoch, tzOffsetSec);
  constexpr int DAY_COUNT = 14;
  summary.days.resize(DAY_COUNT);
  for (int i = 0; i < DAY_COUNT; ++i) summary.days[i].dayIndex = today - (DAY_COUNT - 1 - i);

  std::map<std::string, ReadingStatsBook> byBook;
  // Dashboard buckets (this fork): month grid and per-book-today, both keyed
  // by local day index. dayIndex counts local days since the epoch, so the
  // 1st of the month is today - (local day-of-month - 1); the month length
  // comes from the usual month table with a leap-year rule for February.
  {
    const time_t shiftedNow = nowEpoch + tzOffsetSec;  // gmtime of this == local wall clock
    struct tm localNow {};
    gmtime_r(&shiftedNow, &localNow);
    static constexpr int MONTH_LEN[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const int month0 = localNow.tm_mon;
    int monthLen = MONTH_LEN[month0];
    if (month0 == 1) {
      const int year = localNow.tm_year + 1900;
      const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
      monthLen = leap ? 29 : 28;
    }
    const int32_t monthStart = today - (localNow.tm_mday - 1);
    summary.monthDays.resize(monthLen);
    for (int i = 0; i < monthLen; ++i) summary.monthDays[i].dayIndex = monthStart + i;
  }

  std::map<std::string, uint32_t> todayByBook;  // per-book seconds today (dashboard card)

  std::set<std::string> finishedPaths;  // books with a window session at 100%
  for (const auto& rec : records) {
    ++summary.sessions;
    summary.totalSeconds += rec.durationSec;
    auto& book = byBook[rec.bookPath];
    if (rec.endProgressBp >= PROGRESS_BP_COMPLETE) {
      finishedPaths.insert(rec.bookPath);
      book.finished = true;
    }
    if (book.path.empty()) book.path = rec.bookPath;
    book.seconds += rec.durationSec;
    ++book.sessions;

    const int32_t day = localDayIndex(rec.startEpoch, tzOffsetSec);
    const int age = today - day;
    // The month grid is month-scoped, not 14-day-scoped: it must see records
    // older than the summary window or a long streak shows empty cells for
    // month days beyond day 14 back.
    for (auto& md : summary.monthDays) {
      if (md.dayIndex == day) {
        md.seconds += rec.durationSec;
        break;
      }
    }
    if (age < 0 || age >= DAY_COUNT) continue;
    summary.days[DAY_COUNT - 1 - age].seconds += rec.durationSec;
    if (age == 0) {
      summary.todaySeconds += rec.durationSec;
      todayByBook[rec.bookPath] += rec.durationSec;
    }
    if (age < 7) summary.weekSeconds += rec.durationSec;
  }

  // Streak: consecutive local days with reading, counting back from today;
  // when today has no reading yet the streak through yesterday still counts
  // (the day is not over). Computed from ALL records — uncapped, so a streak
  // spanning multiple months reads true (unlike the 14-day summary window).
  {
    std::set<int32_t> readingDays;
    for (const auto& r : records) readingDays.insert(localDayIndex(r.startEpoch, tzOffsetSec));
    int day = today;
    if (readingDays.count(day) == 0) --day;  // today not started yet: count through yesterday
    int streak = 0;
    while (readingDays.count(day) > 0) {
      ++streak;
      --day;
    }
    summary.streakDays = static_cast<uint16_t>(streak);
  }

  summary.todayBooks.reserve(todayByBook.size());
  for (auto& [path, seconds] : todayByBook) summary.todayBooks.push_back({path, seconds});
  std::sort(summary.todayBooks.begin(), summary.todayBooks.end(),
            [](const ReadingStatsBookToday& a, const ReadingStatsBookToday& b) { return a.seconds > b.seconds; });

  summary.distinctBooks = static_cast<uint32_t>(byBook.size());
  summary.finishedBooks = static_cast<uint32_t>(finishedPaths.size());
  summary.books.reserve(byBook.size());
  for (auto& [path, book] : byBook) summary.books.push_back(std::move(book));
  std::sort(summary.books.begin(), summary.books.end(), [](const ReadingStatsBook& a, const ReadingStatsBook& b) {
    if (a.seconds != b.seconds) return a.seconds > b.seconds;
    return a.path < b.path;
  });
  const size_t topCount = summary.books.size() < 10 ? summary.books.size() : 10;
  summary.topBooks.assign(summary.books.begin(), summary.books.begin() + static_cast<std::ptrdiff_t>(topCount));
  return summary;
}

std::vector<uint8_t> serializeMonthRollups(const std::vector<ReadingStatsMonthRollup>& rollups) {
  std::vector<uint8_t> out;
  auto put16 = [&out](const uint16_t v) {
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
  };
  auto put32 = [&out](const uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  const uint8_t magic[4] = {'R', 'S', 'M', '1'};
  out.insert(out.end(), magic, magic + 4);
  put32(MONTHLY_FORMAT_VERSION);
  for (const auto& r : rollups) {
    put16(r.year);
    out.push_back(r.month);
    out.push_back(0);  // reserved
    put32(r.totalSeconds);
    put32(r.sessionCount);
    put32(r.dayMask);
    const uint16_t bookCount =
        static_cast<uint16_t>(r.books.size() > 0xFFFF ? 0xFFFF : r.books.size());
    put16(r.maxStreakDays);
    put16(bookCount);
    for (size_t i = 0; i < bookCount; ++i) {
      const auto& b = r.books[i];
      put32(b.seconds);
      out.push_back(b.finished ? BOOK_FLAG_FINISHED : static_cast<uint8_t>(0));
      const uint16_t pathLen =
          static_cast<uint16_t>(b.path.size() > MAX_PATH_BYTES ? MAX_PATH_BYTES : b.path.size());
      put16(pathLen);
      out.insert(out.end(), b.path.data(), b.path.data() + pathLen);
    }
  }
  return out;
}

bool parseMonthRollups(const uint8_t* data, const size_t size, std::vector<ReadingStatsMonthRollup>& out) {
  out.clear();
  if (data == nullptr || size < HEADER_BYTES) return false;
  const uint32_t version = std::memcmp(data, "RSM1", 4) == 0 ? getU32(data + 4) : 0;
  if (version != MONTHLY_FORMAT_VERSION && version != MONTHLY_FORMAT_VERSION_V1) return false;
  const size_t bookFixed = version == MONTHLY_FORMAT_VERSION_V1 ? MONTHLY_BOOK_FIXED_V1 : MONTHLY_BOOK_FIXED;
  size_t pos = HEADER_BYTES;
  std::vector<ReadingStatsMonthRollup> parsed;
  while (pos < size) {
    if (size - pos < MONTHLY_RECORD_FIXED) return false;
    ReadingStatsMonthRollup r;
    r.year = getU16(data + pos);
    r.month = data[pos + 2];  // data[pos + 3] is reserved
    r.totalSeconds = getU32(data + pos + 4);
    r.sessionCount = getU32(data + pos + 8);
    r.dayMask = getU32(data + pos + 12);
    r.maxStreakDays = getU16(data + pos + 16);
    const uint16_t bookCount = getU16(data + pos + 18);
    pos += MONTHLY_RECORD_FIXED;
    if (r.month < 1 || r.month > 12) return false;
    for (uint16_t i = 0; i < bookCount; ++i) {
      if (size - pos < bookFixed) return false;
      ReadingStatsMonthBook b;
      b.seconds = getU32(data + pos);
      // v1 has no flags byte: those books read as not-finished (unrecoverable).
      if (version != MONTHLY_FORMAT_VERSION_V1) b.finished = (data[pos + 4] & BOOK_FLAG_FINISHED) != 0;
      const uint16_t pathLen = getU16(data + pos + bookFixed - 2);
      pos += bookFixed;
      if (pathLen == 0 || pathLen > MAX_PATH_BYTES || size - pos < pathLen) return false;
      b.path.assign(reinterpret_cast<const char*>(data + pos), pathLen);
      pos += pathLen;
      r.books.push_back(std::move(b));
    }
    parsed.push_back(std::move(r));
  }
  out.swap(parsed);
  return true;
}

uint8_t readingStatsDaysInMonth(const uint16_t year, const uint8_t month) {
  static constexpr uint8_t MONTH_LEN[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month < 1 || month > 12) return 0;
  if (month == 2) {
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return leap ? 29 : 28;
  }
  return MONTH_LEN[month - 1];
}

uint16_t readingStatsMaxStreakFromMask(const uint32_t dayMask, const uint8_t daysInMonth) {
  uint16_t best = 0;
  uint16_t run = 0;
  for (uint8_t i = 0; i < daysInMonth; ++i) {
    if (dayMask & (1u << i)) {
      ++run;
      if (run > best) best = run;
    } else {
      run = 0;
    }
  }
  return best;
}

ReadingStatsMonthRollup buildMonthRollup(const std::vector<ReadingSessionRecord>& records, const uint16_t year,
                                         const uint8_t month, const int32_t tzOffsetSec) {
  ReadingStatsMonthRollup r;
  r.year = year;
  r.month = month;
  std::map<std::string, uint32_t> byBook;
  std::set<std::string> finishedPaths;
  for (const auto& rec : records) {
    // gmtime of the tz-shifted epoch reads as the local wall clock (same
    // trick as the day index: no dependence on the process timezone).
    const time_t shifted = rec.startEpoch + tzOffsetSec;
    struct tm local {};
    gmtime_r(&shifted, &local);
    if (static_cast<uint16_t>(local.tm_year + 1900) != year || static_cast<uint8_t>(local.tm_mon + 1) != month) {
      continue;
    }
    r.totalSeconds += rec.durationSec;
    ++r.sessionCount;
    byBook[rec.bookPath] += rec.durationSec;
    if (rec.endProgressBp >= PROGRESS_BP_COMPLETE) finishedPaths.insert(rec.bookPath);
    r.dayMask |= 1u << (local.tm_mday - 1);
  }
  r.maxStreakDays = readingStatsMaxStreakFromMask(r.dayMask, readingStatsDaysInMonth(year, month));
  r.books.reserve(byBook.size());
  for (const auto& [path, seconds] : byBook) {
    r.books.push_back({path, seconds, finishedPaths.count(path) > 0});
  }
  std::sort(r.books.begin(), r.books.end(), [](const ReadingStatsMonthBook& a, const ReadingStatsMonthBook& b) {
    if (a.seconds != b.seconds) return a.seconds > b.seconds;
    return a.path < b.path;
  });
  return r;
}

// Current reading streak (host-testable): consecutive local days with
// reading, counting back from today (a not-yet-started today counts through
// yesterday). Raw days answer first; days older than the raw window fall back
// to the month's rollup dayMask, so a streak spanning rolled-up months reads
// true. The local date of a day index is gmtime(dayIndex * 86400) — the index
// already counts local days, so no tz math is needed for the mask lookup.
uint16_t readingStatsCurrentStreak(const std::vector<ReadingSessionRecord>& records,
                                   const std::vector<ReadingStatsMonthRollup>& rollups, const int64_t nowEpoch,
                                   const int32_t tzOffsetSec) {
  if (nowEpoch <= 0) return 0;
  std::set<int32_t> rawDays;
  for (const auto& rec : records) rawDays.insert(readingStatsLocalDayIndex(rec.startEpoch, tzOffsetSec));
  auto hasReading = [&](const int32_t day) {
    if (rawDays.count(day) > 0) return true;
    const time_t midnight = static_cast<time_t>(day) * 86400;
    struct tm local {};
    gmtime_r(&midnight, &local);
    const uint16_t y = static_cast<uint16_t>(local.tm_year + 1900);
    const uint8_t m = static_cast<uint8_t>(local.tm_mon + 1);
    for (const auto& r : rollups) {
      if (r.year == y && r.month == m) return (r.dayMask & (1u << (local.tm_mday - 1))) != 0;
    }
    return false;
  };
  const int32_t today = readingStatsLocalDayIndex(nowEpoch, tzOffsetSec);
  int32_t day = today;
  if (!hasReading(day)) --day;  // today not started yet: count through yesterday
  uint32_t streak = 0;
  while (hasReading(day)) {
    ++streak;
    --day;
  }
  return static_cast<uint16_t>(streak > 0xFFFF ? 0xFFFF : streak);
}

ReadingStatsYearSummary buildYearSummary(const uint16_t year, const std::vector<ReadingStatsMonthRollup>& rollups,
                                         const std::vector<ReadingSessionRecord>& records,
                                         const int32_t tzOffsetSec) {
  ReadingStatsYearSummary y;
  y.year = year;
  std::map<std::string, uint32_t> byBook;
  std::map<uint8_t, uint32_t> masks;  // month (1..12) -> reading-day mask
  std::set<std::string> finishedPaths;

  for (const auto& r : rollups) {
    if (r.year != year) continue;
    y.totalSeconds += r.totalSeconds;
    y.sessionCount += r.sessionCount;
    masks[r.month] |= r.dayMask;
    for (const auto& b : r.books) {
      byBook[b.path] += b.seconds;
      if (b.finished) finishedPaths.insert(b.path);
    }
  }
  for (const auto& rec : records) {
    const auto [ry, rm] = localYearMonth(rec.startEpoch, tzOffsetSec);
    if (ry != year) continue;
    const bool rolled = std::any_of(rollups.begin(), rollups.end(), [&](const ReadingStatsMonthRollup& r) {
      return r.year == year && r.month == rm;
    });
    if (rolled) continue;  // the rollup month is authoritative
    y.totalSeconds += rec.durationSec;
    ++y.sessionCount;
    byBook[rec.bookPath] += rec.durationSec;
    if (rec.endProgressBp >= PROGRESS_BP_COMPLETE) finishedPaths.insert(rec.bookPath);
    const time_t shifted = rec.startEpoch + tzOffsetSec;
    struct tm local {};
    gmtime_r(&shifted, &local);
    masks[rm] |= 1u << (local.tm_mday - 1);
  }

  y.distinctBooks = static_cast<uint16_t>(byBook.size() > 0xFFFF ? 0xFFFF : byBook.size());
  y.finishedBooks = static_cast<uint16_t>(finishedPaths.size() > 0xFFFF ? 0xFFFF : finishedPaths.size());
  y.books.reserve(byBook.size());
  for (const auto& [path, seconds] : byBook) y.books.push_back({path, seconds, finishedPaths.count(path) > 0});
  std::sort(y.books.begin(), y.books.end(), [](const ReadingStatsMonthBook& a, const ReadingStatsMonthBook& b) {
    if (a.seconds != b.seconds) return a.seconds > b.seconds;
    return a.path < b.path;
  });
  const size_t topCount = y.books.size() < 10 ? y.books.size() : 10;
  y.topBooks.assign(y.books.begin(), y.books.begin() + static_cast<std::ptrdiff_t>(topCount));

  // Longest run of reading days within the year, stitched across month
  // boundaries (a month without data breaks the run).
  uint16_t best = 0;
  uint16_t run = 0;
  for (uint8_t m = 1; m <= 12; ++m) {
    const auto it = masks.find(m);
    const uint32_t mask = it != masks.end() ? it->second : 0;
    const uint8_t days = readingStatsDaysInMonth(year, m);
    for (uint8_t d = 0; d < days; ++d) {
      if (mask & (1u << d)) {
        ++run;
        if (run > best) best = run;
      } else {
        run = 0;
      }
    }
  }
  y.maxStreakDays = best;
  return y;
}

bool readingStatsGrowthPctX10(const uint32_t current, const uint32_t base, int32_t& pctX10) {
  if (base == 0) return false;
  pctX10 = static_cast<int32_t>(static_cast<int64_t>(current) * 1000 / base) - 1000;
  return true;
}

bool ReadingStatsStore::loadMonthRollups(std::vector<ReadingStatsMonthRollup>& out) {
  out.clear();
  if (!recoverStoreBackup(MONTHLY_PATH, MONTHLY_BAK_PATH)) return false;
  HalFile in;
  if (!Storage.openFileForRead("STATS", MONTHLY_PATH, in)) return false;
  const size_t size = in.size();
  std::vector<uint8_t> bytes(size);
  // Guard the zero-size case: an empty vector's data() may be null.
  const bool read = size == 0 || in.read(bytes.data(), size) == static_cast<int>(size);
  in.close();
  if (!read || !parseMonthRollups(bytes.data(), bytes.size(), out)) {
    LOG_ERR("STATS", "unknown monthly rollup format, ignoring");
    out.clear();
    return false;
  }
  // One-time format upgrade: a v1 file (no per-book finished flags) is
  // rewritten as v2 on first full read so the store never lingers on the old
  // version. Parsed data is unchanged (v1 books read as not-finished).
  if (bytes.size() >= HEADER_BYTES && getU32(bytes.data() + 4) == MONTHLY_FORMAT_VERSION_V1) {
    LOG_DBG("STATS", "migrating monthly rollups v1 -> v2");
    storeMonthRollups(out);
  }
  return true;
}

bool ReadingStatsStore::storeMonthRollups(const std::vector<ReadingStatsMonthRollup>& rollups) {
  const std::vector<uint8_t> bytes = serializeMonthRollups(rollups);
  HalFile out;
  if (!Storage.openFileForWrite("STATS", MONTHLY_TMP_PATH, out)) {
    LOG_ERR("STATS", "cannot open temp monthly store");
    return false;
  }
  bool ok = out.write(bytes.data(), bytes.size()) == bytes.size();
  if (!out.close()) {
    LOG_ERR("STATS", "cannot close temp monthly store");
    ok = false;
  }
  if (!ok) {
    Storage.remove(MONTHLY_TMP_PATH);
    return false;
  }
  return replaceStoreFile(MONTHLY_TMP_PATH, MONTHLY_PATH, MONTHLY_BAK_PATH);
}

bool ReadingStatsStore::addSession(const std::string& bookPath, const int64_t startEpoch, const uint32_t durationSec,
                                   const uint16_t startProgressBp, const uint16_t endProgressBp) {
  if (bookPath.empty() || startEpoch <= 0 || durationSec == 0) return false;
  if (!recoverStoreBackup(STATS_PATH, STATS_BAK_PATH)) return false;
  const ReadingSessionRecord rec{startEpoch, durationSec, startProgressBp, endProgressBp, bookPath};

  // Fast path: append one record at the tail instead of rewriting the store.
  // The HAL has no append helper, but open() passes raw SdFat oflags through
  // and O_APPEND lands every write at EOF regardless of intermediate seeks.
  // A bounded CRC-checked tail scan locates the last complete v2 record; a
  // torn suffix is truncated before appending. Unknown data and v1 files use
  // the recoverable full rewrite below (which also performs the v1 upgrade).
  HalFile out = Storage.open(STATS_PATH, O_RDWR | O_CREAT | O_APPEND);
  if (out) {
    const size_t size = out.size();
    bool usable = false;
    if (size == 0) {
      usable = writeHeader(out);
    } else if (size >= HEADER_BYTES && out.seekSet(0)) {
      uint32_t version = 0;
      if (readHeader(out, version) && version == FORMAT_VERSION) {
        size_t validEnd = HEADER_BYTES;
        usable = findValidTail(out, size, validEnd) && (validEnd == size || out.truncate(validEnd));
      } else if (version == FORMAT_VERSION_V1) {
        LOG_DBG("STATS", "migrating raw store v1 -> v2");
      }
    }
    if (usable) {
      // A successful append must not be rewritten: the record would duplicate.
      if (writeRecord(out, rec)) return out.close();
    }
    out.close();
  }
  return rewriteStore(&rec, nullptr, nullptr);
}

bool ReadingStatsStore::updatePath(const std::string& oldPath, const std::string& newPath) {
  if (oldPath.empty() || newPath.empty()) return false;
  if (oldPath == newPath) return true;
  if (!recoverStoreBackup(STATS_PATH, STATS_BAK_PATH) ||
      !recoverStoreBackup(MONTHLY_PATH, MONTHLY_BAK_PATH)) {
    return false;
  }
  // Raw first: if the monthly write fails, retrying the same rename can still
  // find the old path in raw and finish re-pointing both stores.
  if (Storage.exists(STATS_PATH) && !rewriteStore(nullptr, oldPath.c_str(), newPath.c_str())) return false;
  if (Storage.exists(MONTHLY_PATH)) {
    std::vector<ReadingStatsMonthRollup> rollups;
    if (!loadMonthRollups(rollups)) {
      LOG_ERR("STATS", "cannot re-point unreadable monthly history");
      return false;
    }
    bool changed = false;
    for (auto& rollup : rollups) {
      for (auto& book : rollup.books) {
        if (book.path == oldPath) {
          book.path = newPath;
          changed = true;
        }
      }
    }
    if (changed && !storeMonthRollups(rollups)) return false;
  }
  return true;
}

bool ReadingStatsStore::loadRawSessions(std::vector<ReadingSessionRecord>& recordsOut) {
  recordsOut.clear();
  if (!recoverStoreBackup(STATS_PATH, STATS_BAK_PATH)) return false;
  return readRawRecords(recordsOut);
}

bool ReadingStatsStore::loadHistory(const int64_t nowEpoch, const int32_t tzOffsetSec,
                                    std::vector<ReadingSessionRecord>& recordsOut,
                                    std::vector<ReadingStatsMonthRollup>& rollupsOut) {
  recordsOut.clear();
  rollupsOut.clear();
  if (!recoverStoreBackup(STATS_PATH, STATS_BAK_PATH)) return false;
  const bool haveRaw = readRawRecords(recordsOut);
  loadMonthRollups(rollupsOut);  // absent or corrupt reads as empty (already logged)
  if (!haveRaw && rollupsOut.empty()) return false;
  // Fold newly completed months into the rollup store and shrink the raw
  // window; updates rollupsOut only on a committed rollover.
  rolloverCompletedMonths(recordsOut, rollupsOut, nowEpoch, tzOffsetSec);
  return true;
}

bool ReadingStatsStore::loadSummary(const int64_t nowEpoch, const int32_t tzOffsetSec, ReadingStatsSummary& out) {
  out = ReadingStatsSummary{};
  std::vector<ReadingSessionRecord> records;
  std::vector<ReadingStatsMonthRollup> rollups;
  if (!recoverStoreBackup(STATS_PATH, STATS_BAK_PATH)) return false;
  const bool haveRaw = readRawRecords(records);
  if (haveRaw && hasRecordsBeforeRawWindow(records, nowEpoch, tzOffsetSec)) {
    // Month rollover needs every book to preserve exact yearly aggregates.
    loadMonthRollups(rollups);
    rolloverCompletedMonths(records, rollups, nowEpoch, tzOffsetSec);
  } else {
    loadMonthRollupHeaders(rollups);  // raw remains authoritative if this is absent or corrupt
  }
  if (!haveRaw && rollups.empty()) return false;
  // Bounded store: merge per-(day, book) rows once the file is large and at
  // least a quarter of it would merge away. On success `records` becomes the
  // merged set, so the summary matches the rewritten file (session count
  // included).
  compactStore(records, tzOffsetSec);
  // The summary screen is the raw 2-month window, as its title says: totals,
  // per-day rows and top books come from the raw records only; the full
  // history lives on the history screens. streakDays is the one exception —
  // the current run is window-independent, so it stitches into the rollup
  // dayMasks beyond the raw window.
  out = aggregateReadingStats(records, nowEpoch, tzOffsetSec);
  out.streakDays = readingStatsCurrentStreak(records, rollups, nowEpoch, tzOffsetSec);
  return true;
}
