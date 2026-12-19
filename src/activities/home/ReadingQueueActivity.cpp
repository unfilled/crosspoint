#include "ReadingQueueActivity.h"

#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cstdio>
#include <map>

#include "activities/ActivityManager.h"
#include "CrossPointSettings.h"
#include "ReadingQueueStore.h"
#include "StatsBookTitles.h"
#include "components/UITheme.h"
#include "components/icons/listIcons.h"
#include "util/BookProgress.h"
#include "util/ReadingSpeed.h"
#include "util/ReadingStats.h"

namespace fui = freeink::ui;

namespace {
constexpr unsigned long ACTION_HOLD_MS = 700;

uint64_t sourceFileSize(const std::string& path, std::map<std::string, uint64_t>& cache) {
  auto [it, inserted] = cache.emplace(path, 0);
  if (!inserted) return it->second;
  HalFile file;
  if (Storage.openFileForRead("QUEUE", path.c_str(), file)) {
    it->second = file.fileSize();
    file.close();
  }
  return it->second;
}

uint64_t loadReadingSpeed(std::map<std::string, uint64_t>& fileSizes) {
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
    if (makeReadingSpeedSample(sourceFileSize(record.bookPath, fileSizes), record.durationSec, record.startProgressBp,
                               record.endProgressBp, sample)) {
      samples.push_back(sample);
    }
  }
  return readingSpeedPercentileMilliBps(samples, SETTINGS.readingSpeedPercentile);
}

std::string formatEta(const uint64_t fileSize, const std::string& path, const uint64_t speedMilliBps) {
  if (fileSize == 0 || speedMilliBps == 0) return "\xE2\x80\x94";
  uint64_t seconds = 0;
  if (!readingSpeedRemainingSeconds(fileSize, loadBookProgress(path), speedMilliBps, seconds)) {
    return "\xE2\x80\x94";
  }
  if (seconds < 3600) return "<1 h";
  char buffer[24];
  snprintf(buffer, sizeof(buffer), "~%llu h", static_cast<unsigned long long>((seconds + 1800) / 3600));
  return buffer;
}
}  // namespace

const char* ReadingQueueActivity::headerTitle() const { return tr(STR_READING_QUEUE); }

void ReadingQueueActivity::onEnter() {
  UiListActivity::onEnter();
  rows.clear();
  READING_QUEUE.pruneMissing();
  const auto& entries = READING_QUEUE.getEntries();
  if (entries.empty()) return;

  // Source sizes are shared by the history pass and the queue ETA pass, so a
  // book is opened at most once for metadata during this screen's setup.
  std::map<std::string, uint64_t> fileSizes;
  const uint64_t speedMilliBps = loadReadingSpeed(fileSizes);

  std::vector<std::string> paths;
  paths.reserve(entries.size());
  for (const auto& entry : entries) paths.push_back(entry.path);
  std::vector<std::string> titles = resolveStatsBookTitles(paths);

  rows.reserve(entries.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    rows.push_back(
        {std::move(titles[i]), formatEta(sourceFileSize(entries[i].path, fileSizes), entries[i].path, speedMilliBps)});
  }
  requestUpdate();
}

void ReadingQueueActivity::provideRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  const auto* self = static_cast<const ReadingQueueActivity*>(ctx);
  if (index >= self->rows.size()) return;
  item.label = self->rows[index].title.c_str();
  item.value = self->rows[index].eta.c_str();
  item.icon = listIconFor(Book);
  item.actionValue = static_cast<int16_t>(index);
}

void ReadingQueueActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));
  if (rows.empty()) {
    screen.centeredText(tr(STR_QUEUE_EMPTY), screen.theme().bodyText);
    return;
  }

  fui::ListProps props;
  props.rowProvider = &ReadingQueueActivity::provideRow;
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(rows.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.valueInset = 8;
  fui::TextStyle label = screen.theme().smallText;
  label.maxLines = 2;
  props.labelText = label;
  props.balanceWrappedLabelWithValue = false;
  syncListViewport(screen, props);
  screen.list(props);
}

void ReadingQueueActivity::activateIndex(const int index) {
  const auto& entries = READING_QUEUE.getEntries();
  if (index < 0 || index >= static_cast<int>(entries.size()) || index >= static_cast<int>(rows.size())) return;
  if (!Storage.exists(entries[index].path.c_str())) {
    nav.selected = index;
    removeSelected();
    return;
  }
  app.clearTapFlash();
  activityManager.goToReader(entries[index].path);
}

void ReadingQueueActivity::onRowLongPress(const int index) {
  (void)index;
  app.clearTapFlash();
  showEntryActions();
}

void ReadingQueueActivity::showEntryActions() {
  if (rows.empty() || optionPopup.isActive() || nav.selected < 0 || nav.selected >= listCount()) return;
  static constexpr StrId OPTIONS[] = {StrId::STR_QUEUE_UP_1,       StrId::STR_QUEUE_DOWN_1,
                                      StrId::STR_QUEUE_UP_5,       StrId::STR_QUEUE_DOWN_5,
                                      StrId::STR_QUEUE_MOVE_START, StrId::STR_QUEUE_MOVE_END,
                                      StrId::STR_QUEUE_REMOVE};
  optionPopup.show(StrId::STR_READING_QUEUE, OPTIONS, 7, 0, [this](const int action) {
    const size_t from = static_cast<size_t>(nav.selected);
    const size_t last = rows.size() - 1;
    switch (action) {
      case 0:
        moveSelected(from > 0 ? from - 1 : 0);
        break;
      case 1:
        moveSelected(std::min(from + 1, last));
        break;
      case 2:
        moveSelected(from > 5 ? from - 5 : 0);
        break;
      case 3:
        moveSelected(std::min(from + 5, last));
        break;
      case 4:
        moveSelected(0);
        break;
      case 5:
        moveSelected(last);
        break;
      case 6:
        removeSelected();
        break;
      default:
        break;
    }
  });
  requestUpdate();
}

void ReadingQueueActivity::moveSelected(const size_t to) {
  if (nav.selected < 0 || nav.selected >= listCount() || to >= rows.size()) return;
  const size_t from = static_cast<size_t>(nav.selected);
  {
    RenderLock lock(*this);
    if (!READING_QUEUE.move(from, to)) return;
    if (from < to) {
      std::rotate(rows.begin() + from, rows.begin() + from + 1, rows.begin() + to + 1);
    } else if (from > to) {
      std::rotate(rows.begin() + to, rows.begin() + from, rows.begin() + from + 1);
    }
  }
  moveSelectionTo(static_cast<int>(to));
}

void ReadingQueueActivity::removeSelected() {
  if (nav.selected < 0 || nav.selected >= listCount()) return;
  const size_t index = static_cast<size_t>(nav.selected);
  const std::string path = READING_QUEUE.getEntries()[index].path;
  {
    RenderLock lock(*this);
    READING_QUEUE.removeByPath(path);
    rows.erase(rows.begin() + index);
  }
  if (rows.empty()) {
    nav.selected = 0;
    nav.top = 0;
    requestUpdate();
  } else {
    moveSelectionTo(std::min(static_cast<int>(index), listCount() - 1));
  }
}

bool ReadingQueueActivity::handleCustomInput() {
  return optionPopup.handleInput(mappedInput, [this] { requestUpdate(); });
}

bool ReadingQueueActivity::handleButtons() {
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, ACTION_HOLD_MS)) {
    app.clearTapFlash();
    showEntryActions();
    return true;
  }
  return UiListActivity::handleButtons();
}

void ReadingQueueActivity::render(RenderLock&& lock) {
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}
