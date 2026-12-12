#include "ReadingHistoryActivity.h"

#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <TrustedTime.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <set>

#include "ReadingBookListActivity.h"
#include "StatsBookTitles.h"
#include "components/UITheme.h"
#include "components/icons/customListIcons.h"
#include "components/icons/listIcons.h"
#include "util/ReadingStats.h"

namespace fui = freeink::ui;

namespace {

// "H:MM" for overview rows (seconds would make the value slot overflow next
// to the growth figure); detail rows use the full "H:MM:SS".
void formatDurationShort(const uint64_t seconds, char* buf, const size_t bufSize) {
  snprintf(buf, bufSize, "%u:%02u", static_cast<unsigned>(seconds / 3600),
           static_cast<unsigned>((seconds % 3600) / 60));
}

void formatDurationFull(const uint64_t seconds, char* buf, const size_t bufSize) {
  snprintf(buf, bufSize, "%u:%02u:%02u", static_cast<unsigned>(seconds / 3600),
           static_cast<unsigned>((seconds % 3600) / 60), static_cast<unsigned>(seconds % 60));
}

// " (+12%)" / " (-5%)" appended when the growth is computable (no leading
// space into an empty buffer); one decimal for non-round figures. Empty when
// there is no baseline month/year.
void appendGrowth(const uint32_t current, const uint32_t base, char* buf, const size_t bufSize) {
  int32_t pctX10 = 0;
  if (!readingStatsGrowthPctX10(current, base, pctX10)) return;
  const size_t len = strlen(buf);
  const char* sign = pctX10 < 0 ? "-" : "+";
  const uint32_t abs10 = static_cast<uint32_t>(pctX10 < 0 ? -pctX10 : pctX10);
  if (abs10 % 10 == 0) {
    snprintf(buf + len, bufSize - len, "%s(%s%u%%)", len == 0 ? "" : " ", sign, static_cast<unsigned>(abs10 / 10));
  } else {
    snprintf(buf + len, bufSize - len, "%s(%s%u.%u%%)", len == 0 ? "" : " ", sign, static_cast<unsigned>(abs10 / 10),
             static_cast<unsigned>(abs10 % 10));
  }
}

const char* monthName(const uint8_t month) {
  static constexpr StrId MONTHS[] = {
      StrId::STR_MONTH_JANUARY,   StrId::STR_MONTH_FEBRUARY, StrId::STR_MONTH_MARCH,    StrId::STR_MONTH_APRIL,
      StrId::STR_MONTH_MAY,       StrId::STR_MONTH_JUNE,     StrId::STR_MONTH_JULY,     StrId::STR_MONTH_AUGUST,
      StrId::STR_MONTH_SEPTEMBER, StrId::STR_MONTH_OCTOBER,  StrId::STR_MONTH_NOVEMBER, StrId::STR_MONTH_DECEMBER,
  };
  // tr() is a macro that prefixes StrId::, so a runtime-indexed id goes
  // through get() directly.
  return I18n::getInstance().get(MONTHS[month - 1]);
}

int monthKey(const uint16_t year, const uint8_t month) { return year * 12 + (month - 1); }

}  // namespace

void ReadingHistoryActivity::onEnter() {
  UiListActivity::onEnter();
  const int64_t now = trustedtime::trustedNow();
  const int32_t tz = readingStatsTzOffsetSec(now);
  if (year == 0) {
    buildOverview(now, tz);
  } else {
    buildDetail(now, tz);
  }
  requestUpdate();
}

void ReadingHistoryActivity::buildOverview(const int64_t now, const int32_t tz) {
  title = tr(STR_READING_HISTORY);

  std::vector<ReadingSessionRecord> records;
  std::vector<ReadingStatsMonthRollup> rollups;
  if (!READING_STATS_STORE.loadHistory(now, tz, records, rollups)) return;

  // Every month with data: rollups plus the still-raw current/previous month.
  std::map<int, ReadingStatsMonthRollup> byMonth;
  for (const auto& r : rollups) byMonth[monthKey(r.year, r.month)] = r;
  std::set<int> rawMonths;
  for (const auto& rec : records) {
    const auto [y, m] = readingStatsLocalYearMonth(rec.startEpoch, tz);
    rawMonths.insert(monthKey(y, m));
  }
  for (const int key : rawMonths) {
    if (byMonth.count(key) != 0) continue;  // rolled months are authoritative
    byMonth[key] = buildMonthRollup(records, static_cast<uint16_t>(key / 12), static_cast<uint8_t>(key % 12 + 1), tz);
  }
  if (byMonth.empty()) return;

  // Years with data, newest first.
  std::set<uint16_t, std::greater<uint16_t>> years;
  for (const auto& [key, r] : byMonth) years.insert(r.year);

  char value[40];
  char subtitle[48];
  for (const uint16_t y : years) {
    const ReadingStatsYearSummary ys = buildYearSummary(y, rollups, records, tz);
    const ReadingStatsYearSummary prevYs = buildYearSummary(y - 1, rollups, records, tz);
    formatDurationShort(ys.totalSeconds, value, sizeof(value));
    appendGrowth(ys.totalSeconds, prevYs.totalSeconds, value, sizeof(value));
    snprintf(subtitle, sizeof(subtitle), "%u %s", static_cast<unsigned>(ys.distinctBooks), tr(STR_STATS_BOOKS_SHORT));
    appendGrowth(ys.distinctBooks, prevYs.distinctBooks, subtitle, sizeof(subtitle));
    Row yearRow;
    char yearLabel[8];
    snprintf(yearLabel, sizeof(yearLabel), "%u", static_cast<unsigned>(y));
    yearRow.label = yearLabel;
    yearRow.value = value;
    yearRow.subtitle = subtitle;
    yearRow.rowYear = y;
    yearRow.navigable = true;
    rows.push_back(std::move(yearRow));

    // Months of the year, newest first, indented under the year row.
    for (auto it = byMonth.rbegin(); it != byMonth.rend(); ++it) {
      const ReadingStatsMonthRollup& r = it->second;
      if (r.year != y) continue;
      const auto prev = byMonth.find(it->first - 1);  // previous calendar month
      const uint32_t prevSeconds = prev != byMonth.end() ? prev->second.totalSeconds : 0;
      const uint32_t prevBooks = prev != byMonth.end() ? static_cast<uint32_t>(prev->second.books.size()) : 0;
      formatDurationShort(r.totalSeconds, value, sizeof(value));
      appendGrowth(r.totalSeconds, prevSeconds, value, sizeof(value));
      snprintf(subtitle, sizeof(subtitle), "%u %s", static_cast<unsigned>(r.books.size()), tr(STR_STATS_BOOKS_SHORT));
      appendGrowth(static_cast<uint32_t>(r.books.size()), prevBooks, subtitle, sizeof(subtitle));
      Row monthRow;
      monthRow.label = std::string("  ") + monthName(r.month);
      monthRow.value = value;
      monthRow.subtitle = std::string("  ") + subtitle;  // keep the book count under the month name
      monthRow.rowYear = r.year;
      monthRow.rowMonth = r.month;
      monthRow.navigable = true;
      rows.push_back(std::move(monthRow));
    }
  }
}

void ReadingHistoryActivity::buildDetail(const int64_t now, const int32_t tz) {
  std::vector<ReadingSessionRecord> records;
  std::vector<ReadingStatsMonthRollup> rollups;
  if (!READING_STATS_STORE.loadHistory(now, tz, records, rollups)) return;

  char value[40];
  std::vector<ReadingStatsMonthBook> topBooks;
  std::vector<Row> growthRows;  // pushed after the totals block
  uint32_t totalSeconds = 0;
  uint32_t sessionCount = 0;
  uint32_t distinctBooks = 0;
  uint32_t finishedBooks = 0;
  uint16_t maxStreak = 0;

  if (month == 0) {
    char yearTitle[8];
    snprintf(yearTitle, sizeof(yearTitle), "%u", static_cast<unsigned>(year));
    title = yearTitle;
    const ReadingStatsYearSummary ys = buildYearSummary(year, rollups, records, tz);
    const ReadingStatsYearSummary prevYs = buildYearSummary(year - 1, rollups, records, tz);
    totalSeconds = ys.totalSeconds;
    sessionCount = ys.sessionCount;
    distinctBooks = ys.distinctBooks;
    finishedBooks = ys.finishedBooks;
    maxStreak = ys.maxStreakDays;
    topBooks = ys.topBooks;
    detailBooks = ys.books;
    if (prevYs.totalSeconds > 0) {
      value[0] = '\0';
      appendGrowth(ys.totalSeconds, prevYs.totalSeconds, value, sizeof(value));
      growthRows.push_back({tr(STR_STATS_VS_LAST_YEAR), value, {}, {}});
    }
  } else {
    char monthTitle[40];
    snprintf(monthTitle, sizeof(monthTitle), "%s %u", monthName(month), static_cast<unsigned>(year));
    title = monthTitle;
    // The month's own rollup, or a raw-built one for the current window.
    ReadingStatsMonthRollup r;
    bool found = false;
    for (const auto& candidate : rollups) {
      if (candidate.year == year && candidate.month == month) {
        r = candidate;
        found = true;
        break;
      }
    }
    if (!found) {
      r = buildMonthRollup(records, year, month, tz);
      found = r.sessionCount > 0;
    }
    if (!found) return;  // no such month: empty state
    totalSeconds = r.totalSeconds;
    sessionCount = r.sessionCount;
    distinctBooks = static_cast<uint32_t>(r.books.size());
    for (const auto& b : r.books) {
      if (b.finished) ++finishedBooks;
    }
    maxStreak = r.maxStreakDays;
    detailBooks = r.books;
    topBooks = r.books;
    if (topBooks.size() > 10) topBooks.resize(10);

    // MoM: previous calendar month (rolled or raw).
    const uint16_t prevYear = month == 1 ? year - 1 : year;
    const uint8_t prevMonth = month == 1 ? 12 : month - 1;
    ReadingStatsMonthRollup prev;
    bool havePrev = false;
    for (const auto& candidate : rollups) {
      if (candidate.year == prevYear && candidate.month == prevMonth) {
        prev = candidate;
        havePrev = true;
        break;
      }
    }
    if (!havePrev) {
      prev = buildMonthRollup(records, prevYear, prevMonth, tz);
      havePrev = prev.sessionCount > 0;
    }
    if (havePrev) {
      value[0] = '\0';
      appendGrowth(r.totalSeconds, prev.totalSeconds, value, sizeof(value));
      growthRows.push_back({tr(STR_STATS_VS_PREV_MONTH), value, {}, {}});
    }
    // YoY: same month a year ago (rolled only — raw never reaches that far).
    for (const auto& candidate : rollups) {
      if (candidate.year == year - 1 && candidate.month == month && candidate.totalSeconds > 0) {
        value[0] = '\0';
        appendGrowth(r.totalSeconds, candidate.totalSeconds, value, sizeof(value));
        growthRows.push_back({tr(STR_STATS_VS_LAST_YEAR), value, {}, {}});
        break;
      }
    }
  }

  formatDurationFull(totalSeconds, value, sizeof(value));
  rows.push_back({tr(STR_STATS_TOTAL_TIME), value, {}, {}});
  snprintf(value, sizeof(value), "%u", static_cast<unsigned>(sessionCount));
  rows.push_back({tr(STR_STATS_SESSIONS), value, {}, {}});
  snprintf(value, sizeof(value), "%u", static_cast<unsigned>(distinctBooks));
  rows.push_back({tr(STR_STATS_BOOKS_READ), value, {}, {}});
  if (!detailBooks.empty()) rows.back().action = ROW_ALL_BOOKS;
  snprintf(value, sizeof(value), "%u", static_cast<unsigned>(finishedBooks));
  rows.push_back({std::string("  ") + tr(STR_STATS_FINISHED), value, {}, {}});
  if (finishedBooks > 0) rows.back().action = ROW_FINISHED_BOOKS;
  snprintf(value, sizeof(value), "%u", static_cast<unsigned>(maxStreak));
  rows.push_back({tr(STR_STATS_MAX_STREAK), value, {}, {}});
  for (auto& growthRow : growthRows) rows.push_back(std::move(growthRow));

  if (!topBooks.empty()) {
    std::vector<std::string> paths;
    paths.reserve(topBooks.size());
    for (const auto& b : topBooks) paths.push_back(b.path);
    const std::vector<std::string> titles = resolveStatsBookTitles(paths);
    bool first = true;
    for (size_t i = 0; i < topBooks.size(); ++i) {
      formatDurationFull(topBooks[i].seconds, value, sizeof(value));
      rows.push_back({titles[i], value, {}, first ? tr(STR_STATS_TOP_BOOKS) : ""});
      // Finished books are marked by the checkbox icon, not by text (per-item
      // text styling does not exist in the list toolkit).
      rows.back().checkIcon = topBooks[i].finished ? 2 : 1;
      first = false;
    }
  }
}

const char* ReadingHistoryActivity::headerTitle() const { return title.c_str(); }

void ReadingHistoryActivity::openBookList(const char* listTitle, const bool onlyFinished) {
  std::vector<std::string> paths;
  for (const auto& book : detailBooks) {
    if (!onlyFinished || book.finished) paths.push_back(book.path);
  }
  const std::vector<std::string> titles = resolveStatsBookTitles(paths);
  std::vector<ReadingBookListActivity::Entry> entries;
  entries.reserve(paths.size());
  size_t titleIndex = 0;
  for (const auto& book : detailBooks) {
    if (onlyFinished && !book.finished) continue;
    entries.push_back({titles[titleIndex++], book.seconds, book.finished, book.path});
  }
  app.clearTapFlash();  // leaving this screen: no lingering flash on the next one
  startActivityForResult(
      std::make_unique<ReadingBookListActivity>(renderer, mappedInput, listTitle, std::move(entries)),
      [](const ActivityResult&) {});
}

void ReadingHistoryActivity::activateIndex(const int index) {
  if (index < 0 || index >= static_cast<int>(rows.size())) return;
  const Row& row = rows[index];
  if (row.navigable) {
    app.clearTapFlash();  // leaving this screen: no lingering flash on the next one
    startActivityForResult(std::make_unique<ReadingHistoryActivity>(renderer, mappedInput, row.rowYear, row.rowMonth),
                           [](const ActivityResult&) {});
    return;
  }
  switch (row.action) {
    case ROW_ALL_BOOKS:
      openBookList(tr(STR_STATS_BOOKS_READ), false);
      break;
    case ROW_FINISHED_BOOKS:
      openBookList(tr(STR_STATS_FINISHED), true);
      break;
    case ROW_NONE:
      break;
  }
}

void ReadingHistoryActivity::provideRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  const auto* self = static_cast<const ReadingHistoryActivity*>(ctx);
  if (index >= self->rows.size()) return;
  const Row& row = self->rows[index];
  item.actionValue = static_cast<int16_t>(index);  // row tap dispatches ACTION_ROW with this value
  item.label = row.label.c_str();
  if (!row.value.empty()) item.value = row.value.c_str();
  if (!row.subtitle.empty()) item.subtitle = row.subtitle.c_str();
  if (!row.heading.empty()) item.sectionHeading = row.heading.c_str();
  if (row.checkIcon != 0) {
    item.icon = fui::bitmapFromIcon(row.checkIcon == 2 ? icon_checkbox_on_32 : icon_checkbox_off_32);
  }
}

void ReadingHistoryActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  if (rows.empty()) {
    screen.centeredText(tr(STR_STATS_NO_DATA), screen.theme().bodyText);
    return;
  }

  fui::ListProps props;
  props.rowProvider = &ReadingHistoryActivity::provideRow;
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(rows.size());
  // Overview rows navigate into year/month details; detail screens route the
  // books/finished counter rows to the book list screen.
  props.action = ACTION_ROW;
  props.valueInset = 8;
  fui::TextStyle label = screen.theme().smallText;
  label.maxLines = 2;  // book names can wrap; shared list layout sizes the row
  props.labelText = label;
  props.balanceWrappedLabelWithValue = false;
  syncListViewport(screen, props);
  screen.list(props);
}
