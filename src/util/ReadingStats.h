#pragma once

// Reading statistics: a small append-fast store of completed reading sessions
// plus the aggregation behind the stats screen.
//
// Sessions are recorded from ReaderActivity::flushReaderSession() (the same
// place that feeds the plugin event), so only "emit-worthy" sessions land
// here: wall-clock time was trusted and at least ~10 s of reading time
// accumulated. Page-level granularity stays inside ReaderSession; this store
// keeps one row per flush (reader exit / sleep). loadSummary self-compacts:
// past a size threshold, sessions of the same book and local day merge into
// one row — every aggregated figure is a per-(day, book) sum and survives,
// only the raw session count shrinks.
//
// File format (docs/file-formats.md): /.crosspoint/reading_stats.bin
//   header  8 bytes: "RSB1" + u32 version (little-endian)
//   record  20 bytes fixed + path bytes:
//           i64 startEpoch, u32 durationSec, u16 startProgressBp,
//           u16 endProgressBp, u16 pathLen, u16 reserved(0), char path[pathLen]
// A torn tail record (power loss mid-append) is dropped on read.

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

// UTC offset (seconds) of the active timezone (TZ is pushed into newlib at
// boot); 0 when wall-clock time is not trusted yet. Both mktime() calls read
// the struct as local time: local fields land back on `now`, while utc-as-
// local lands `offset` behind it — hence local minus utc (the reversed order
// returns the negated offset and, with tm_isdst unset by gmtime_r, also a
// wrong magnitude: the stats day would roll over at noon instead of midnight).
inline int32_t readingStatsTzOffsetSec(int64_t nowEpoch) {
  if (nowEpoch <= 0) return 0;
  const time_t now = static_cast<time_t>(nowEpoch);
  struct tm local {};
  struct tm utc {};
  localtime_r(&now, &local);
  gmtime_r(&now, &utc);
  return static_cast<int32_t>(mktime(&local) - mktime(&utc));
}

// Local day index (days since the Unix epoch, in the active timezone): the
// aggregation's day key. Shared so callers (e.g. the dashboard's day-watch)
// compute exactly the same bucket the aggregation uses.
inline int32_t readingStatsLocalDayIndex(const int64_t epoch, const int32_t tzOffsetSec) {
  return static_cast<int32_t>((epoch + tzOffsetSec) / 86400);
}

struct ReadingSessionRecord {
  int64_t startEpoch = 0;
  uint32_t durationSec = 0;
  uint16_t startProgressBp = 0;
  uint16_t endProgressBp = 0;
  std::string bookPath;
};

struct ReadingStatsDay {
  int32_t dayIndex = 0;  // local days since the Unix epoch
  uint32_t seconds = 0;
};

struct ReadingStatsBook {
  std::string path;
  uint32_t seconds = 0;
  uint32_t sessions = 0;
};

// One row of the month calendar grid (sleep-screen dashboard): local day
// index (to derive the weekday / day-of-month) and reading seconds that day.
struct ReadingStatsMonthDay {
  int32_t dayIndex = 0;  // local days since the Unix epoch
  uint32_t seconds = 0;
};

struct ReadingStatsBookToday {
  std::string path;
  uint32_t seconds = 0;
};

struct ReadingStatsSummary {
  uint32_t sessions = 0;
  uint64_t totalSeconds = 0;
  uint32_t todaySeconds = 0;
  uint32_t weekSeconds = 0;  // last 7 local days, including today
  uint32_t distinctBooks = 0;
  std::vector<ReadingStatsDay> days;       // last 14 local days, oldest first, zero-filled
  std::vector<ReadingStatsBook> topBooks;  // up to 10, seconds descending
  // Dashboard extensions (this fork), computed from the same raw records:
  uint16_t streakDays = 0;  // consecutive days with reading, ending today or yesterday
  std::vector<ReadingStatsMonthDay> monthDays;  // local days of the month containing `now`, 1st..month end
  std::vector<ReadingStatsBookToday> todayBooks;  // per-book seconds today, seconds descending
};

// Pure aggregation (host-testable): bucket sessions into local days using the
// passed UTC offset; `nowEpoch` <= 0 yields an empty summary.
ReadingStatsSummary aggregateReadingStats(const std::vector<ReadingSessionRecord>& records, int64_t nowEpoch,
                                          int32_t tzOffsetSec);

class ReadingStatsStore {
 public:
  static ReadingStatsStore& getInstance() {
    static ReadingStatsStore instance;
    return instance;
  }

  // Appends one session. Fast path appends the record at the tail (raw SdFat
  // oflags via open(); the tail is scanned and a torn record truncated first);
  // a foreign or corrupt store falls back to a full stream-rewrite.
  bool addSession(const std::string& bookPath, int64_t startEpoch, uint32_t durationSec, uint16_t startProgressBp,
                  uint16_t endProgressBp);
  // Re-point rows after a book rename (called from the file browser).
  bool updatePath(const std::string& oldPath, const std::string& newPath);
  // Reads the whole store and aggregates it for the screen.
  bool loadSummary(int64_t nowEpoch, int32_t tzOffsetSec, ReadingStatsSummary& out);

 private:
  ReadingStatsStore() = default;
};

#define READING_STATS_STORE ReadingStatsStore::getInstance()
