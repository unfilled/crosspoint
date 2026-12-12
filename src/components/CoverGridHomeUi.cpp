#include "CoverGridHomeUi.h"

#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <fontIds.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <utility>

#include "MappedInputManager.h"
#include "UITheme.h"
#include "icons/blocks.h"
#include "icons/book.h"
#include "icons/folder.h"
#include "icons/library.h"
#include "icons/settings2.h"
#include "icons/stats.h"
#include "icons/transfer.h"
#include "util/BookProgress.h"

namespace fui = freeink::ui;
namespace {
constexpr fui::ActionId SELECT = 1;
// Grid cell padding around each cover; also feeds the screen's horizontal
// inset so the cover columns land on the header chrome's inset line.
constexpr int16_t COVER_CELL_INSET = 6;
constexpr int COVER_ROW_EXTRA_HEIGHT = 8;
}  // namespace

CoverGridHomeUi::CoverGridHomeUi(GfxRenderer& renderer)
    : UiAppHost(renderer), coverCache(renderer), renderer(renderer) {}

void CoverGridHomeUi::begin(const std::vector<RecentBook>& recent, bool opds, bool continuing) {
  books = &recent;
  hasOpds = opds;
  hasContinueReading = continuing;
  if (!recent.empty()) coverCache.begin();
  resetUi();
  app.on(SELECT, &CoverGridHomeUi::onAction, this);
  app.setScreen(&CoverGridHomeUi::screenFn, this);
  refreshCoverPaths();
  progress = hasContinueReading && !books->empty() ? loadBookProgress(books->front().path) : -1;
  if (progress >= 0) snprintf(progressText, sizeof(progressText), "%d%%", progress);
}

void CoverGridHomeUi::refreshCoverPaths() {
  coverCache.invalidate();
  for (size_t i = 0; i < books->size() && i < coverPaths.size(); ++i) refreshCoverPath(i);
}

void CoverGridHomeUi::refreshCoverPath(size_t index) {
  if (index >= books->size() || index >= coverPaths.size()) return;
  coverCache.invalidate(index);
  coverPaths[index] =
      thumbHeight > 0 ? UITheme::getCoverThumbPath((*books)[index].coverBmpPath, thumbHeight) : std::string();
}

int CoverGridHomeUi::thumbHeightFor() const { return thumbHeight > 0 ? thumbHeight : THUMB_HEIGHT; }

bool CoverGridHomeUi::takeThumbHeightChanged() { return std::exchange(thumbHeightChanged, false); }

void CoverGridHomeUi::noteThumbHeight(int slotHeight) {
  // One shared height for every slot (hero and grid covers are the same
  // size). The +8 surplus gives the paint clip a little bleed so the art's
  // rightward nudge never exposes the left edge; covers narrower than the
  // 2:3 slot may show a thin sliver at the sides rather than being cropped.
  const int height = std::max(1, slotHeight + 8);
  if (thumbHeight != height) {
    thumbHeight = height;
    thumbHeightChanged = true;
    refreshCoverPaths();
  }
}

void CoverGridHomeUi::onAction(const fui::ActionEvent& event, void* user) {
  auto& self = *static_cast<CoverGridHomeUi*>(user);
  self.pending = event.value;
  self.app.clearTapFlash();
}

int CoverGridHomeUi::selectedAction(const MappedInputManager& input) {
  pending = -1;
  const auto touch = routeTouch(input);
  if (!touch.snap.touchReleased) return -1;
  if (pending >= 0) return pending;
  // The dashboard cards band has no interaction-table entry (custom draw):
  // hit-test it here — a tap opens the reading stats screen.
  if (dashboardLayout && dashCardsRect.width > 0 && touch.snap.touchX >= dashCardsRect.x &&
      touch.snap.touchX < dashCardsRect.x + dashCardsRect.width && touch.snap.touchY >= dashCardsRect.y &&
      touch.snap.touchY < dashCardsRect.y + dashCardsRect.height) {
    return ACTION_OPEN_STATS;
  }
  return -1;
}

void CoverGridHomeUi::screenFn(UiScreen& screen, void* user) { static_cast<CoverGridHomeUi*>(user)->draw(screen); }

void CoverGridHomeUi::draw(UiScreen& screen) {
  coverCache.prepare();
  const auto& theme = screen.theme();
  const auto safe = UITheme::getInstance().getScreenSafeArea(renderer, true);
  // Sides clear the rounded corners like the header, so the grid lines up under it.
  const int corner = BoardConfig::ACTIVE.cornerRadius;
  const auto left = static_cast<int16_t>(std::max(safe.x, corner));
  const auto right = static_cast<int16_t>(std::max(renderer.getScreenWidth() - safe.x - safe.width, corner));
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(safe.y), right,
                                                static_cast<int16_t>(renderer.getScreenHeight() - safe.y - safe.height),
                                                left});
  // Horizontal inset sized so the outer cover columns (content x plus the
  // grid's cell inset) sit on the theme's side-padding line: the heading and
  // tabs then align with the clock and battery, which tuck a few px further
  // in (headerStatusInset's optical bias).
  const int16_t hInset = std::max<int16_t>(
      0, static_cast<int16_t>(UITheme::getInstance().getMetrics().headerSidePadding - COVER_CELL_INSET - left));
  // Drop the status band, hero, and grid down: touch boards get a full step
  // (no button-hint band to fit), button boards a modest nudge. The tabs stay
  // put (bottom-anchored below).
  const int16_t topInset =
      BoardConfig::hasTouch() ? static_cast<int16_t>(theme.spaceLg) : static_cast<int16_t>(theme.spaceSm + 4);
  screen.insetContent(fui::Insets{topInset, hInset, theme.spaceSm, hInset});
  const bool landscape = renderer.getScreenWidth() > renderer.getScreenHeight();
  // Reserve the band's slot in the flow (its content draws at a fixed screen
  // position in drawHeaderBand); the slot doubles as padding above the heading.
  screen.takeTop(UITheme::getInstance().getMetrics().batteryBarHeight, theme.spaceSm);
  // Button boards run tighter above the tabs to make room for the top step.
  const int16_t tabGap = BoardConfig::hasTouch() ? theme.spaceSm : static_cast<int16_t>(4);
  const auto& board = BoardConfig::ACTIVE;
  auto tabRect = screen.takeBottom(UITheme::getInstance().getMetrics().coverGridTabBarHeight, tabGap);
  // The board's tab height sits at the bottom of the theme's slot, then its
  // offset lower; the slot itself is unchanged, so the grid keeps its size.
  const auto tabHeight = static_cast<int16_t>(tabRect.height * board.tabBarHeightPct / 100);
  tabRect.y = static_cast<int16_t>(tabRect.y + tabRect.height - tabHeight + board.tabBarOffsetY);
  tabRect.height = tabHeight;
  // The board's share of the row the tabs spread across, centered.
  const auto fitTabWidth = [&board](fui::Rect rect) {
    const auto width = static_cast<int16_t>(rect.width * board.tabBarWidthPct / 100);
    rect.x = static_cast<int16_t>(rect.x + (rect.width - width) / 2);
    rect.width = width;
    return rect;
  };
  if (books->empty()) {
    drawTabs(screen, fitTabWidth(tabRect.inset(fui::Insets{0, COVER_CELL_INSET, 0, COVER_CELL_INSET})));
    drawEmpty(screen);
    drawHeaderBand();
    return;
  }
  if (dashboardLayout) {
    // Dashboard cards replace the hero + grid; the featured card keeps the
    // same book-card treatment, the row of covers shrinks to a strip.
    const fui::Rect body = screen.body();
    // Badge text style for the cover painter (runs inside drawGrid below).
    dashBadgeStyle = theme.smallText;
    dashBadgeStyle.align = fui::TextAlign::Center;
    dashBadgeStyleValid = true;
    if (!coverPercentsLoaded) loadCoverPercents();  // normally done eagerly in onEnter
    // The cards band is also the tap zone that opens the reading stats
    // (hit-tested in selectedAction — it has no interaction-table entry).
    dashCardsRect = screen.takeTop(std::min<int>(body.height * 2 / 5, 175), theme.spaceSm);
    drawDashboardCards(screen, dashCardsRect);
    const int coverRowHeight = std::max(1, (screen.body().height - theme.spaceSm) / 2);
    drawCurrent(screen, screen.takeTop(std::max<int>(coverRowHeight + 24, screen.body().height / 3), theme.spaceSm),
                coverRowHeight);
    drawGrid(screen);
    tabRect.x = gridBounds.x + grid.cellInset.left;
    tabRect.width = gridBounds.width - grid.cellInset.left - grid.cellInset.right;
    drawTabs(screen, fitTabWidth(tabRect));
    drawHeaderBand();
    return;
  }
  // Hero cover matches the grid covers: the body splits into three equal
  // cover rows (hero + two grid rows), so the featured section is one row
  // tall and every cover on screen shares one size. The metadata floor still
  // applies when the rows would be too short for the hero's text lines.
  const fui::Rect body = screen.body();
  const int rowGap = std::max<int>(4, body.width / 100);
  grid.gap = grid.rowGap = rowGap;
  const int coverRowHeight = std::max(1, (body.height - theme.spaceSm - 2 * rowGap) / 3 + COVER_ROW_EXTRA_HEIGHT);
  const int16_t featuredHeight = std::min<int>(
      body.height, std::max<int>(coverRowHeight, screen.target().lineHeight(theme.bodyText.font) * (landscape ? 1 : 2) +
                                                     screen.target().lineHeight(theme.smallText.font) * 2 + 32));
  drawCurrent(screen, screen.takeTop(featuredHeight, theme.spaceSm), coverRowHeight);
  drawGrid(screen);
  tabRect.x = gridBounds.x + grid.cellInset.left;
  tabRect.width = gridBounds.width - grid.cellInset.left - grid.cellInset.right;
  drawTabs(screen, fitTabWidth(tabRect));
  drawHeaderBand();
}

void CoverGridHomeUi::drawHeaderBand() {
  // The stock full-width band at the theme's topPadding, exactly like every
  // pushed screen's header: the battery/clock hold one position across the
  // whole UI, and the grid is widened to meet them (see the hInset above).
  const ThemeMetrics& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.batteryBarHeight}, nullptr);
}

void CoverGridHomeUi::drawEmpty(UiScreen& screen) {
  const auto& theme = screen.theme();
  const auto body = screen.body();
  auto title = theme.titleText;
  title.bold = true;
  title.align = fui::TextAlign::Center;
  auto message = theme.bodyText;
  message.align = fui::TextAlign::Center;
  constexpr int16_t ICON_SIZE = 32;
  const int16_t titleHeight = screen.target().lineHeight(title.font);
  const int16_t messageHeight = screen.target().lineHeight(message.font);
  const int16_t contentHeight = ICON_SIZE + theme.spaceLg + titleHeight + theme.spaceSm + messageHeight;
  int16_t y = body.y + std::max(0, (body.height - contentHeight) / 2);
  renderer.drawIcon(BookIcon, body.x + (body.width - ICON_SIZE) / 2, y, ICON_SIZE);
  y += ICON_SIZE + theme.spaceLg;
  screen.target().text(fui::Rect{body.x, y, body.width, titleHeight}, tr(STR_NO_OPEN_BOOK), title);
  y += titleHeight + theme.spaceSm;
  screen.target().text(fui::Rect{body.x, y, body.width, messageHeight}, tr(STR_START_READING), message);
}

void CoverGridHomeUi::drawCurrent(UiScreen& screen, fui::Rect rect, const int coverRowHeight) {
  const auto& theme = screen.theme();
  const auto& book = books->front();
  card.title = book.title.c_str();
  card.author = book.author.empty() ? nullptr : book.author.c_str();
  // Meta line (between author and the progress row): the book's reading time
  // within the stats window; unset when there are no stats for it.
  card.meta = currentBookTimeText[0] != '\0' ? currentBookTimeText : nullptr;
  card.progressLabel = progress >= 0 ? progressText : nullptr;
  card.centerTextOnCover = true;
  card.progress = std::max(0, progress);
  card.progressMax = progress >= 0 ? 100 : 0;
  card.action = SELECT;
  // The featured card's selected state is a slim accent bar drawn after the
  // card (see below), not a bookCard indicator: every ring/outline treatment
  // tried here either overwhelmed the large cover or made the heading above
  // read as misaligned.
  card.state = fui::StateNormal;
  card.styles = theme.listRow;
  card.styles.selected.background = fui::Paint::dither(fui::Color::LightGray);
  // The grid thumbs' selection ring draws with this border: gray like Lyra's
  // selection box, not solid black.
  card.styles.selected.border = fui::Paint::dither(fui::Color::LightGray);
  card.styles.selected.foreground = fui::Paint::solid(fui::Color::Black);
  card.styles.selected.radius = theme.listRowRadius;
  card.styles.active = card.styles.selected;
  card.titleText = theme.bodyText;
  card.titleText.maxLines = renderer.getScreenWidth() > renderer.getScreenHeight() ? 1 : 2;
  card.authorText = theme.smallText;
  card.metaText = theme.smallText;
  card.progressText = theme.smallText;
  card.progressHeight = 6;
  card.padding = fui::Insets{6, 6, 6, 6};
  card.gap = theme.spaceLg + theme.spaceSm;
  // Fit the shared 2:3 cover box within both the row and a grid column. No
  // gap reserve: the cell insets already keep adjacent covers apart, and the
  // SpaceBetween layout absorbs whatever slack remains.
  const int maxCoverWidth = rect.width / GRID_COLUMNS - 2 * COVER_CELL_INSET;
  card.coverSize.height = std::max(1, std::min(std::min<int>(rect.height, coverRowHeight) - 12, maxCoverWidth * 3 / 2));
  card.coverSize.width = std::max(1, card.coverSize.height * 2 / 3);
  noteThumbHeight(card.coverSize.height);
  gridBounds = layoutGrid(screen.body());
  rect.x = gridBounds.x;
  rect.width = gridBounds.width;
  card.coverPainterUserData = this;
  card.coverPainter = [](fui::DrawTarget& target, fui::Rect cover, const fui::BookCardProps&, void* user) {
    return static_cast<CoverGridHomeUi*>(user)->paintFramedCover(target, cover, 0);
  };
  fui::bookCard(screen.frame(), rect, card);

  if (selected == 0 && !BoardConfig::hasTouch()) {
    // Button boards only: a vertical accent bar left of the card, cover-height
    // and vertically centered on it, marks the featured card as the button
    // cursor without framing the cover. Touch boards tap directly and need no
    // cursor on the hero card.
    const int16_t barH = card.coverSize.height;
    screen.target().fill(
        fui::Rect{static_cast<int16_t>(rect.x - 5), static_cast<int16_t>(rect.y + (rect.height - barH) / 2), 3, barH},
        fui::Paint::dither(fui::Color::LightGray));
  }
}

fui::Rect CoverGridHomeUi::layoutGrid(fui::Rect rect) {
  // Exactly the hero's box: the three-equal-rows split in draw() already
  // guarantees it fits, and sharing the size keeps one cached thumb per book.
  grid.cellInset = fui::Insets{COVER_CELL_INSET, COVER_CELL_INSET, COVER_CELL_INSET, COVER_CELL_INSET};
  grid.coverSize = card.coverSize;
  grid.rowHeight = grid.coverSize.height + 12;
  // Full content width: the SpaceBetween column layout pins the outer covers
  // to the rect edges, so the grid reaches the chrome's inset line instead of
  // centering at its natural width.
  rect.height = GRID_ROWS * grid.rowHeight + (GRID_ROWS - 1) * grid.rowGap;
  return rect;
}

void CoverGridHomeUi::setTodayLabel(const char* text) {
  snprintf(todayLabelText, sizeof(todayLabelText), "%s", text ? text : "");
}

void CoverGridHomeUi::setCurrentBookTime(const char* text) {
  snprintf(currentBookTimeText, sizeof(currentBookTimeText), "%s", text ? text : "");
}

void CoverGridHomeUi::drawDashboardCards(UiScreen& screen, freeink::ui::Rect rect) {
  // Two framed cards: the month calendar (left, wider) and today's reading
  // time + streak (right). Data comes from the Phase-A aggregation via
  // setStatsSummary(); with no summary the cards render as empty frames.
  renderer.drawRect(rect.x, rect.y, rect.width, rect.height, 1);
  const int16_t split = rect.x + static_cast<int16_t>(rect.width * 58 / 100);
  renderer.drawLine(split, rect.y, split, rect.y + rect.height, 1);

  const int32_t todayDayIndex = stats && !stats->days.empty() ? stats->days.back().dayIndex : -1;

  // --- calendar card: one cell per day of the month, filled when read ---
  const auto drawLabel = [&](const int16_t x, const int16_t y, const char* label) {
    auto style = screen.theme().smallText;
    style.bold = true;
    fui::Rect r{x, y, static_cast<int16_t>(split - rect.x - 8), screen.target().lineHeight(style.font)};
    if (x > split)
      r = {static_cast<int16_t>(split + 8), y, static_cast<int16_t>(rect.x + rect.width - split - 8), r.height};
    screen.target().text(r, label, style);
  };
  const int16_t labelH = screen.target().lineHeight(screen.theme().smallText.font);
  // The calendar card is titled by the month it shows ("November 2026"),
  // derived from the 1st's day index: gmtime(dayIndex * 86400) is its local
  // date, the same math the stats screen's day labels use. The generic title
  // remains the fallback while there is no stats data.
  char monthName[32];
  const char* monthLabel = tr(STR_DASH_THIS_MONTH);
  if (stats && !stats->monthDays.empty()) {
    static constexpr StrId MONTHS[] = {
        StrId::STR_MONTH_JANUARY, StrId::STR_MONTH_FEBRUARY, StrId::STR_MONTH_MARCH,    StrId::STR_MONTH_APRIL,
        StrId::STR_MONTH_MAY,     StrId::STR_MONTH_JUNE,     StrId::STR_MONTH_JULY,     StrId::STR_MONTH_AUGUST,
        StrId::STR_MONTH_SEPTEMBER, StrId::STR_MONTH_OCTOBER, StrId::STR_MONTH_NOVEMBER, StrId::STR_MONTH_DECEMBER,
    };
    const time_t first = static_cast<time_t>(stats->monthDays.front().dayIndex) * 86400;
    struct tm tm {};
    gmtime_r(&first, &tm);
    // tr() is a macro that prefixes StrId::, so a runtime-indexed id goes
    // through get() directly.
    snprintf(monthName, sizeof(monthName), "%s %d", I18n::getInstance().get(MONTHS[tm.tm_mon]), tm.tm_year + 1900);
    monthLabel = monthName;
  }
  drawLabel(rect.x + 8, rect.y + 6, monthLabel);
  // Date instead of "Today": it names the day the card's minutes belong to —
  // and makes a drifted clock visible right on the dashboard.
  drawLabel(split + 8, rect.y + 6, todayLabelText[0] != '\0' ? todayLabelText : tr(STR_DASH_TODAY));

  if (!stats || stats->monthDays.empty() || todayDayIndex < 0) return;

  // Calendar cells: 7 columns, the week starts on Monday — the leading blank
  // cells come from the 1st's weekday (epoch day 0 was a Thursday: Sunday-first
  // would be (dayIndex + 4) % 7, Monday-first is (dayIndex + 3) % 7).
  const int32_t firstDay = stats->monthDays.front().dayIndex;
  const int leading = static_cast<int>((firstDay + 3) % 7);
  const int monthLen = static_cast<int>(stats->monthDays.size());
  const int16_t calX = rect.x + 10;
  const int16_t calW = split - rect.x - 20;
  const int cellW = calW / 7;
  // Rows needed: a 31-day month starting Sunday (Monday-first) needs 7 —
  // dividing by a fixed 6 would push the last row below the card frame.
  // Normal months keep the historical 6-row sizing; only 7-row months shrink.
  const int rows = (leading + monthLen + 6) / 7;
  const int cellH = std::max(10, (rect.height - labelH - 20) / std::max(rows, 6));
  const int16_t gridY = rect.y + labelH + 14;
  for (int d = 0; d < monthLen; d++) {
    const int cellIndex = leading + d;
    const int16_t cx = calX + (cellIndex % 7) * cellW;
    const int16_t cy = gridY + (cellIndex / 7) * cellH;
    const uint32_t seconds = stats->monthDays[d].seconds;
    if (stats->monthDays[d].dayIndex == todayDayIndex) {
      // Today: the outer ring marks it; the plate fills once today has
      // reading (the inner frame gives way to the fill).
      if (seconds > 0) renderer.fillRect(cx + 3, cy + 2, cellW - 6, cellH - 4, true);
      else renderer.drawRect(cx + 2, cy + 2, cellW - 6, cellH - 6, 1);
      renderer.drawRect(cx, cy, cellW - 2, cellH - 2, 1);
    } else if (seconds > 0) {
      renderer.fillRect(cx + 3, cy + 2, cellW - 6, cellH - 4, true);
    } else {
      renderer.drawRect(cx + 2, cy + 1, cellW - 4, cellH - 3, 1);
    }
  }

  // --- today card: hours + minutes + streak ---
  const int16_t todayX = split + 10;
  const int16_t numY = rect.y + labelH + 16;
  // "H ч M мин": big digits in the largest built-in reader face, small
  // units at their base, separated by real spaces so tokens never glue.
  // Hours stay shown below one hour too ("0 ч N мин") per the design.
  const int spaceW = renderer.getSpaceWidth(UI_12_FONT_ID, EpdFontFamily::REGULAR);
  const auto drawBigWithUnit = [&](int16_t x, const uint32_t value, const char* unit) {
    char num[8];
    snprintf(num, sizeof(num), "%u", static_cast<unsigned>(value));
    renderer.drawText(NOTOSANS_18_FONT_ID, x, numY, num, true, EpdFontFamily::REGULAR);
    x = static_cast<int16_t>(x + renderer.getTextWidth(NOTOSANS_18_FONT_ID, num, EpdFontFamily::REGULAR) + spaceW);
    renderer.drawText(UI_12_FONT_ID, x, numY + 10, unit, true, EpdFontFamily::REGULAR);
    return static_cast<int16_t>(x + renderer.getTextWidth(UI_12_FONT_ID, unit, EpdFontFamily::REGULAR) + spaceW);
  };
  const int16_t afterHours =
      drawBigWithUnit(todayX, stats->todaySeconds / 3600, tr(STR_DASH_HOUR));
  drawBigWithUnit(afterHours, (stats->todaySeconds % 3600) / 60, tr(STR_DASH_MIN));
  char streakBuf[32];
  snprintf(streakBuf, sizeof(streakBuf), "%s: %u", tr(STR_DASH_STREAK), stats->streakDays);
  renderer.drawText(UI_12_FONT_ID, todayX, numY + renderer.getLineHeight(NOTOSANS_18_FONT_ID, 1.0f) + 6, streakBuf,
                    true, EpdFontFamily::REGULAR);
}

void CoverGridHomeUi::drawGrid(UiScreen& screen) {
  const auto rect = gridBounds;
  grid.count = books->size() > 1 ? books->size() - 1 : 0;
  grid.columns = GRID_COLUMNS;
  grid.columnLayout = fui::CoverGridColumnLayout::SpaceBetween;
  grid.action = SELECT;
  grid.inputMask = fui::InputTouch;
  grid.selectedIndex = selected > 0 && selected < static_cast<int>(books->size()) ? selected - 1 : -1;
  // Same thick cover ring as the featured card; the dithered Cell background
  // was easy to miss behind a dark cover.
  grid.selectionIndicator = fui::CoverGridSelectionIndicator::CoverFrame;
  // Thick dithered ring sized for the small thumbs: 6px outside the cover,
  // 2px over its edge.
  grid.selectedCoverFrameGap = 6;
  grid.selectedCoverFrameWidth = 8;
  grid.cellStyles = card.styles;
  grid.labelHeight = 0;
  grid.labelGap = 0;
  grid.scrollIndicator = false;
  grid.itemProvider = [](uint16_t index, void*) { return fui::coverGridItem(nullptr, index + 1); };
  grid.coverPainterUserData = this;
  grid.coverPainter = [](fui::DrawTarget& target, fui::Rect cover, const fui::CoverGridItem&, uint16_t index,
                         void* user) {
    return static_cast<CoverGridHomeUi*>(user)->paintFramedCover(target, cover, index + 1);
  };
  fui::coverGrid(screen.frame(), rect, grid);
}

void CoverGridHomeUi::drawTabs(UiScreen& screen, fui::Rect rect) {
  // Tabs follow the classic home menu order (HomeMenuItem): browser, library,
  // [OPDS/plugins], transfer, reading stats, settings. The OPDS tab exists
  // only when the library slot is present, and the menu numbering compresses
  // accordingly — indexToMenuItem() reserves no hole for the hidden slot (its
  // `hasOpds && idx == i++` short-circuits without advancing). Values carry
  // the compressed menu index; HomeActivity::activateSelection() maps them
  // back through the same function. The old code compressed the ICONS but not
  // the values, which shifted the whole row by one: the Settings icon opened
  // Reading stats and Settings became unreachable from the cover grid.
  static constexpr const uint8_t* ICONS_NO_OPDS[] = {FolderIcon, LibraryIcon, TransferIcon, StatsIcon,
                                                     Settings2Icon};
  static constexpr const uint8_t* ICONS_WITH_OPDS[] = {FolderIcon,  LibraryIcon, BlocksIcon,
                                                       TransferIcon, StatsIcon,   Settings2Icon};
  const int tabCount = hasOpds ? 6 : 5;
  for (int i = 0; i < tabCount; ++i) {
    auto& tab = tabItems[i];
    tab.value = books->size() + i;
    tab.selected = selected == tab.value;
    tab.label = nullptr;
  }
  tabs.tabs = tabItems.data();
  tabs.count = tabCount;
  tabs.layout = fui::TabBarLayout::SpaceBetween;
  tabs.action = SELECT;
  tabs.inputMask = fui::InputTouch;
  tabs.iconSize = 32;
  tabs.iconPainterUserData = this;
  tabs.iconPainter = [](fui::DrawTarget&, fui::Rect iconRect, const fui::TabItem& tab, uint8_t, void* user) {
    const auto& self = *static_cast<CoverGridHomeUi*>(user);
    const int index = tab.value - static_cast<int>(self.books->size());
    const auto* icons = self.hasOpds ? ICONS_WITH_OPDS : ICONS_NO_OPDS;
    self.renderer.drawIcon(icons[index], iconRect.x, iconRect.y, iconRect.width);
    return true;
  };
  // No pill fill; the underline marks the selected tab.
  tabs.tabStyles.explicitlySet = true;
  tabs.selectedUnderline = 2;
  tabs.distributedSlotWidth = 0;
  fui::tabBar(screen.frame(), rect, tabs);
}

void CoverGridHomeUi::loadCoverPercents() {
  for (int i = 0; i < GRID_COLUMNS; ++i) {
    const size_t book = 1 + i;  // the covers row starts after the featured book
    const int percent =
        book < books->size() ? loadBookProgress((*books)[book].path) : -2;  // -2 = empty slot
    if (percent == -2) coverBadgeText[i][0] = '\0';  // no book in the slot: no badge
    else if (percent < 0) snprintf(coverBadgeText[i], sizeof(coverBadgeText[i]), "NEW");
    else snprintf(coverBadgeText[i], sizeof(coverBadgeText[i]), "%d%%", percent);
  }
  // The flag lives here so the eager onEnter load and the lazy first-draw
  // fallback agree on exactly one pass per home entry (a missing flag once
  // made the first draw re-read all three books).
  coverPercentsLoaded = true;
}

bool CoverGridHomeUi::paintFramedCover(fui::DrawTarget& target, fui::Rect rect, size_t index) {
  constexpr int16_t SHADOW_OFFSET = 2;
  const auto ink = fui::Paint::solid(fui::Color::Black);
  target.fill(fui::Rect{rect.right(), static_cast<int16_t>(rect.y + SHADOW_OFFSET), SHADOW_OFFSET, rect.height}, ink);
  target.fill(fui::Rect{static_cast<int16_t>(rect.x + SHADOW_OFFSET), rect.bottom(), rect.width, SHADOW_OFFSET}, ink);
  // The false spine draws inside the cover paint (HomeCoverCache), glued to
  // the art's left edge, so it stays aligned whatever each cover's margin is.
  const bool drawn = index < coverPaths.size() && coverCache.paint(rect, index, coverPaths[index]);
  // Dashboard cover badges: a white plate with the reading progress (or NEW
  // for an unopened book) pinned to the cover's top-right corner. The hero
  // card (index 0) carries its progress in the text and gets no badge.
  if (dashboardLayout && index > 0 && index <= GRID_COLUMNS && dashBadgeStyleValid &&
      coverBadgeText[index - 1][0] != '\0') {
    // Size the plate to its text: the fixed 44x18 clipped "100%" down to
    // "10…" and pressed the digits against the top and bottom edges. Anchored
    // at the top-right corner, so growth extends left and down.
    constexpr int16_t BADGE_MIN_W = 44;
    const int16_t textW = target.measureText(dashBadgeStyle.font, coverBadgeText[index - 1], dashBadgeStyle).width;
    const int16_t badgeW = std::max<int16_t>(BADGE_MIN_W, textW + 12);  // 6px side padding
    const int16_t badgeH = target.lineHeight(dashBadgeStyle.font) + 4;
    const fui::Rect badge{static_cast<int16_t>(rect.x + rect.width - badgeW - 2),
                          static_cast<int16_t>(rect.y + 2), badgeW, badgeH};
    target.fill(badge, fui::Paint::solid(fui::Color::White));
    target.text(badge, coverBadgeText[index - 1], dashBadgeStyle);
  }
  return drawn;
}
