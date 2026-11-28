#include <gtest/gtest.h>

#include "components/LightPanelGeometry.h"

namespace {

constexpr int kScreenWidth = 480;
constexpr int kLineHeight = 25;

using light_panel::Hit;
using light_panel::Row;

constexpr int kReadoutLineHeight = 20;

light_panel::Layout inBook() {
  return light_panel::forScreen(kScreenWidth, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true, /*hasAux=*/true,
                                /*actionCount=*/4);
}
light_panel::Layout outOfBook() {
  return light_panel::forScreen(kScreenWidth, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true, /*hasAux=*/true,
                                /*actionCount=*/6);
}
light_panel::Layout plain() {
  return light_panel::forScreen(kScreenWidth, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/false, /*hasAux=*/false,
                                /*actionCount=*/4);
}

int centerX(const light_panel::Rect& rect) { return rect.x + rect.width / 2; }
int centerY(const light_panel::Rect& rect) { return rect.y + rect.height / 2; }

TEST(LightPanelGeometry, ThePanelIsABandAcrossTheTopOfTheScreen) {
  const auto layout = inBook();
  EXPECT_EQ(layout.x, 0);
  EXPECT_EQ(layout.y, 0);
  EXPECT_EQ(layout.width, kScreenWidth);
  // A band, not a screen: it has to leave the page it is drawn over readable. Half of an
  // 800 px panel is the ceiling; the six-action form is the tallest one built.
  EXPECT_LT(outOfBook().height, 520);
}

TEST(LightPanelGeometry, TheToggleIsOneButtonAcrossTheFullWidth) {
  const auto layout = inBook();
  EXPECT_EQ(layout.toggle.x, light_panel::kSidePad);
  EXPECT_EQ(layout.toggle.width, kScreenWidth - light_panel::kSidePad * 2);
  EXPECT_GE(layout.toggle.height, light_panel::kStepRowHeight);
}

// The band reached the panel's physical top edge while its sides were inset 20 px, which
// read as the toggle being pushed up against the crop.
TEST(LightPanelGeometry, TheGapAboveTheToggleMatchesTheSideMargin) {
  EXPECT_EQ(inBook().toggle.y, light_panel::kSidePad);
}

TEST(LightPanelGeometry, EveryStepRowSharesOneColumnLayout) {
  const auto layout = inBook();
  for (const auto* row : {&layout.brightness, &layout.warmth, &layout.aux}) {
    // Both steppers live at the right end, in one column shared by every row.
    EXPECT_EQ(row->minus.x, layout.brightness.minus.x);
    EXPECT_EQ(row->plus.x, row->minus.x + row->minus.width + light_panel::kStepGap);
    EXPECT_EQ(row->minus.width, row->plus.width);
    EXPECT_EQ(row->plus.x + row->plus.width, kScreenWidth - light_panel::kSidePad);
    EXPECT_EQ(row->minus.y, row->plus.y);
    // Centred in the row rather than filling it: the row is the touch target, the box is
    // what is drawn.
    EXPECT_GT(row->minus.y, row->y);
    EXPECT_LT(row->minus.y + row->minus.height, row->y + row->height);
  }
}

TEST(LightPanelGeometry, ASliderRowReadsIconThenTrackThenNumberThenSteppers) {
  const auto layout = inBook();
  const auto& row = layout.brightness;
  EXPECT_EQ(row.icon.x, light_panel::kSidePad);
  EXPECT_GE(row.bar.x, row.icon.x + row.icon.width);
  EXPECT_GE(row.value.x, row.bar.x + row.bar.width);
  EXPECT_LE(row.value.x + row.value.width, row.minus.x);
  EXPECT_GE(row.bar.height, light_panel::kTrackHeight);
  EXPECT_EQ(layout.warmth.bar.x, row.bar.x);
  EXPECT_EQ(layout.warmth.bar.width, row.bar.width);
}

// The number belongs to the track it reports, not to the two buttons beside it.
TEST(LightPanelGeometry, TheNumberSitsCloserToTheTrackThanToTheSteppers) {
  const auto& row = inBook().brightness;
  const int toTrack = row.value.x - (row.bar.x + row.bar.width);
  const int toSteppers = row.minus.x - (row.value.x + row.value.width);
  EXPECT_LT(toTrack, toSteppers);
}

TEST(LightPanelGeometry, TheAuxRowHasSteppersButNoTrackOrIcon) {
  // Text Size in a book, Sort outside one: both step through values that no bar can show.
  const auto layout = inBook();
  EXPECT_TRUE(layout.hasAux);
  EXPECT_GT(layout.aux.minus.width, 0);
  EXPECT_EQ(layout.aux.bar.width, 0);
  EXPECT_EQ(layout.aux.icon.width, 0);
  // Its label takes the whole run up to the steppers, which sit in the sliders' column.
  EXPECT_EQ(layout.aux.value.x, light_panel::kSidePad);
  EXPECT_EQ(layout.aux.minus.x, layout.brightness.minus.x);
}

TEST(LightPanelGeometry, AWarmthlessBoardLosesTheRowRatherThanKeepingItEmpty) {
  const auto with = inBook();
  const auto without = plain();
  EXPECT_TRUE(with.hasWarmth);
  EXPECT_FALSE(without.hasWarmth);
  EXPECT_EQ(without.warmth.height, 0);
  EXPECT_LT(without.height, with.height);
}

TEST(LightPanelGeometry, RowsStackInsideTheBandWithoutOverlapping) {
  const auto layout = inBook();
  EXPECT_LE(layout.toggle.y + layout.toggle.height, layout.brightness.y);
  EXPECT_LE(layout.brightness.y + layout.brightness.height, layout.warmth.y);
  EXPECT_LE(layout.warmth.y + layout.warmth.height, layout.aux.y);
  EXPECT_LE(layout.aux.y + layout.aux.height, layout.actions[0].y);
  EXPECT_LE(layout.readout.y + layout.readout.height, layout.height);
}

TEST(LightPanelGeometry, ActionsFillTwoColumnsAndAsManyRowsAsTheyNeed) {
  const auto layout = outOfBook();
  ASSERT_EQ(layout.actionCount, 6);
  EXPECT_EQ(layout.actions[0].y, layout.actions[1].y);
  EXPECT_LT(layout.actions[0].x, layout.actions[1].x);
  EXPECT_GT(layout.actions[2].y, layout.actions[0].y);
  EXPECT_GT(layout.actions[4].y, layout.actions[2].y);
  for (int i = 0; i < layout.actionCount; ++i) {
    EXPECT_GE(layout.actions[i].x, light_panel::kSidePad);
    EXPECT_LE(layout.actions[i].x + layout.actions[i].width, kScreenWidth - light_panel::kSidePad);
  }
  EXPECT_GT(layout.height, inBook().height);
}

TEST(LightPanelGeometry, TheReadoutLineIsTheLastThingInTheBand) {
  const auto layout = outOfBook();
  const auto& last = layout.actions[layout.actionCount - 1];
  EXPECT_GE(layout.readout.y, last.y + last.height);
  EXPECT_EQ(layout.readout.width, kScreenWidth - light_panel::kSidePad * 2);
  // Set from the readout's own smaller font, not from the font the controls use.
  EXPECT_EQ(layout.readout.height, kReadoutLineHeight);
}

// --- Hit testing ---

TEST(LightPanelGeometry, ATouchOnTheToggleIsTheToggle) {
  const auto layout = inBook();
  const auto hit = light_panel::hitTest(layout, centerX(layout.toggle), centerY(layout.toggle));
  EXPECT_EQ(hit.kind, Hit::Kind::Toggle);
}

TEST(LightPanelGeometry, AStepperReportsItsRowAndItsDirection) {
  const auto layout = inBook();
  const auto minus = light_panel::hitTest(layout, centerX(layout.warmth.minus), centerY(layout.warmth.minus));
  EXPECT_EQ(minus.kind, Hit::Kind::Step);
  EXPECT_EQ(minus.row, Row::Warmth);
  EXPECT_EQ(minus.delta, -1);
  const auto plus = light_panel::hitTest(layout, centerX(layout.aux.plus), centerY(layout.aux.plus));
  EXPECT_EQ(plus.kind, Hit::Kind::Step);
  EXPECT_EQ(plus.row, Row::Aux);
  EXPECT_EQ(plus.delta, 1);
}

TEST(LightPanelGeometry, ATouchOnTheTrackIsATrackTouch) {
  const auto layout = inBook();
  const auto hit = light_panel::hitTest(layout, centerX(layout.brightness.bar), centerY(layout.brightness.bar));
  EXPECT_EQ(hit.kind, Hit::Kind::Track);
  EXPECT_EQ(hit.row, Row::Brightness);
}

// The old panel let a touch anywhere in the row set the value, and valueForX clamps
// everything left of the bar to 0 — so touching the word "Brightness" drove the light out.
TEST(LightPanelGeometry, TouchingTheRowBesideTheTrackDoesNotMoveTheValue) {
  const auto layout = inBook();
  const int leftOfTrack = layout.brightness.bar.x - 1;
  const auto hit = light_panel::hitTest(layout, leftOfTrack, centerY(layout.brightness.bar));
  EXPECT_NE(hit.kind, Hit::Kind::Track);
}

// Above or below the 22px track, within its span, is still the track: the whole row
// height is the target, so a tap need not land on the bar itself.
TEST(LightPanelGeometry, ATouchAboveTheTrackStillJumpsAlongIt) {
  const auto layout = inBook();
  const auto hit = light_panel::hitTest(layout, centerX(layout.brightness.bar), layout.brightness.y + 1);
  EXPECT_EQ(hit.kind, Hit::Kind::Track);
  EXPECT_EQ(hit.row, Row::Brightness);
}

TEST(LightPanelGeometry, ATouchOnAnActionReportsWhichOne) {
  const auto layout = outOfBook();
  for (int i = 0; i < layout.actionCount; ++i) {
    const auto hit = light_panel::hitTest(layout, centerX(layout.actions[i]), centerY(layout.actions[i]));
    EXPECT_EQ(hit.kind, Hit::Kind::Action);
    EXPECT_EQ(hit.action, i);
  }
}

TEST(LightPanelGeometry, ATouchBelowTheBandBelongsToThePageNotThePanel) {
  const auto layout = inBook();
  const int below = layout.y + layout.height + 1;
  EXPECT_FALSE(light_panel::insidePanel(layout, 10, below));
  EXPECT_EQ(light_panel::hitTest(layout, 10, below).kind, Hit::Kind::None);
  EXPECT_TRUE(light_panel::insidePanel(layout, 10, layout.y + 1));
}

TEST(LightPanelGeometry, TheWarmthRowIsUnreachableWhenTheBoardHasNoWarmth) {
  const auto layout = plain();
  for (int y = layout.y; y < layout.y + layout.height; ++y) {
    EXPECT_NE(light_panel::hitTest(layout, light_panel::kSidePad + 2, y).row, Row::Warmth);
  }
}

TEST(LightPanelGeometry, TheBarEndsAreTheEndsOfTheRange) {
  const auto bar = inBook().brightness.bar;
  EXPECT_EQ(light_panel::valueForX(bar, bar.x - 50, 0, 100), 0);
  EXPECT_EQ(light_panel::valueForX(bar, bar.x + bar.width + 50, 0, 100), 100);
  EXPECT_NEAR(light_panel::valueForX(bar, bar.x + bar.width / 2, 0, 100), 50, 2);
}

TEST(LightPanelGeometry, ANarrowScreenNarrowsTheSteppersRatherThanLosingTheTrack) {
  const auto layout = light_panel::forScreen(240, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true,
                                             /*hasAux=*/true, /*actionCount=*/4);
  EXPECT_GE(layout.brightness.bar.width, light_panel::kMinBarWidth);
  EXPECT_GT(layout.brightness.minus.width, 0);
  EXPECT_LE(layout.brightness.plus.x + layout.brightness.plus.width, 240 - light_panel::kSidePad);
}

}  // namespace

TEST(LightPanelGeometry, SevenButtonsFitALandscapeScreen) {
  // 800x480: the in-book set (seven buttons) must leave the panel shorter than the screen.
  const auto layout = light_panel::forScreen(800, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true,
                                             /*hasAux=*/true, /*actionCount=*/7);
  ASSERT_EQ(layout.actionCount, 7);
  EXPECT_EQ(layout.actions[0].y, layout.actions[2].y);  // three columns
  EXPECT_LT(layout.height, 480);
  const auto& last = layout.actions[6];
  EXPECT_LE(last.x + last.width, 800 - light_panel::kSidePad);
}

TEST(LightPanelGeometry, AButtonAloneOnTheLastRowSpansIt) {
  const auto layout = light_panel::forScreen(kScreenWidth, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true,
                                             /*hasAux=*/true, /*actionCount=*/7);
  EXPECT_EQ(layout.actions[6].x, light_panel::kSidePad);
  EXPECT_EQ(layout.actions[6].width, kScreenWidth - light_panel::kSidePad * 2);
  EXPECT_LT(layout.actions[5].width, layout.actions[6].width);
}

namespace {
using light_panel::Cursor;

light_panel::Layout keysOnly(const bool hasAux, const int actionCount) {
  return light_panel::forScreen(kScreenWidth, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true, hasAux, actionCount,
                                /*hasLight=*/false);
}
}  // namespace

TEST(LightPanelGeometry, WithoutALightTheBandHoldsNoLightRows) {
  const auto layout = keysOnly(/*hasAux=*/true, /*actionCount=*/7);
  EXPECT_FALSE(layout.hasWarmth);
  EXPECT_EQ(layout.toggle.height, 0);
  EXPECT_EQ(layout.brightness.height, 0);
  EXPECT_EQ(layout.warmth.height, 0);
  EXPECT_EQ(layout.aux.y, light_panel::kSidePad);
  EXPECT_LT(layout.height, inBook().height);
  // Nothing on the dropped rows takes a touch.
  EXPECT_EQ(light_panel::hitTest(layout, kScreenWidth / 2, 2).kind, Hit::Kind::None);
}

TEST(LightPanelGeometry, KeysWalkTheRowsThenTheGridAGridRowAtATime) {
  const auto layout = keysOnly(/*hasAux=*/true, /*actionCount=*/7);  // two columns: rows 0-1, 2-3, 4-5, 6
  Cursor c = light_panel::firstCursor(layout);
  EXPECT_EQ(c, (Cursor{Row::Aux, -1}));
  EXPECT_EQ(light_panel::moveVertical(layout, c, -1), c);  // top stops
  c = light_panel::moveVertical(layout, c, 1);
  EXPECT_EQ(c, (Cursor{Row::None, 0}));
  c = light_panel::moveHorizontal(layout, c, 1);
  EXPECT_EQ(c.action, 1);
  EXPECT_EQ(light_panel::moveHorizontal(layout, Cursor{Row::None, 6}, 1).action, 6);  // end stops
  c = light_panel::moveVertical(layout, c, 1);
  EXPECT_EQ(c.action, 3);
  c = light_panel::moveVertical(layout, Cursor{Row::None, 5}, 1);
  EXPECT_EQ(c.action, 6);                                 // the short last row is still reached
  EXPECT_EQ(light_panel::moveVertical(layout, c, 1), c);  // bottom stops
  EXPECT_EQ(light_panel::moveVertical(layout, Cursor{Row::None, 1}, -1), (Cursor{Row::Aux, -1}));
}

TEST(LightPanelGeometry, WithALightTheCursorPassesEveryValueRowFirst) {
  const auto layout = inBook();
  Cursor c = light_panel::firstCursor(layout);
  EXPECT_EQ(c, (Cursor{Row::Brightness, -1}));
  c = light_panel::moveVertical(layout, c, 1);
  EXPECT_EQ(c.row, Row::Warmth);
  c = light_panel::moveVertical(layout, c, 1);
  EXPECT_EQ(c.row, Row::Aux);
  EXPECT_TRUE(light_panel::moveVertical(layout, c, 1).onGrid());
  EXPECT_EQ(light_panel::moveHorizontal(layout, c, 1), c);  // Left/Right off the grid step the row instead
}

TEST(LightPanelGeometry, NineButtonsFitLandscapeAndSpanLastRowInPortrait) {
  // In a book on X4 Pro: 8 shared actions + Candle Fade = 9 tiles.
  const auto landscape = light_panel::forScreen(800, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true,
                                                /*hasAux=*/true, /*actionCount=*/9);
  ASSERT_EQ(landscape.actionCount, 9);
  EXPECT_EQ(landscape.actions[0].y, landscape.actions[2].y);  // three columns x three rows
  EXPECT_EQ(landscape.actions[6].y, landscape.actions[8].y);
  EXPECT_LT(landscape.height, 480);

  const auto portrait = light_panel::forScreen(kScreenWidth, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true,
                                               /*hasAux=*/true, /*actionCount=*/9);
  ASSERT_EQ(portrait.actionCount, 9);
  EXPECT_EQ(portrait.actions[8].x, light_panel::kSidePad);
  EXPECT_EQ(portrait.actions[8].width, kScreenWidth - light_panel::kSidePad * 2);
}

TEST(LightPanelGeometry, NoRowsAndNoAuxStartsOnTheFirstButton) {
  const auto layout = keysOnly(/*hasAux=*/false, /*actionCount=*/6);
  EXPECT_EQ(light_panel::firstCursor(layout), (Cursor{Row::None, 0}));
  EXPECT_EQ(light_panel::moveVertical(layout, Cursor{Row::None, 0}, -1), (Cursor{Row::None, 0}));
}

TEST(LightPanelGeometry, SecondAuxRowStacksBelowAuxAndTakesSteppersAndCursor) {
  const auto layout = light_panel::forScreen(kScreenWidth, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true,
                                             /*hasAux=*/true, /*actionCount=*/6, /*hasLight=*/true, /*hasAux2=*/true);
  EXPECT_TRUE(layout.hasAux2);
  EXPECT_GT(layout.aux2.height, 0);
  EXPECT_LE(layout.aux.y + layout.aux.height, layout.aux2.y);
  EXPECT_LE(layout.aux2.y + layout.aux2.height, layout.actions[0].y);
  EXPECT_EQ(layout.aux2.minus.x, layout.aux.minus.x);

  const auto minus = light_panel::hitTest(layout, centerX(layout.aux2.minus), centerY(layout.aux2.minus));
  EXPECT_EQ(minus.kind, Hit::Kind::Step);
  EXPECT_EQ(minus.row, Row::Aux2);
  EXPECT_EQ(minus.delta, -1);

  Cursor c = light_panel::firstCursor(layout);
  EXPECT_EQ(c.row, Row::Brightness);
  c = light_panel::moveVertical(layout, c, 1);
  EXPECT_EQ(c.row, Row::Warmth);
  c = light_panel::moveVertical(layout, c, 1);
  EXPECT_EQ(c.row, Row::Aux);
  c = light_panel::moveVertical(layout, c, 1);
  EXPECT_EQ(c.row, Row::Aux2);
  c = light_panel::moveVertical(layout, c, 1);
  EXPECT_EQ(c, (Cursor{Row::None, 0}));
  c = light_panel::moveVertical(layout, c, -1);
  EXPECT_EQ(c, (Cursor{Row::Aux2, -1}));

  // Landscape with both aux rows still fits inside 480 px height.
  const auto wide = light_panel::forScreen(800, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true, /*hasAux=*/true,
                                           /*actionCount=*/6, /*hasLight=*/true, /*hasAux2=*/true);
  EXPECT_LT(wide.height, 480);

  // Third aux row (Library View: List/Grid below Sort + Filter) stacks cleanly, hit-tests,
  // joins the vertical cursor walk, and still fits inside landscape 480 px height.
  const auto with3 = light_panel::forScreen(kScreenWidth, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true,
                                            /*hasAux=*/true, /*actionCount=*/6, /*hasLight=*/true, /*hasAux2=*/true,
                                            /*hasAux3=*/true);
  EXPECT_TRUE(with3.hasAux3);
  EXPECT_GT(with3.aux3.y, with3.aux2.y);
  EXPECT_LT(with3.aux3.y + with3.aux3.height, with3.actions[0].y);
  const auto hit3 = light_panel::hitTest(with3, centerX(with3.aux3.plus), centerY(with3.aux3.plus));
  EXPECT_EQ(hit3.kind, Hit::Kind::Step);
  EXPECT_EQ(hit3.row, Row::Aux3);
  EXPECT_EQ(hit3.delta, 1);

  Cursor c3 = light_panel::firstCursor(with3);
  c3 = light_panel::moveVertical(with3, c3, 1);  // Warmth
  c3 = light_panel::moveVertical(with3, c3, 1);  // Aux
  c3 = light_panel::moveVertical(with3, c3, 1);  // Aux2
  c3 = light_panel::moveVertical(with3, c3, 1);  // Aux3
  EXPECT_EQ(c3, (Cursor{Row::Aux3, -1}));
  c3 = light_panel::moveVertical(with3, c3, 1);  // Grid[0]
  EXPECT_EQ(c3, (Cursor{Row::None, 0}));
  EXPECT_EQ(light_panel::moveVertical(with3, c3, -1), (Cursor{Row::Aux3, -1}));

  const auto wide3 = light_panel::forScreen(800, kLineHeight, kReadoutLineHeight, /*hasWarmth=*/true, /*hasAux=*/true,
                                            /*actionCount=*/6, /*hasLight=*/true, /*hasAux2=*/true, /*hasAux3=*/true);
  EXPECT_LT(wide3.height, 480);
}
