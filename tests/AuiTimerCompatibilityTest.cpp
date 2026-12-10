#include <AUI/Common/ATimer.h>
#include <AUI/Common/ASignal.h>
#include <gtest/gtest.h>

namespace {
class TimerEmitter : public ATimer {
public:
    TimerEmitter() : ATimer(std::chrono::seconds(1)) {}

    void fire() { emit fired; }
};
} // namespace

TEST(AuiTimerCompatibility, TimerFirstIncludePreservesSignalState) {
    auto sender = _new<TimerEmitter>();
    auto receiver = _new<AObject>();
    int calls = 0;
    AObject::connect(sender->fired, receiver, [&] { ++calls; });

    EXPECT_FALSE(sender->isStarted());
    sender->fire();
    EXPECT_EQ(calls, 1);

    sender->setSignalsEnabled(false);
    sender->fire();
    EXPECT_EQ(calls, 1);
    EXPECT_FALSE(sender->isStarted());
}
