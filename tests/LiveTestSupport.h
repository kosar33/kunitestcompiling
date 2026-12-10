#pragma once

#include "ConfigEnvironment.h"
#include "AUI/Thread/AEventLoop.h"
#include "AUI/Thread/AFuture.h"
#include <gtest/gtest.h>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

namespace live_tests {

inline const util::Environment& environment() {
    static const auto value = util::Environment::load();
    return value;
}

inline bool enabled(std::string_view name) { return environment().enabled(name); }

/** Defaults are restored even if SetUp fails. Never read private TOML files or enable request logging. */
class Configured : public testing::Test {
protected:
    Config previous;
    void configure() {
        auto& cfg = const_cast<Config&>(config());
        previous = cfg;
        mConfigured = true;
        applyEnvironment(cfg, environment());
        // An explicit opt-in allows a human to complete first-time login from a TTY.
        // CI and ordinary live runs remain noninteractive even if config.toml says otherwise.
        cfg.telegramInteractiveAuth = environment().enabled("KUNI_TELEGRAM_INTERACTIVE_AUTH");
        cfg.fileLogsEnabled = false;
        cfg.proxyLogsEnabled = false;
        cfg.tuiShowReasoning = false;
        cfg.llmRetryMaxAttempts = 1;
        cfg.requestTimeoutSecs = std::chrono::seconds(20);
    }
    void TearDown() override {
        if (mConfigured) const_cast<Config&>(config()) = previous;
    }
    void requireEndpoint(std::string_view prefix) {
        const auto url = environment().get(std::string(prefix) + "_URL");
        const auto model = environment().get(std::string(prefix) + "_MODEL");
        ASSERT_TRUE(url && !url->empty()) << "Enabled live tests require an explicit " << prefix << "_URL";
        ASSERT_TRUE(model && !model->empty()) << "Enabled live tests require an explicit " << prefix << "_MODEL";
    }
    void requireTelegramCredentials() {
        ASSERT_TRUE(config().telegramApiId > 0 && !config().telegramApiHash.empty())
            << "Enabled Telegram tests require KUNI_TELEGRAM_API_ID and KUNI_TELEGRAM_API_HASH";
    }
private:
    bool mConfigured = false;
};

class OpenAI : public Configured {
protected:
    void SetUp() override {
        if (!enabled("KUNI_TEST_OPENAI")) GTEST_SKIP() << "Opt in with KUNI_TEST_OPENAI=1 and an explicit endpoint/model";
        configure();
        requireEndpoint("KUNI_LLM");
    }
};

class StableDiffusion : public Configured {
protected:
    void SetUp() override {
        if (!enabled("KUNI_TEST_SD")) GTEST_SKIP() << "Opt in with KUNI_TEST_SD=1 and KUNI_SD_URL";
        configure();
        const auto url = environment().get("KUNI_SD_URL");
        ASSERT_TRUE(url && !url->empty()) << "Enabled SD tests require KUNI_SD_URL";
    }
};

class ImageGeneratorLive : public StableDiffusion {
protected:
    void SetUp() override {
        if (!enabled("KUNI_TEST_OPENAI")) GTEST_SKIP() << "Image generation requires KUNI_TEST_OPENAI=1 and KUNI_TEST_SD=1";
        StableDiffusion::SetUp();
        if (!testing::Test::IsSkipped() && !testing::Test::HasFatalFailure()) requireEndpoint("KUNI_VISION");
    }
};

class Web : public Configured {
protected:
    void SetUp() override {
        if (!enabled("KUNI_TEST_WEB")) GTEST_SKIP() << "Opt in with KUNI_TEST_WEB=1 and KUNI_WEB_KEY";
        configure();
        ASSERT_FALSE(config().webSearchOllamaKey.empty()) << "Enabled web tests require KUNI_WEB_KEY";
    }
};

class TelegramIntegration : public Configured {
protected:
    void SetUp() override {
        if (!enabled("KUNI_TEST_TELEGRAM"))
            GTEST_SKIP() << "Opt in with KUNI_TEST_TELEGRAM=1 and explicit Telegram credentials";
        configure();
        auto& cfg = const_cast<Config&>(config());
        cfg.telegramAuthTimeoutSecs = cfg.telegramInteractiveAuth ? std::chrono::seconds(180)
                                                                  : std::chrono::seconds(20);
        requireTelegramCredentials();
        ASSERT_TRUE(config().telegramEnabled) << "Telegram live tests require telegram.enabled=true";
    }
};

/** Pump the owner event loop until completion/deadline, consuming a successful result. */
template<typename T>
T await(const AFuture<T>& future, std::chrono::seconds timeout = std::chrono::seconds(30)) {
    auto loop = std::make_shared<AEventLoop>();
    IEventLoop::Handle handle(loop.get());
    const auto notify = [weak = std::weak_ptr(loop)] {
        if (auto target = weak.lock()) target->notifyProcessMessages();
    };
    // AUI rc.33's public hasResult()/onFinally() perform unlocked lookaheads.
    // Observe and register under the same mutex used by supplyValue/Exception.
    auto& inner = future.inner()->ptr();
    {
        std::unique_lock lock(inner->mutex);
        if (!inner->hasResult()) {
            inner->addOnSuccessCallback([notify](const auto&...) { notify(); });
            inner->addOnErrorCallback([notify](const auto&) { notify(); });
        }
    }
    const auto ready = [&] {
        std::unique_lock lock(inner->mutex);
        return inner->hasResult();
    };
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::mutex timerMutex;
    std::condition_variable_any timer;
    std::jthread wakeup([&](std::stop_token stop) {
        std::unique_lock lock(timerMutex);
        timer.wait_until(lock, stop, deadline, [] { return false; });
        if (!stop.stop_requested()) loop->notifyProcessMessages();
    });
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            future.cancel();
            throw AException("Live operation exceeded its time limit (request details redacted)");
        }
        loop->iteration();
    }
    if constexpr (std::is_void_v<T>) {
        future.get();
    } else {
        return std::move(*future);
    }
}

template<typename Telegram>
void awaitTelegramAuthorization(const Telegram& telegram) {
    const auto timeout = environment().enabled("KUNI_TELEGRAM_INTERACTIVE_AUTH")
                             ? std::chrono::seconds(180)
                             : std::chrono::seconds(30);
    await(telegram.waitForAuthorization(), timeout);
}
} // namespace live_tests
