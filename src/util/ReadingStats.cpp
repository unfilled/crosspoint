#include "ReadingStats.h"

#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

namespace {

constexpr char STATS_PATH[] = "/.crosspoint/reading_stats.bin";
constexpr char STATS_TMP_PATH[] = "/.crosspoint/reading_stats.tmp";
constexpr uint32_t FORMAT_VERSION = 1;
constexpr size_t HEADER_BYTES = 8;       // "RSB1" + u32 version
constexpr size_t RECORD_FIXED = 20;      // fields below, little-endian
constexpr uint16_t MAX_PATH_BYTES = 512;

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
  if (out.write(fixed, sizeof(fixed)) != sizeof(fixed)) return false;
  return out.write(rec.bookPath.data(), rec.bookPath.size()) == rec.bookPath.size();
}

// Reads one record; false at EOF or on a torn tail (the caller treats both as
// end-of-data, so a half-written append is simply dropped).
bool readRecord(HalFile& in, ReadingSessionRecord& rec) {
  uint8_t fixed[RECORD_FIXED];
  if (in.read(fixed, sizeof(fixed)) != static_cast<int>(sizeof(fixed))) return false;
  const uint16_t pathLen = getU16(fixed + 16);
  if (pathLen == 0 || pathLen > MAX_PATH_BYTES) return false;
  char path[MAX_PATH_BYTES + 1];
  if (in.read(path, pathLen) != pathLen) return false;
  path[pathLen] = '\0';
  rec.startEpoch = static_cast<int64_t>(getU64(fixed));
  rec.durationSec = getU32(fixed + 8);
  rec.startProgressBp = getU16(fixed + 12);
  rec.endProgressBp = getU16(fixed + 14);
  rec.bookPath.assign(path, pathLen);
  return true;
}

bool headerLooksValid(HalFile& in) {
  uint8_t header[HEADER_BYTES];
  if (in.read(header, sizeof(header)) != static_cast<int>(sizeof(header))) return false;
  return std::memcmp(header, "RSB1", 4) == 0 && getU32(header + 4) == FORMAT_VERSION;
}

// Full stream-rewrite through a temp file (one 20 B + path buffer live at a
// time). Used by updatePath and as the addSession fallback for a foreign or
// corrupt store; stopping at the first unreadable record also drops a torn
// tail. `append` is written after the copied records; renameFrom/renameTo
// re-point a book path.
bool rewriteStore(const ReadingSessionRecord* append, const char* renameFrom, const char* renameTo) {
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
    if (!headerLooksValid(in)) {
      LOG_ERR("STATS", "unknown store format, starting fresh");
    } else {
      ReadingSessionRecord rec;
      while (readRecord(in, rec)) {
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
  out.close();
  if (!ok) {
    Storage.remove(STATS_TMP_PATH);
    return false;
  }
  Storage.remove(STATS_PATH);
  if (!Storage.rename(STATS_TMP_PATH, STATS_PATH)) {
    LOG_ERR("STATS", "cannot replace store");
    Storage.remove(STATS_TMP_PATH);
    return false;
  }
  return true;
}

// Writes `records` as the whole store via the temp+rename dance.
bool writeStoreRecords(const std::vector<ReadingSessionRecord>& records) {
  HalFile out;
  if (!Storage.openFileForWrite("STATS", STATS_TMP_PATH, out)) {
    LOG_ERR("STATS", "cannot open temp store");
    return false;
  }
  bool ok = writeHeader(out);
  for (const auto& rec : records) {
    if (ok && !writeRecord(out, rec)) ok = false;
  }
  out.close();
  if (!ok) {
    Storage.remove(STATS_TMP_PATH);
    return false;
  }
  Storage.remove(STATS_PATH);
  if (!Storage.rename(STATS_TMP_PATH, STATS_PATH)) {
    LOG_ERR("STATS", "cannot replace store");
    Storage.remove(STATS_TMP_PATH);
    return false;
  }
  return true;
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

  for (const auto& rec : records) {
    ++summary.sessions;
    summary.totalSeconds += rec.durationSec;
    auto& book = byBook[rec.bookPath];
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
  summary.topBooks.reserve(byBook.size() < 10 ? byBook.size() : 10);
  for (auto& [path, book] : byBook) summary.topBooks.push_back(std::move(book));
  auto& top = summary.topBooks;
  std::sort(top.begin(), top.end(), [](const ReadingStatsBook& a, const ReadingStatsBook& b) {
    if (a.seconds != b.seconds) return a.seconds > b.seconds;
    return a.path < b.path;
  });
  if (top.size() > 10) top.resize(10);
  return summary;
}

bool ReadingStatsStore::addSession(const std::string& bookPath, const int64_t startEpoch, const uint32_t durationSec,
                                   const uint16_t startProgressBp, const uint16_t endProgressBp) {
  if (bookPath.empty() || startEpoch <= 0 || durationSec == 0) return false;
  const ReadingSessionRecord rec{startEpoch, durationSec, startProgressBp, endProgressBp, bookPath};

  // Fast path: append one record at the tail instead of rewriting the store.
  // The HAL has no append helper, but open() passes raw SdFat oflags through
  // and O_APPEND lands every write at EOF regardless of intermediate seeks.
  // The tail is validated first: a power cut mid-flush can leave a torn
  // record, and anything appended after it would be unreachable to the reader
  // (it stops at the first bad record), so a torn tail is truncated before
  // appending. The scan only reads — cheap and wear-free, unlike a rewrite.
  HalFile out = Storage.open(STATS_PATH, O_RDWR | O_CREAT | O_APPEND);
  if (out) {
    const size_t size = out.size();
    bool usable;
    if (size == 0) {
      usable = writeHeader(out);
    } else if (size >= HEADER_BYTES && out.seekSet(0) && headerLooksValid(out)) {
      size_t validEnd = HEADER_BYTES;
      ReadingSessionRecord cur;
      while (readRecord(out, cur)) validEnd = out.position();
      usable = validEnd == size || out.truncate(validEnd);
    } else {
      usable = false;  // short or foreign file: rebuilt by the rewrite below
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
  if (!Storage.exists(STATS_PATH)) return true;  // nothing to re-point
  return rewriteStore(nullptr, oldPath.c_str(), newPath.c_str());
}

bool ReadingStatsStore::loadSummary(const int64_t nowEpoch, const int32_t tzOffsetSec, ReadingStatsSummary& out) {
  out = ReadingStatsSummary{};
  HalFile in;
  if (!Storage.openFileForRead("STATS", STATS_PATH, in)) return false;
  std::vector<ReadingSessionRecord> records;
  if (headerLooksValid(in)) {
    ReadingSessionRecord rec;
    while (readRecord(in, rec)) records.push_back(std::move(rec));
  } else {
    LOG_ERR("STATS", "unknown store format, ignoring");
  }
  in.close();
  // Bounded store: merge per-(day, book) rows once the file is large and at
  // least a quarter of it would merge away. On success `records` becomes the
  // merged set, so the summary matches the rewritten file (session count
  // included).
  compactStore(records, tzOffsetSec);
  out = aggregateReadingStats(records, nowEpoch, tzOffsetSec);
  return true;
}
