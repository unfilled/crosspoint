#include "ReadingStatsActivity.h"

#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <TrustedTime.h>

#include <cstdio>
#include <ctime>
#include <map>
#include <memory>

#include "ReadingBookListActivity.h"
#include "ReadingHistoryActivity.h"
#include "StatsBookTitles.h"
#include "components/UITheme.h"
#include "components/icons/customListIcons.h"
#include "components/icons/listIcons.h"
#include "util/ReadingSpeedCache.h"
#include "util/ReadingStats.h"

namespace fui = freeink::ui;

namespace {

// Language-neutral "H:MM:SS" — hours are not re-based per day on purpose, so
// 27:05:33 reads as twenty-seven hours of reading. Seconds matter: without
// them a short session displays as 0:00 and looks like time is not counted.
void formatDuration(const uint64_t seconds, char* buf, const size_t bufSize) {
  snprintf(buf, bufSize, "%u:%02u:%02u", static_cast<unsigned>(seconds / 3600),
           static_cast<unsigned>((seconds % 3600) / 60), static_cast<unsigned>(seconds % 60));
}

// Local day label "dd.mm" from a local day index (days since the epoch).
// dayIndex counts (epoch + tz) / 86400, so gmtime(dayIndex * 86400) is the
// day's local date directly. The previous form gmtime(dayIndex * 86400 - tz)
// printed the UTC date of the local-midnight instant, which for any positive
// timezone falls on the previous UTC day — every row label sat one day
// behind its bucket.
void formatDay(const int32_t dayIndex, char* buf, const size_t bufSize) {
  const time_t localMidnight = static_cast<time_t>(dayIndex) * 86400;
  struct tm tm {};
  gmtime_r(&localMidnight, &tm);
  snprintf(buf, bufSize, "%02d.%02d", tm.tm_mday, tm.tm_mon + 1);
}

// UTC offset of the active timezone (TZ is pushed into newlib at boot);
// 0 when wall-clock time is not trusted yet.
int32_t tzOffsetSec(const int64_t nowEpoch) { return readingStatsTzOffsetSec(nowEpoch); }

}  // namespace

const char* ReadingStatsActivity::headerTitle() const { return tr(STR_READING_STATS); }

void ReadingStatsActivity::onEnter() {
  UiListActivity::onEnter();

  const int64_t now = trustedtime::trustedNow();
  ReadingStatsSummary summary;
  const bool hasHistory = READING_STATS_STORE.loadSummary(now, tzOffsetSec(now), summary);
  std::map<std::string, uint64_t> fileSizes;
  refreshReadingSpeedCache(fileSizes);
  if (hasHistory) {
    // Older months remain reachable even when the two-month window is empty.
    rows.push_back({tr(STR_STATS_HISTORY_LINK), ">", {}, ROW_HISTORY});
  }
  if (summary.sessions == 0) {
    requestUpdate();  // the history link remains available even without recent sessions
    return;
  }
  allBooks = summary.books;  // kept for the book-list screens opened from the counters

  char value[24];
  const auto addSummaryRow = [this, &value](const char* label) {
    rows.push_back({label, value, {}});
  };

  snprintf(value, sizeof(value), "%u", summary.distinctBooks);
  rows.push_back({tr(STR_STATS_BOOKS_READ), value, {}, summary.books.empty() ? ROW_NONE : ROW_ALL_BOOKS});
  snprintf(value, sizeof(value), "%u", summary.finishedBooks);
  rows.push_back({std::string("  ") + tr(STR_STATS_FINISHED), value, {},
                  summary.finishedBooks == 0 ? ROW_NONE : ROW_FINISHED_BOOKS});
  snprintf(value, sizeof(value), "%u", summary.sessions);
  addSummaryRow(tr(STR_STATS_SESSIONS));
  formatDuration(summary.totalSeconds, value, sizeof(value));
  addSummaryRow(tr(STR_STATS_TOTAL_TIME));
  formatDuration(summary.todaySeconds, value, sizeof(value));
  addSummaryRow(tr(STR_STATS_TODAY));
  formatDuration(summary.weekSeconds, value, sizeof(value));
  addSummaryRow(tr(STR_STATS_LAST_7_DAYS));

  // Newest day first: the current day is the row the reader most likely
  // opens the screen for, so it sits on top.
  bool firstDay = true;
  for (auto it = summary.days.rbegin(); it != summary.days.rend(); ++it) {
    char label[8];
    formatDay(it->dayIndex, label, sizeof(label));
    if (it->seconds > 0) {
      formatDuration(it->seconds, value, sizeof(value));
    } else {
      value[0] = '-';
      value[1] = '\0';
    }
    rows.push_back({label, value, firstDay ? tr(STR_STATS_BY_DAY) : ""});
    firstDay = false;
  }

  // Book titles come from the library index when it is already built (books
  // missing from it fall back to the path basename).
  std::vector<std::string> paths;
  paths.reserve(summary.topBooks.size());
  for (const auto& book : summary.topBooks) paths.push_back(book.path);
  const std::vector<std::string> titles = resolveStatsBookTitles(paths);

  bool firstBook = true;
  for (size_t i = 0; i < summary.topBooks.size(); i++) {
    formatDuration(summary.topBooks[i].seconds, value, sizeof(value));
    rows.push_back({titles[i], value, firstBook ? tr(STR_STATS_TOP_BOOKS) : ""});
    // Finished books are marked by the checkbox icon, not by text (per-item
    // text styling does not exist in the list toolkit).
    rows.back().checkIcon = summary.topBooks[i].finished ? 2 : 1;
    firstBook = false;
  }

  requestUpdate();
}

void ReadingStatsActivity::openBookList(const char* listTitle, const bool onlyFinished) {
  std::vector<std::string> paths;
  for (const auto& book : allBooks) {
    if (!onlyFinished || book.finished) paths.push_back(book.path);
  }
  const std::vector<std::string> titles = resolveStatsBookTitles(paths);
  std::vector<ReadingBookListActivity::Entry> entries;
  entries.reserve(paths.size());
  size_t titleIndex = 0;
  for (const auto& book : allBooks) {
    if (onlyFinished && !book.finished) continue;
    entries.push_back({titles[titleIndex++], book.seconds, book.finished, book.path});
  }
  app.clearTapFlash();  // leaving this screen: no lingering flash on the next one
  startActivityForResult(
      std::make_unique<ReadingBookListActivity>(renderer, mappedInput, listTitle, std::move(entries)),
      [](const ActivityResult&) {});
}

void ReadingStatsActivity::activateIndex(const int index) {
  if (index < 0 || index >= static_cast<int>(rows.size())) return;
  switch (rows[index].action) {
    case ROW_HISTORY:
      app.clearTapFlash();  // leaving this screen: no lingering flash on the next one
      startActivityForResult(std::make_unique<ReadingHistoryActivity>(renderer, mappedInput),
                             [](const ActivityResult&) {});
      break;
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

void ReadingStatsActivity::provideRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  const auto* self = static_cast<const ReadingStatsActivity*>(ctx);
  if (index >= self->rows.size()) return;
  const Row& row = self->rows[index];
  item.actionValue = static_cast<int16_t>(index);  // row tap dispatches ACTION_ROW with this value
  item.label = row.label.c_str();
  if (!row.value.empty()) item.value = row.value.c_str();
  if (!row.heading.empty()) item.sectionHeading = row.heading.c_str();
  if (row.checkIcon != 0) {
    item.icon = fui::bitmapFromIcon(row.checkIcon == 2 ? icon_checkbox_on_32 : icon_checkbox_off_32);
  }
}

void ReadingStatsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // Content below the header band, above the button hints.
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  if (rows.empty()) {
    screen.centeredText(tr(STR_STATS_NO_DATA), screen.theme().bodyText);
    return;
  }

  fui::ListProps props;
  props.rowProvider = &ReadingStatsActivity::provideRow;
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(rows.size());
  // Row 0 (the history link) activates; other rows are informational.
  props.action = ACTION_ROW;
  props.valueInset = 8;
  fui::TextStyle label = screen.theme().smallText;
  label.maxLines = 2;  // book names can wrap; shared list layout sizes the row
  props.labelText = label;
  // Values here are short durations: skip the balanced 60%-band wrap cap.
  props.balanceWrappedLabelWithValue = false;
  syncListViewport(screen, props);
  screen.list(props);
}
