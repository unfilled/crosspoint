#include "ClockSettingsActivity.h"

#include <GfxRenderer.h>
#include <HalClock.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <TrustedTime.h>

#include <cstdio>
#include <ctime>
#include <memory>

#include "ClockSyncActivity.h"
#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "TimezonePickerActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "util/Timezones.h"

namespace fui = freeink::ui;

namespace {
enum MenuItem {
  ITEM_TIMEZONE = 0,
  ITEM_DST,
  ITEM_FORMAT,
  ITEM_SHOW_ON_HOME,
  ITEM_SYNC,
  ITEM_MANUAL,
};

const StrId menuNames[ClockSettingsActivity::ITEM_COUNT] = {
    StrId::STR_TIMEZONE,        StrId::STR_CLOCK_DST,      StrId::STR_CLOCK_FORMAT,
    StrId::STR_CLOCK_IN_HEADER, StrId::STR_CLOCK_SYNC_NOW, StrId::STR_CLOCK_SET_MANUAL,
};

const StrId dstNames[CrossPointSettings::CLOCK_DST_MODE_COUNT] = {StrId::STR_CLOCK_DST_AUTO, StrId::STR_STATE_ON,
                                                                  StrId::STR_STATE_OFF};
}  // namespace

ClockSettingsActivity::ClockSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("ClockSettings", renderer, mappedInput) {}

void ClockSettingsActivity::onEnter() {
  UiListActivity::onEnter();
  for (int i = 0; i < ITEM_COUNT; i++) {
    rowItems_[i].label = I18N.get(menuNames[i]);
    rowItems_[i].actionValue = static_cast<int16_t>(i);
  }
}

const char* ClockSettingsActivity::headerTitle() const { return tr(STR_CLOCK); }

void ClockSettingsActivity::activateIndex(const int index) {
  nav.selected = index;
  app.clearTapFlash();
  switch (index) {
    case ITEM_TIMEZONE:
      if (auto activity = makeUniqueNoThrow<TimezonePickerActivity>(renderer, mappedInput)) {
        startActivityForResult(std::move(activity), nullptr);
      } else {
        LOG_ERR("CLKSET", "OOM: TimezonePickerActivity");
      }
      return;
    case ITEM_DST:
      SETTINGS.clockDst = (SETTINGS.clockDst + 1) % CrossPointSettings::CLOCK_DST_MODE_COUNT;
      timezones::applyToClock();
      break;
    case ITEM_FORMAT:
      SETTINGS.clockFormat = (SETTINGS.clockFormat + 1) % 2;
      break;
    case ITEM_SHOW_ON_HOME:
      SETTINGS.clockShowInHeader = (SETTINGS.clockShowInHeader + 1) % 2;
      break;
    case ITEM_SYNC:
      if (auto activity = makeUniqueNoThrow<ClockSyncActivity>(renderer, mappedInput)) {
        startActivityForResult(std::move(activity), nullptr);
      } else {
        LOG_ERR("CLKSET", "OOM: ClockSyncActivity");
      }
      return;
    case ITEM_MANUAL: {
      // Prefill with the current (possibly wrong) local wall clock so the
      // user edits digits in place instead of typing the whole timestamp.
      struct tm now {};
      char initial[20] = {0};
      if (halClock.localTime(now)) {
        snprintf(initial, sizeof(initial), "%02d.%02d.%04d %02d:%02d", now.tm_mday, now.tm_mon + 1,
                 now.tm_year + 1900, now.tm_hour, now.tm_min);
      }
      auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_CLOCK_SET_MANUAL),
                                                               initial, sizeof(initial) - 1, InputType::Text);
      if (!keyboard) {
        LOG_ERR("CLKSET", "OOM: manual clock keyboard");
        return;
      }
      startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
        if (result.isCancelled) return;
        applyManualClock(std::get<KeyboardResult>(result.data).text);
      });
      return;
    }
    default:
      return;
  }
  SETTINGS.saveToFile();
  requestUpdate();
}

void ClockSettingsActivity::applyManualClock(const std::string& text) {
  int day = 0, mon = 0, year = 0, hour = 0, minute = 0;
  if (sscanf(text.c_str(), "%d.%d.%d %d:%d", &day, &mon, &year, &hour, &minute) != 5) {
    LOG_ERR("CLKSET", "Manual clock: unparsable '%s'", text.c_str());
    return;
  }
  struct tm t {};
  t.tm_mday = day;
  t.tm_mon = mon - 1;
  t.tm_year = year - 1900;
  t.tm_hour = hour;
  t.tm_min = minute;
  t.tm_sec = 0;
  t.tm_isdst = -1;  // let the active TZ rule decide
  const time_t epoch = mktime(&t);
  // mktime normalizes out-of-range fields (Feb 31 becomes Mar 3): anything
  // that moved was not a real date. The range brackets keep adoptManual()
  // from ever seeing an epoch it would reject silently.
  if (epoch <= 0 || t.tm_mday != day || t.tm_mon != mon - 1 || t.tm_year != year - 1900 || t.tm_hour != hour ||
      t.tm_min != minute) {
    LOG_ERR("CLKSET", "Manual clock: invalid date '%s'", text.c_str());
    return;
  }
  trustedtime::adoptManual(static_cast<int64_t>(epoch));
  // The clock is now set by hand; unlock the header display like a sync would.
  SETTINGS.clockHasBeenSynced = 1;
  SETTINGS.saveToFile();
  requestUpdate();
}

void ClockSettingsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  // Every value is a flash/translation string or the member time buffer, so
  // the render pass allocates nothing.
  rowItems_[ITEM_TIMEZONE].value = timezones::table()[timezones::activeIndex()].name;
  const uint8_t dst = SETTINGS.clockDst < CrossPointSettings::CLOCK_DST_MODE_COUNT ? SETTINGS.clockDst : uint8_t{0};
  rowItems_[ITEM_DST].value = I18N.get(dstNames[dst]);
  rowItems_[ITEM_FORMAT].value = SETTINGS.clockFormat == 1 ? tr(STR_CLOCK_FORMAT_12H) : tr(STR_CLOCK_FORMAT_24H);
  GUI.setCheckboxRow(rowItems_[ITEM_SHOW_ON_HOME], SETTINGS.clockShowInHeader);
  // The sync row's value is the current time itself: it confirms the sync,
  // previews format/zone changes, and reads "Not Set" until the first sync.
  rowItems_[ITEM_SYNC].value =
      SETTINGS.clockHasBeenSynced && halClock.formatTime(syncTime_, sizeof(syncTime_), SETTINGS.clockFormat == 1)
          ? syncTime_
          : tr(STR_NOT_SET);
  // The manual row's value is the current date: a wrong date is exactly what
  // the user comes here to fix, so show it before the tap.
  struct tm now {};
  if (halClock.localTime(now)) {
    snprintf(dateText_, sizeof(dateText_), "%02d.%02d.%04d", now.tm_mday, now.tm_mon + 1, now.tm_year + 1900);
    rowItems_[ITEM_MANUAL].value = dateText_;
  } else {
    rowItems_[ITEM_MANUAL].value = tr(STR_NOT_SET);
  }

  fui::ListProps props;
  props.items = rowItems_;
  props.count = ITEM_COUNT;
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  props.valueInset = 8;
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}
