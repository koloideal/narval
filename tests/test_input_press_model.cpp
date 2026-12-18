#include <gtest/gtest.h>

#include <narval/application/input_press_model.h>

namespace {

using narval::InputKey;
using narval::InputPressModel;
using narval::InputType;

// Firmware input service semantics: a periodic 150ms timer per held key
// produces Long at the second tick and Repeat afterwards; a release before
// the second tick reports the press as short. These tests pin the model the
// runtime relies on when synthesizing logical events out of physical edges —
// the path whose duplication bug double-stepped every menu.

TEST(InputPressModelTest, QuickTapReportsShort) {
    InputPressModel model;
    model.press(InputKey::Ok, 1000);
    // Released before even the first timer tick — indisputably short.
    EXPECT_TRUE(model.release(InputKey::Ok));
}

TEST(InputPressModelTest, HeldKeyFiresLongExactlyOnce) {
    InputPressModel model;
    model.press(InputKey::Up, 0);

    // First tick: counter 1 — nothing yet.
    EXPECT_TRUE(model.advance(150).empty());
    // Second tick: counter hits the long threshold.
    auto due = model.advance(300);
    ASSERT_EQ(due.size(), 1u);
    EXPECT_EQ(due[0].key, InputKey::Up);
    EXPECT_EQ(due[0].type, InputType::Long);
    // Long must not re-fire while the key stays held.
    auto repeats = model.advance(450);
    ASSERT_EQ(repeats.size(), 1u);
    EXPECT_EQ(repeats[0].type, InputType::Repeat);
}

TEST(InputPressModelTest, ReleaseAfterLongIsNotShort) {
    InputPressModel model;
    model.press(InputKey::Back, 0);
    (void)model.advance(300); // cross the long threshold
    (void)model.advance(450);
    EXPECT_FALSE(model.release(InputKey::Back));
}

TEST(InputPressModelTest, CatchUpAdvanceFiresMissedTicksOnceEach) {
    InputPressModel model;
    model.press(InputKey::Down, 0);
    // A paused/resumed runtime can advance time in one big step: 600ms is
    // four ticks — long at the second, repeat at the third and fourth.
    auto due = model.advance(600);
    ASSERT_EQ(due.size(), 3u);
    EXPECT_EQ(due[0].type, InputType::Long);
    EXPECT_EQ(due[1].type, InputType::Repeat);
    EXPECT_EQ(due[2].type, InputType::Repeat);
}

TEST(InputPressModelTest, RePressResetsCadence) {
    InputPressModel model;
    model.press(InputKey::Left, 0);
    (void)model.advance(300); // long fired
    EXPECT_FALSE(model.release(InputKey::Left));

    model.press(InputKey::Left, 1000);
    EXPECT_TRUE(model.release(InputKey::Left)); // fresh quick tap is short again
}

TEST(InputPressModelTest, KeysAreIndependent) {
    InputPressModel model;
    model.press(InputKey::Up, 0);
    model.press(InputKey::Down, 200);
    // At t=300: Up reaches its second tick, Down only its first.
    auto due = model.advance(300);
    ASSERT_EQ(due.size(), 1u);
    EXPECT_EQ(due[0].key, InputKey::Up);
    EXPECT_EQ(due[0].type, InputType::Long);
}

TEST(InputPressModelTest, ReleaseWithoutPressIsNoOp) {
    InputPressModel model;
    EXPECT_FALSE(model.release(InputKey::Right));
}

} // namespace
