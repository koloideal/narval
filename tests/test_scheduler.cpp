#include <gtest/gtest.h>

#include <narval/runtime/scheduler.h>

namespace {

using narval::ExecutionContextKind;
using narval::ExecutionContextState;
using narval::GuestPtr;
using narval::Scheduler;
using narval::WaitDescriptor;
using narval::WaitReason;

TEST(SchedulerTest, RunsReadyContextAndParksIt) {
    Scheduler scheduler;
    const auto main_id = scheduler.create_context(ExecutionContextKind::Main, GuestPtr{0x1001});
    ASSERT_EQ(main_id, 1u);

    auto scheduled = scheduler.schedule_next();
    ASSERT_TRUE(scheduled.has_value());
    EXPECT_EQ(*scheduled, main_id);
    ASSERT_NE(scheduler.context(main_id), nullptr);
    EXPECT_EQ(scheduler.context(main_id)->state, ExecutionContextState::Running);

    ASSERT_TRUE(scheduler.block(main_id, WaitDescriptor{WaitReason::MessageQueueEmpty, 7, std::nullopt}));
    EXPECT_EQ(scheduler.context(main_id)->state, ExecutionContextState::Blocked);
    EXPECT_FALSE(scheduler.schedule_next().has_value());

    ASSERT_TRUE(scheduler.wake(main_id));
    EXPECT_EQ(scheduler.context(main_id)->state, ExecutionContextState::Ready);

    scheduled = scheduler.schedule_next();
    ASSERT_TRUE(scheduled.has_value());
    EXPECT_EQ(*scheduled, main_id);
}

TEST(SchedulerTest, FinishedContextDoesNotRunAgain) {
    Scheduler scheduler;
    const auto id = scheduler.create_context(ExecutionContextKind::Thread, GuestPtr{0x2001});
    ASSERT_TRUE(scheduler.schedule_next().has_value());
    ASSERT_TRUE(scheduler.finish(id));
    EXPECT_FALSE(scheduler.mark_ready(id));
    EXPECT_FALSE(scheduler.schedule_next().has_value());
}

TEST(SchedulerTest, KeepsIndependentContextsSeparate) {
    Scheduler scheduler;
    const auto main_id = scheduler.create_context(ExecutionContextKind::Main, GuestPtr{0x1001});
    const auto timer_id = scheduler.create_context(ExecutionContextKind::TimerCallback, GuestPtr{0x3001});

    auto first = scheduler.schedule_next();
    auto second = scheduler.schedule_next();
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(*first, *second);
    EXPECT_EQ(scheduler.context(main_id)->entry.value, 0x1001u);
    EXPECT_EQ(scheduler.context(timer_id)->entry.value, 0x3001u);
}

} // namespace
