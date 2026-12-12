#include "ReadingBookListActivity.h"

#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>

#include <cstdio>

#include "components/UITheme.h"
#include "components/icons/customListIcons.h"
#include "components/icons/listIcons.h"
#include "util/ReadingStats.h"

namespace fui = freeink::ui;

namespace {
// Same hold length as the reader's chapter skip: long enough to never fire on
// a deliberate tap, short enough to feel responsive.
constexpr unsigned long OPEN_BOOK_HOLD_MS = 700;
}  // namespace

void ReadingBookListActivity::onEnter() {
  UiListActivity::onEnter();

  // Same "H:MM:SS" as the stats screens; finished books are marked by the
  // checkbox icon in provideRow, not by text (per-item text styling does not
  // exist in the list toolkit).
  for (const auto& entry : entries) {
    char value[24];
    snprintf(value, sizeof(value), "%u:%02u:%02u", static_cast<unsigned>(entry.seconds / 3600),
             static_cast<unsigned>((entry.seconds % 3600) / 60), static_cast<unsigned>(entry.seconds % 60));
    rows.push_back({entry.title, value, entry.finished});
  }

  requestUpdate();
}

void ReadingBookListActivity::openBook(const int index) {
  if (index < 0 || index >= static_cast<int>(entries.size())) return;
  const std::string& path = entries[index].path;
  if (path.empty() || !Storage.exists(path.c_str())) {
    // The file was deleted or moved since the session was recorded; the
    // reader would just exit back, so stay here and say nothing instead.
    LOG_ERR("STATS", "book list: file not found: %s", path.c_str());
    return;
  }
  app.clearTapFlash();  // leaving this screen: no lingering flash on the next one
  activityManager.goToReader(path);
}

void ReadingBookListActivity::activateIndex(const int /*index*/) {}  // short tap: informational rows

void ReadingBookListActivity::onRowLongPress(const int index) { openBook(index); }

bool ReadingBookListActivity::handleCustomInput() {
  // Physical-button twin of the touch hold: Confirm held on the selected row.
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, OPEN_BOOK_HOLD_MS)) {
    openBook(activeNav().selected);
    return true;
  }
  return false;
}

void ReadingBookListActivity::provideRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  const auto* self = static_cast<const ReadingBookListActivity*>(ctx);
  if (index >= self->rows.size()) return;
  const Row& row = self->rows[index];
  // Without actionValue every row dispatches the default 0 — a long press on
  // any row would open the FIRST book.
  item.actionValue = static_cast<int16_t>(index);
  item.label = row.label.c_str();
  if (!row.value.empty()) item.value = row.value.c_str();
  // Every book row carries a checkbox: checked = finished in this period.
  item.icon = fui::bitmapFromIcon(row.finished ? icon_checkbox_on_32 : icon_checkbox_off_32);
}

void ReadingBookListActivity::buildScreen(UiScreen& screen) {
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
  props.rowProvider = &ReadingBookListActivity::provideRow;
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(rows.size());
  props.action = ACTION_ROW;  // rows register hit areas so long-press can fire
  props.inputMask = fui::InputTouch | fui::InputLongPress;  // tap stays inert
  props.valueInset = 8;
  fui::TextStyle label = screen.theme().smallText;
  label.maxLines = 2;  // book names can wrap; shared list layout sizes the row
  props.labelText = label;
  props.balanceWrappedLabelWithValue = false;
  syncListViewport(screen, props);
  screen.list(props);
}
