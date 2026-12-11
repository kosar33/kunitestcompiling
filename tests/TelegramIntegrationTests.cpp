#include "config.h"
#include "LiveTestSupport.h"
#include "OpenAIMock.h"
#include <gmock/gmock.h>
#include "llmui/telegram.h"
#include "telegram/TelegramClientImpl.h"
#include "util/post_message.h"
#include "TelegramInteractiveCheck.h"

#include <filesystem>
#include <memory>
#if !defined(_WIN32)
#include <sys/resource.h>
#endif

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
void runInteractiveParticipantPhase(telegram_interactive::Phase phase) {
    const auto& env = live_tests::environment();
    const auto groupReceiptPath = env.get("KUNI_TEST_TELEGRAM_GROUP_RECEIPT");
    const auto receiptPrefix = env.get("KUNI_TEST_TELEGRAM_INTERACTIVE_RECEIPT_PREFIX");
    if (!groupReceiptPath || groupReceiptPath->empty() || !receiptPrefix || receiptPrefix->empty()) {
        FAIL() << "Interactive Telegram test needs explicit private group-receipt and receipt-prefix paths";
    }
    if (config().papikChatId <= 0) {
        FAIL() << "Interactive Telegram test needs a positive KUNI_OWNER_CHAT_ID";
    }

    telegram_interactive::VerifiedGroupReceipt group;
    try {
        group = telegram_interactive::readVerifiedGroupReceipt(*groupReceiptPath);
    } catch (...) {
        FAIL() << "Verified test-group receipt rejected (details redacted)";
    }
    const auto suffix = phase == telegram_interactive::Phase::Inspect ? "-inspect.receipt" : "-add.receipt";
    auto receiptPath = std::filesystem::path(*receiptPrefix + suffix);
    std::unique_ptr<telegram_interactive::PrivateReceipt> receipt;
    try {
        receipt = std::make_unique<telegram_interactive::PrivateReceipt>(receiptPath);
        telegram_interactive::Result initial;
        initial.phase = phase == telegram_interactive::Phase::Inspect ? "inspect" : "add_papik";
        initial.groupId = group.chatId;
        initial.papikId = config().papikChatId;
        receipt->save(initial);
    } catch (...) {
        FAIL() << "Interactive Telegram receipt could not be reserved (details redacted)";
    }

#if !defined(_WIN32)
    struct rlimit coreLimit {};
    if (::getrlimit(RLIMIT_CORE, &coreLimit) != 0) {
        FAIL() << "Unable to disable core dumps for Telegram test";
    }
    coreLimit.rlim_cur = 0;
    if (::setrlimit(RLIMIT_CORE, &coreLimit) != 0) {
        FAIL() << "Unable to disable core dumps for Telegram test";
    }
#endif

    td::ClientManager::execute(td::td_api::make_object<td::td_api::setLogVerbosityLevel>(0));
    auto telegram = _new<TelegramClientImpl>(false); // Existing session only; never consume login input.
    telegram_interactive::Result result;
    bool resultReceived = false;
    try {
        live_tests::awaitTelegramAuthorization(*telegram);
        result = live_tests::await(telegram_interactive::run(
            *telegram, group.chatId, config().papikChatId, phase,
            phase == telegram_interactive::Phase::Inspect
                || (live_tests::enabled("KUNI_TEST_TELEGRAM_MUTATIONS")
                    && live_tests::enabled("KUNI_TEST_TELEGRAM_CONFIRM_ADD_PAPIK")),
            *receipt));
        resultReceived = true;
    } catch (...) {
        result.phase = phase == telegram_interactive::Phase::Inspect ? "inspect" : "add_papik";
        result.status = "failed_do_not_repeat";
        result.errorClass = "telegram_session_failed_details_redacted";
        result.groupId = group.chatId;
        result.papikId = config().papikChatId;
    }

    try {
        live_tests::await(telegram->close(), std::chrono::seconds(20));
        result.closeCompleted = true;
    } catch (...) {
        result.status = "failed_do_not_repeat";
        result.errorClass = "bounded_close_failed";
    }
    if (resultReceived) {
        try {
            receipt->save(result);
        } catch (...) {
            result.status = "failed_do_not_repeat";
            result.errorClass = "receipt_write_failed";
        }
    }

    EXPECT_EQ(result.status, "passed") << "result details redacted; inspect the private receipt";
    EXPECT_TRUE(result.closeCompleted);
    EXPECT_LE(result.mutationRequests,
              phase == telegram_interactive::Phase::Inspect ? 0 : 1);
}

bool pathAlreadyReserved(const std::string& path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    return !error && status.type() != std::filesystem::file_type::not_found;
}

void runInteractivePapikDm() {
    const auto& env = live_tests::environment();
    const auto receiptPath = env.get("KUNI_TEST_TELEGRAM_DM_RECEIPT");
    static constexpr auto messageText = "Kuni interactive check: direct message delivery test.";
    ASSERT_TRUE(receiptPath && !receiptPath->empty())
        << "Papik DM requires an explicit private receipt path";
    if (config().papikChatId <= 0)
        FAIL() << "Papik DM requires a positive KUNI_OWNER_CHAT_ID";
    if (pathAlreadyReserved(*receiptPath))
        GTEST_SKIP() << "A Papik DM receipt already exists; never repeat the visible message";

    std::unique_ptr<telegram_interactive::PrivateReceipt> receipt;
    try {
        receipt = std::make_unique<telegram_interactive::PrivateReceipt>(*receiptPath);
        telegram_interactive::Result initial;
        initial.phase = "send_papik_dm";
        initial.papikId = config().papikChatId;
        initial.messageText = messageText;
        receipt->save(initial);
    } catch (...) {
        FAIL() << "Papik DM receipt could not be reserved (details redacted)";
    }

#if !defined(_WIN32)
    struct rlimit coreLimit {};
    ASSERT_EQ(::getrlimit(RLIMIT_CORE, &coreLimit), 0);
    coreLimit.rlim_cur = 0;
    ASSERT_EQ(::setrlimit(RLIMIT_CORE, &coreLimit), 0);
#endif

    td::ClientManager::execute(td::td_api::make_object<td::td_api::setLogVerbosityLevel>(0));
    auto telegram = _new<TelegramClientImpl>(false);
    telegram_interactive::Result result;
    bool resultReceived = false;
    try {
        live_tests::awaitTelegramAuthorization(*telegram);
        result = live_tests::await(telegram_interactive::sendPapikDirectMessage(
            *telegram, config().papikChatId, messageText,
            live_tests::enabled("KUNI_TEST_TELEGRAM_CONFIRM_SEND_DM"), *receipt),
            std::chrono::seconds(75));
        resultReceived = true;
    } catch (...) {
        result.phase = "send_papik_dm";
        result.status = "outcome_unknown_do_not_retry";
        result.errorClass = "telegram_session_failed_details_redacted";
        result.papikId = config().papikChatId;
        result.messageText = messageText;
    }
    try {
        live_tests::await(telegram->close(), std::chrono::seconds(20));
        result.closeCompleted = true;
    } catch (...) {
        result.status = result.sendOutcome == "confirmed" ? "sent_unverified_close" : "outcome_unknown_do_not_retry";
        result.errorClass = "bounded_close_failed";
    }
    if (resultReceived) {
        if (result.status == "passed" && result.closeCompleted) result.status = "sent";
        else if (result.sendOutcome == "confirmed") result.status = "sent_unverified_close";
        try {
            receipt->save(result);
        } catch (...) {
            result.status = "failed_do_not_repeat";
            result.errorClass = "receipt_write_failed";
        }
    }
    EXPECT_EQ(result.status, "sent") << "details redacted; inspect the private receipt";
    EXPECT_EQ(result.sendOutcome, "confirmed");
    EXPECT_EQ(result.sendRequests, 1);
    EXPECT_EQ(result.mutationRequests, 1);
    EXPECT_TRUE(result.closeCompleted);
}

void runInteractivePapikDmRead() {
    const auto& env = live_tests::environment();
    const auto sendReceiptPath = env.get("KUNI_TEST_TELEGRAM_DM_RECEIPT");
    const auto readReceiptPath = env.get("KUNI_TEST_TELEGRAM_DM_READ_RECEIPT");
    ASSERT_TRUE(sendReceiptPath && !sendReceiptPath->empty()
                && readReceiptPath && !readReceiptPath->empty())
        << "Papik DM read requires explicit send and read receipt paths";

    telegram_interactive::VerifiedDmReceipt sent;
    try {
        sent = telegram_interactive::readVerifiedDmReceipt(*sendReceiptPath);
    } catch (...) {
        FAIL() << "Verified Papik DM receipt rejected (details redacted)";
    }
    if (sent.papikId != config().papikChatId)
        FAIL() << "Papik DM receipt target does not match current private configuration";
    if (pathAlreadyReserved(*readReceiptPath))
        GTEST_SKIP() << "A Papik DM read receipt already exists; never repeat the bounded read";

    std::unique_ptr<telegram_interactive::PrivateReceipt> receipt;
    try {
        receipt = std::make_unique<telegram_interactive::PrivateReceipt>(*readReceiptPath);
        telegram_interactive::Result initial;
        initial.phase = "read_papik_dm";
        initial.chatId = sent.chatId;
        initial.papikId = sent.papikId;
        initial.messageId = sent.messageId;
        receipt->save(initial);
    } catch (...) {
        FAIL() << "Papik DM read receipt could not be reserved (details redacted)";
    }

#if !defined(_WIN32)
    struct rlimit coreLimit {};
    ASSERT_EQ(::getrlimit(RLIMIT_CORE, &coreLimit), 0);
    coreLimit.rlim_cur = 0;
    ASSERT_EQ(::setrlimit(RLIMIT_CORE, &coreLimit), 0);
#endif

    td::ClientManager::execute(td::td_api::make_object<td::td_api::setLogVerbosityLevel>(0));
    auto telegram = _new<TelegramClientImpl>(false);
    telegram_interactive::Result result;
    bool resultReceived = false;
    try {
        live_tests::awaitTelegramAuthorization(*telegram);
        result = live_tests::await(telegram_interactive::readPapikDirectReply(
            *telegram, sent, *receipt), std::chrono::seconds(60));
        resultReceived = true;
    } catch (...) {
        result.phase = "read_papik_dm";
        result.status = "outcome_unknown_do_not_retry";
        result.errorClass = "telegram_session_failed_details_redacted";
        result.papikId = sent.papikId;
        result.chatId = sent.chatId;
        result.messageId = sent.messageId;
    }
    try {
        live_tests::await(telegram->close(), std::chrono::seconds(20));
        result.closeCompleted = true;
    } catch (...) {
        result.status = "outcome_unknown_do_not_retry";
        result.errorClass = "bounded_close_failed";
    }
    if (resultReceived) {
        if (result.status == "passed" && result.closeCompleted) result.status = "read";
        try {
            receipt->save(result);
        } catch (...) {
            result.status = "failed_do_not_repeat";
            result.errorClass = "receipt_write_failed";
        }
    }
    EXPECT_EQ(result.status, "read") << "details redacted; inspect the private receipt";
    EXPECT_TRUE(result.replyFound);
    EXPECT_TRUE(result.targetVerified);
    EXPECT_EQ(result.readRequests, 1);
    EXPECT_TRUE(result.closeCompleted);
}

void runInteractiveCreateGroup() {
    const auto& env = live_tests::environment();
    const auto receiptPath = env.get("KUNI_TEST_TELEGRAM_GROUP_RECEIPT");
    ASSERT_TRUE(receiptPath && !receiptPath->empty())
        << "Group creation requires an explicit private receipt path";
    if (pathAlreadyReserved(*receiptPath))
        GTEST_SKIP() << "A group-operation receipt already exists; never repeat creation";

    std::unique_ptr<telegram_interactive::PrivateReceipt> receipt;
    try {
        receipt = std::make_unique<telegram_interactive::PrivateReceipt>(*receiptPath);
        telegram_interactive::Result initial;
        initial.phase = "create_group";
        initial.title = "Kuni interactive test";
        receipt->save(initial);
    } catch (...) {
        FAIL() << "Group creation receipt could not be reserved (details redacted)";
    }

#if !defined(_WIN32)
    struct rlimit coreLimit {};
    ASSERT_EQ(::getrlimit(RLIMIT_CORE, &coreLimit), 0);
    coreLimit.rlim_cur = 0;
    ASSERT_EQ(::setrlimit(RLIMIT_CORE, &coreLimit), 0);
#endif

    td::ClientManager::execute(td::td_api::make_object<td::td_api::setLogVerbosityLevel>(0));
    auto telegram = _new<TelegramClientImpl>(false);
    telegram_interactive::Result result;
    bool resultReceived = false;
    try {
        live_tests::awaitTelegramAuthorization(*telegram);
        result = live_tests::await(telegram_interactive::createSelfOnlyGroup(
            *telegram, "Kuni interactive test",
            live_tests::enabled("KUNI_TEST_TELEGRAM_CONFIRM_CREATE_GROUP"), *receipt),
            std::chrono::seconds(75));
        resultReceived = true;
    } catch (...) {
        result.phase = "create_group";
        result.status = "outcome_unknown_do_not_retry";
        result.errorClass = "telegram_session_failed_details_redacted";
    }
    try {
        live_tests::await(telegram->close(), std::chrono::seconds(20));
        result.closeCompleted = true;
    } catch (...) {
        result.status = result.creationOutcome == "confirmed" ? "created_unverified" : "outcome_unknown_do_not_retry";
        result.errorClass = "bounded_close_failed";
    }
    if (resultReceived) {
        if (result.status == "passed" && result.closeCompleted) result.status = "created";
        else if (result.creationOutcome == "confirmed") result.status = "created_unverified";
        try {
            receipt->save(result);
        } catch (...) {
            result.status = result.creationOutcome == "confirmed" ? "created_unverified" : "failed_do_not_repeat";
            result.errorClass = "receipt_write_failed";
        }
    }
    EXPECT_EQ(result.status, "created") << "details redacted; inspect the private receipt";
    EXPECT_TRUE(result.selfOnlyVerified);
    EXPECT_TRUE(result.closeCompleted);
    EXPECT_EQ(result.createRequests, 1);
}

void runInteractiveSelfOnlyTextSmoke() {
    const auto& env = live_tests::environment();
    const auto groupReceiptPath = env.get("KUNI_TEST_TELEGRAM_GROUP_RECEIPT");
    const auto textReceiptPath = env.get("KUNI_TEST_TELEGRAM_GROUP_TEXT_RECEIPT");
    ASSERT_TRUE(groupReceiptPath && !groupReceiptPath->empty() && textReceiptPath && !textReceiptPath->empty())
        << "Text smoke requires explicit private group and text receipt paths";

    telegram_interactive::VerifiedGroupReceipt group;
    try {
        group = telegram_interactive::readVerifiedGroupReceipt(*groupReceiptPath);
    } catch (...) {
        FAIL() << "Verified group receipt rejected (details redacted)";
    }
    if (pathAlreadyReserved(*textReceiptPath))
        GTEST_SKIP() << "A text-send receipt already exists; never repeat the visible message";

    std::unique_ptr<telegram_interactive::PrivateReceipt> receipt;
    try {
        receipt = std::make_unique<telegram_interactive::PrivateReceipt>(*textReceiptPath);
        telegram_interactive::Result initial;
        initial.phase = "send_group_text";
        initial.groupId = group.chatId;
        initial.title = group.title;
        initial.messageText = "Kuni interactive check: text delivery test.";
        receipt->save(initial);
    } catch (...) {
        FAIL() << "Text receipt could not be reserved (details redacted)";
    }

#if !defined(_WIN32)
    struct rlimit coreLimit {};
    ASSERT_EQ(::getrlimit(RLIMIT_CORE, &coreLimit), 0);
    coreLimit.rlim_cur = 0;
    ASSERT_EQ(::setrlimit(RLIMIT_CORE, &coreLimit), 0);
#endif

    td::ClientManager::execute(td::td_api::make_object<td::td_api::setLogVerbosityLevel>(0));
    auto telegram = _new<TelegramClientImpl>(false);
    telegram_interactive::Result result;
    bool resultReceived = false;
    try {
        live_tests::awaitTelegramAuthorization(*telegram);
        result = live_tests::await(telegram_interactive::sendSelfOnlyGroupText(
            *telegram, group.chatId, group.title, "Kuni interactive check: text delivery test.",
            live_tests::enabled("KUNI_TEST_TELEGRAM_CONFIRM_SEND_TEXT"), *receipt),
            std::chrono::seconds(75));
        resultReceived = true;
    } catch (...) {
        result.phase = "send_group_text";
        result.status = "outcome_unknown_do_not_retry";
        result.errorClass = "telegram_session_failed_details_redacted";
        result.groupId = group.chatId;
        result.title = group.title;
        result.messageText = "Kuni interactive check: text delivery test.";
    }
    try {
        live_tests::await(telegram->close(), std::chrono::seconds(20));
        result.closeCompleted = true;
    } catch (...) {
        result.status = result.sendOutcome == "confirmed" ? "sent_unverified_close" : "outcome_unknown_do_not_retry";
        result.errorClass = "bounded_close_failed";
    }
    if (resultReceived) {
        if (result.status == "passed" && result.closeCompleted) result.status = "sent";
        else if (result.sendOutcome == "confirmed") result.status = "sent_unverified_close";
        try {
            receipt->save(result);
        } catch (...) {
            result.status = "failed_do_not_repeat";
            result.errorClass = "receipt_write_failed";
        }
    }
    EXPECT_EQ(result.status, "sent") << "details redacted; inspect the private receipt";
    EXPECT_EQ(result.sendOutcome, "confirmed");
    EXPECT_EQ(result.sendRequests, 1);
    EXPECT_TRUE(result.closeCompleted);
}
} // namespace

TEST_F(TelegramIntegration, InteractiveParticipantInspect) {
    if (!live_tests::enabled("KUNI_TEST_TELEGRAM_INTERACTIVE"))
        GTEST_SKIP() << "Opt in with KUNI_TEST_TELEGRAM_INTERACTIVE=1";
    runInteractiveParticipantPhase(telegram_interactive::Phase::Inspect);
}

TEST_F(TelegramIntegration, InteractiveParticipantAddPapik) {
    if (!live_tests::enabled("KUNI_TEST_TELEGRAM_INTERACTIVE"))
        GTEST_SKIP() << "Opt in with KUNI_TEST_TELEGRAM_INTERACTIVE=1";
    if (!live_tests::enabled("KUNI_TEST_TELEGRAM_MUTATIONS")
        || !live_tests::enabled("KUNI_TEST_TELEGRAM_CONFIRM_ADD_PAPIK")) {
        GTEST_SKIP() << "Add requires both mutation and Papik-specific confirmation gates";
    }
    runInteractiveParticipantPhase(telegram_interactive::Phase::AddPapik);
}

TEST_F(TelegramIntegration, InteractiveCreateSelfOnlyGroup) {
    if (!live_tests::enabled("KUNI_TEST_TELEGRAM_INTERACTIVE")
        || !live_tests::enabled("KUNI_TEST_TELEGRAM_MUTATIONS")
        || !live_tests::enabled("KUNI_TEST_TELEGRAM_CONFIRM_CREATE_GROUP")) {
        GTEST_SKIP() << "Create requires interactive, mutation, and create-specific confirmation gates";
    }
    runInteractiveCreateGroup();
}

TEST_F(TelegramIntegration, InteractiveSelfOnlyGroupTextSmoke) {
    if (!live_tests::enabled("KUNI_TEST_TELEGRAM_INTERACTIVE")
        || !live_tests::enabled("KUNI_TEST_TELEGRAM_MUTATIONS")
        || !live_tests::enabled("KUNI_TEST_TELEGRAM_CONFIRM_SEND_TEXT")) {
        GTEST_SKIP() << "Text send requires interactive, mutation, and send-specific confirmation gates";
    }
    runInteractiveSelfOnlyTextSmoke();
}

TEST_F(TelegramIntegration, InteractivePapikDirectMessage) {
    if (!live_tests::enabled("KUNI_TEST_TELEGRAM_INTERACTIVE")
        || !live_tests::enabled("KUNI_TEST_TELEGRAM_MUTATIONS")
        || !live_tests::enabled("KUNI_TEST_TELEGRAM_CONFIRM_SEND_DM")) {
        GTEST_SKIP() << "Papik DM requires interactive, mutation, and DM-specific confirmation gates";
    }
    runInteractivePapikDm();
}

TEST_F(TelegramIntegration, InteractivePapikDirectMessageRead) {
    if (!live_tests::enabled("KUNI_TEST_TELEGRAM_INTERACTIVE")) {
        GTEST_SKIP() << "Papik DM read requires KUNI_TEST_TELEGRAM_INTERACTIVE=1";
    }
    runInteractivePapikDmRead();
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
