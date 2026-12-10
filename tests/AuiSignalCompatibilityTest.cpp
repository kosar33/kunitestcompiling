#include <AUI/Common/ASignal.h>
#include <AUI/Common/ATimer.h>
#include <gtest/gtest.h>

namespace {
class SignalEmitter : public AObject {
public:
    emits<> empty;
    emits<int> value;

    void fire(int v) {
        emit empty;
        emit value(v);
    }
};

template<typename T>
concept SignalOperand = requires(AObject& sender, T& operand) { sender ^ operand; };

static_assert(SignalOperand<ASignal<>>);
static_assert(!SignalOperand<int>);
} // namespace

TEST(AuiSignalCompatibility, DispatchesSignalsAndHonorsDisabledState) {
    auto sender = _new<SignalEmitter>();
    auto receiver = _new<AObject>();
    int calls = 0;
    int value = 0;
    AObject::connect(sender->empty, receiver, [&] { ++calls; });
    AObject::connect(sender->value, receiver, [&](int v) { value = v; });

    sender->fire(42);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(value, 42);

    sender->setSignalsEnabled(false);
    sender->fire(7);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(value, 42);
}
