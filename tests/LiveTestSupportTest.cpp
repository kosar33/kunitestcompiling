#include "LiveTestSupport.h"
#include <AUI/Thread/AThread.h>

using namespace std::chrono_literals;

TEST(LiveTestAwait, ReadyValueDoesNotWaitForDeadline) {
    const auto started = std::chrono::steady_clock::now();
    EXPECT_EQ(live_tests::await(AFuture<int>(42), 5s), 42);
    EXPECT_LT(std::chrono::steady_clock::now() - started, 4s);
}

TEST(LiveTestAwait, PumpsQueuedCompletionAndStopsWatchdog) {
    AFuture<int> future;
    AThread::current()->enqueue([future] { future.supplyValue(17); });
    const auto started = std::chrono::steady_clock::now();
    EXPECT_EQ(live_tests::await(future, 5s), 17);
    EXPECT_LT(std::chrono::steady_clock::now() - started, 4s);
}

TEST(LiveTestAwait, PropagatesFailureWithoutWaitingForDeadline) {
    AFuture<int> future;
    future.supplyException(std::make_exception_ptr(AException("local test failure")));
    const auto started = std::chrono::steady_clock::now();
    EXPECT_THROW(live_tests::await(future, 5s), AException);
    EXPECT_LT(std::chrono::steady_clock::now() - started, 4s);
}

TEST(LiveTestAwait, JoinsWatchdogWhenQueuedCallbackThrows) {
    AFuture<int> future;
    AThread::current()->enqueue([] { throw AException("local queued failure"); });
    const auto started = std::chrono::steady_clock::now();
    EXPECT_THROW(live_tests::await(future, 5s), AException);
    EXPECT_LT(std::chrono::steady_clock::now() - started, 4s);
}

TEST(LiveTestAwait, WakesForCompletionFromAnotherThread) {
    AFuture<int> future;
    std::jthread producer([future] {
        std::this_thread::sleep_for(10ms);
        future.supplyValue(23);
    });
    const auto started = std::chrono::steady_clock::now();
    EXPECT_EQ(live_tests::await(future, 5s), 23);
    EXPECT_LT(std::chrono::steady_clock::now() - started, 4s);
}

TEST(LiveTestAwait, AcceptsVoidAndMoveOnlyResults) {
    AFuture<> done;
    done.supplyValue();
    EXPECT_NO_THROW(live_tests::await(done, 5s));
    AFuture<std::unique_ptr<int>> value(std::make_unique<int>(29));
    const auto result = live_tests::await(value, 5s);
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(*result, 29);
}

TEST(LiveTestAwait, RegistrationCanRaceWithProducerCompletion) {
    for (int value = 0; value < 32; ++value) {
        AFuture<int> future;
        std::jthread producer([future, value] { future.supplyValue(value); });
        EXPECT_EQ(live_tests::await(future, 5s), value);
    }
}

TEST(LiveTestAwait, WakesIdleEventLoopAndCancelsAtDeadline) {
    AFuture<int> future;
    const auto started = std::chrono::steady_clock::now();
    EXPECT_THROW(live_tests::await(future, 1s), AException);
    EXPECT_LT(std::chrono::steady_clock::now() - started, 4s);
    EXPECT_FALSE(future.isWaitNeeded());
}
