#include "common.h"
#include "config.h"
#include "LiveTestSupport.h"
#include "util/post_message.h"

#include <AUI/Util/kAUI.h>
#include <gmock/gmock.h>

namespace {

class TelegramMock final : public ITelegramClient {
public:
    MOCK_METHOD(AFuture<Object>, sendQuery, (td::td_api::object_ptr<td::td_api::Function>), (override));
    MOCK_METHOD(const AFuture<>&, waitForConnection, (), (const, noexcept, override));
    MOCK_METHOD(int64_t, myId, (), (const, override));
};

} // namespace

TEST(PostMessageTest, VoiceNoteUsesExplicitlyFreeMessageOptions) {
    auto telegram = _new<TelegramMock>();
    constexpr int64_t chatId = 4242;
    auto& mutableConfig = const_cast<Config&>(config());
    const auto previousPapikChatId = mutableConfig.papikChatId;
    mutableConfig.papikChatId = chatId;
    AUI_DEFER { mutableConfig.papikChatId = previousPapikChatId; };

    EXPECT_CALL(*telegram, sendQuery(testing::_))
        .WillOnce([](td::td_api::object_ptr<td::td_api::Function> function)
                      -> AFuture<ITelegramClient::Object> {
            if (function->get_id() != td::td_api::sendMessage::ID) {
                ADD_FAILURE() << "telegramPostMessage must send sendMessage";
                co_return td::td_api::make_object<td::td_api::error>(500, "wrong function");
            }
            const auto& request = static_cast<const td::td_api::sendMessage&>(*function);
            if (!request.options_) {
                ADD_FAILURE() << "telegramPostMessage must set messageSendOptions";
                co_return td::td_api::make_object<td::td_api::error>(500, "missing options");
            }
            EXPECT_EQ(request.options_->paid_message_star_count_, 0);
            EXPECT_FALSE(request.options_->allow_paid_broadcast_);
            if (!request.input_message_content_) {
                ADD_FAILURE() << "telegramPostMessage must set message content";
                co_return td::td_api::make_object<td::td_api::error>(500, "missing content");
            }
            EXPECT_EQ(request.input_message_content_->get_id(), td::td_api::inputMessageVoiceNote::ID);
            auto response = td::td_api::make_object<td::td_api::message>();
            response->chat_id_ = chatId;
            co_return response;
        });

    auto message = live_tests::await(util::telegramPostMessage(
        *telegram, chatId, "bounded media fixture", std::nullopt, TEST_DATA / "audio.ogg"));
    ASSERT_NE(message, nullptr);
    EXPECT_EQ(message->chat_id_, chatId);
}
