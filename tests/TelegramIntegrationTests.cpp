#include "config.h"
#include "LiveTestSupport.h"
#include "OpenAIMock.h"
#include <gmock/gmock.h>
#include "llmui/telegram.h"
#include "telegram/TelegramClientImpl.h"
#include "util/post_message.h"

using TelegramIntegration = live_tests::TelegramIntegration;

TEST_F(TelegramIntegration, AuthenticatesReadOnlyAndClosesCleanly) {
    auto telegram = _new<TelegramClientImpl>();
    live_tests::awaitTelegramAuthorization(*telegram);
    EXPECT_GT(telegram->myId(), 0);
    live_tests::await(telegram->close(), std::chrono::seconds(20));
}

TEST_F(TelegramIntegration, PostMessage) {
    if (!live_tests::enabled("KUNI_TEST_TELEGRAM_MUTATIONS"))
        GTEST_SKIP() << "PostMessage is a mutation; opt in with KUNI_TEST_TELEGRAM_MUTATIONS=1";
    const auto chatId = live_tests::environment().integer<int64_t>("KUNI_OWNER_CHAT_ID");
    ASSERT_TRUE(chatId && *chatId != 0) << "PostMessage requires an explicit nonzero KUNI_OWNER_CHAT_ID";
    auto telegram = _new<TelegramClientImpl>();
    live_tests::awaitTelegramAuthorization(*telegram);
    const auto message = live_tests::await(util::telegramPostMessage(*telegram, *chatId, "Hello"));
    ASSERT_NE(message, nullptr);
    EXPECT_EQ(message->chat_id_, *chatId);
}

TEST_F(TelegramIntegration, GiftMessage) {
    const auto chatId = live_tests::environment().integer<int64_t>("KUNI_TEST_TELEGRAM_CHAT_ID");
    const auto messageId = live_tests::environment().integer<int64_t>("KUNI_TEST_TELEGRAM_MESSAGE_ID");
    ASSERT_TRUE(chatId && *chatId != 0) << "GiftMessage requires an explicit KUNI_TEST_TELEGRAM_CHAT_ID";
    ASSERT_TRUE(messageId && *messageId > 0) << "GiftMessage requires an explicit KUNI_TEST_TELEGRAM_MESSAGE_ID";
    auto telegram = _new<TelegramClientImpl>();
    live_tests::awaitTelegramAuthorization(*telegram);
    const auto message = live_tests::await(telegram->getMessage(*chatId, *messageId));
    ASSERT_NE(message, nullptr);
    EXPECT_EQ(message->chat_id_, *chatId);
    EXPECT_EQ(message->id_, *messageId);
    ASSERT_NE(message->content_, nullptr);
    ASSERT_EQ(message->content_->get_id(), td::td_api::messageGift::ID);
    EXPECT_EQ(llmui::extractMessageTypeAndText(*message), "[gift]");
}

namespace {
class GiftTelegramMock : public ITelegramClient {
public:
    MOCK_METHOD(AFuture<Object>, sendQuery, (td::td_api::object_ptr<td::td_api::Function>), (override));
    MOCK_METHOD(const AFuture<>&, waitForConnection, (), (const, noexcept, override));
    MOCK_METHOD(int64_t, myId, (), (const, override));
};
} // namespace

TEST(TelegramGiftFormatting, FormatsStickerGiftWithoutNetworkOrProvider) {
    testing::StrictMock<GiftTelegramMock> telegram;
    testing::StrictMock<OpenAIMock> openAI;
    EXPECT_CALL(telegram, myId()).WillRepeatedly(testing::Return(1));
    EXPECT_CALL(telegram, sendQuery(testing::_)).WillOnce([](auto query) -> AFuture<ITelegramClient::Object> {
        EXPECT_EQ(query->get_id(), td::td_api::getUser::ID);
        auto user = td::td_api::make_object<td::td_api::user>();
        user->id_ = 7;
        user->first_name_ = "Gift";
        user->last_name_ = "Sender";
        user->usernames_ = td::td_api::make_object<td::td_api::usernames>();
        user->usernames_->active_usernames_ = { "fixture_sender" };
        co_return user;
    });
    td::td_api::message message;
    message.id_ = 101;
    message.chat_id_ = 42;
    message.date_ = 0;
    message.sender_id_ = td::td_api::make_object<td::td_api::messageSenderUser>(7);
    auto gift = td::td_api::make_object<td::td_api::messageGift>();
    gift->text_ = td::td_api::make_object<td::td_api::formattedText>();
    gift->text_->text_ = "Gift fixture 😊";
    gift->gift_ = td::td_api::make_object<td::td_api::gift>();
    gift->gift_->star_count_ = 25;
    gift->gift_->sticker_ = td::td_api::make_object<td::td_api::sticker>();
    gift->gift_->sticker_->emoji_ = "🌹";
    auto file = td::td_api::make_object<td::td_api::file>();
    file->local_ = td::td_api::make_object<td::td_api::localFile>();
    file->local_->is_downloading_completed_ = true;
    file->local_->path_ = "kuni-test-nonexistent-gift-sticker.webm";
    gift->gift_->sticker_->sticker_ = std::move(file);
    message.content_ = std::move(gift);
    td::td_api::chat chat;
    chat.id_ = message.chat_id_;
    chat.last_read_inbox_message_id_ = message.id_ + 1;
    chat.type_ = td::td_api::make_object<td::td_api::chatTypePrivate>();

    const auto formatting = live_tests::await(llmui::formatChatHistoryMessage(telegram, message, chat, openAI, {}));
    static constexpr auto expected = R"GIFT(<message message_id="101" date="1970-01-01 00:00:00" sender="Gift Sender (@fixture_sender)">
<gift cost="25 stars" text="Gift fixture 😊" emoji="🌹" description>
This media type is not supported
</gift cost="25 stars" text="Gift fixture 😊" emoji="🌹">[gift]
</message message_id="101" date="1970-01-01 00:00:00" sender="Gift Sender (@fixture_sender)">
)GIFT";
    EXPECT_EQ(formatting, expected);
}
