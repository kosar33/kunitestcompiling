#include "TelegramInteractiveCheck.h"

#include "AUI/Json/AJson.h"
#include "util/await_synchronously.h"

#include <gtest/gtest.h>

#include <functional>
#include <fstream>
#include <sstream>
#include <stdexcept>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {
using namespace telegram_interactive;
using namespace td::td_api;
using TdObject = ITelegramClient::Object;

class MemoryReceipt final : public ReceiptSink {
public:
    void save(const Result& result) override {
        if (failPending && result.status == "pending") throw std::runtime_error("private fixture failure");
        states.push_back(result);
    }
    bool failPending = false;
    std::vector<Result> states;
};

class ScriptedTelegram final : public ITelegramClient, public AObject {
public:
    using Step = std::function<AFuture<TdObject>(Function&)>;

    AFuture<TdObject> sendQuery(object_ptr<Function> function) override {
        ++requests;
        if (steps.empty()) {
            unexpectedRequest = true;
            co_return make_object<error>(500, "unexpected private fixture request");
        }
        auto step = std::move(steps.front());
        steps.erase(steps.begin());
        co_return co_await step(*function);
    }

    const AFuture<>& waitForConnection() const noexcept override { return connected; }
    int64_t myId() const override { return me; }

    void emitEvent(td::td_api::object_ptr<td::td_api::Object> event) {
        auto shared = aui::ptr::manage_shared(event.release());
        emit onEvent(shared);
    }

    int64_t me = 100;
    int requests = 0;
    bool unexpectedRequest = false;
    std::vector<Step> steps;
    AFuture<> connected;
};

TdObject successfulChat(int64_t id = -500, std::string title = "Kuni interactive test") {
    auto result = make_object<chat>();
    result->id_ = id;
    result->title_ = std::move(title);
    auto type = make_object<chatTypeBasicGroup>();
    type->basic_group_id_ = 50;
    result->type_ = std::move(type);
    return result;
}

TdObject successfulBasicGroup(int memberCount = 1) {
    auto result = make_object<basicGroup>();
    result->id_ = 50;
    result->member_count_ = memberCount;
    result->is_active_ = true;
    auto creator = make_object<chatMemberStatusCreator>();
    creator->is_member_ = true;
    result->status_ = std::move(creator);
    return result;
}

TdObject successfulGroupInfo(std::vector<int64_t> ids = {100}) {
    auto result = make_object<basicGroupFullInfo>();
    result->creator_user_id_ = 100;
    for (const auto id : ids) {
        auto member = make_object<chatMember>();
        member->member_id_ = make_object<messageSenderUser>(id);
        if (id == 100) {
            member->status_ = make_object<chatMemberStatusCreator>();
        } else {
            member->status_ = make_object<chatMemberStatusMember>();
        }
        result->members_.push_back(std::move(member));
    }
    return result;
}

td::td_api::object_ptr<message> sentTextMessage(int64_t messageId, int64_t chatId,
                                                 std::string_view text, bool pending) {
    auto result = make_object<message>();
    result->id_ = messageId;
    result->chat_id_ = chatId;
    result->is_outgoing_ = true;
    result->content_ = make_object<messageText>();
    auto& content = static_cast<messageText&>(*result->content_);
    content.text_ = make_object<formattedText>();
    content.text_->text_ = text;
    if (pending) result->sending_state_ = make_object<messageSendingStatePending>();
    return result;
}

TdObject successfulPapikUser(int64_t id = 200, int64_t paidMessageStars = 0) {
    auto result = make_object<user>();
    result->id_ = id;
    result->type_ = make_object<userTypeRegular>();
    result->paid_message_star_count_ = paidMessageStars;
    return result;
}

TdObject successfulPrivateChat(int64_t userId = 200) {
    auto result = make_object<chat>();
    result->id_ = userId;
    result->title_ = "Papik";
    result->type_ = make_object<chatTypePrivate>();
    static_cast<chatTypePrivate&>(*result->type_).user_id_ = userId;
    return result;
}

TdObject successfulReplyHistory(int64_t chatId = 200, int64_t sentMessageId = 700,
                                int64_t papikId = 200,
                                std::string_view replyText = "Papik reply fixture") {
    auto result = make_object<messages>();
    auto reply = sentTextMessage(sentMessageId + 1, chatId, replyText, false);
    reply->is_outgoing_ = false;
    reply->sender_id_ = make_object<messageSenderUser>(papikId);
    result->messages_.push_back(std::move(reply));
    return result;
}

void scriptGroupVerification(ScriptedTelegram& telegram, std::vector<int64_t> ids = {100}) {
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), getChat::ID);
        EXPECT_EQ(static_cast<getChat&>(function).chat_id_, -500);
        co_return successfulChat();
    });
    const auto memberCount = ids.size();
    telegram.steps.emplace_back([memberCount](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), getBasicGroup::ID);
        EXPECT_EQ(static_cast<getBasicGroup&>(function).basic_group_id_, 50);
        co_return successfulBasicGroup(static_cast<int>(memberCount));
    });
    telegram.steps.emplace_back([ids = std::move(ids)](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), getBasicGroupFullInfo::ID);
        EXPECT_EQ(static_cast<getBasicGroupFullInfo&>(function).basic_group_id_, 50);
        co_return successfulGroupInfo(ids);
    });
}

class TemporaryDirectory {
public:
    TemporaryDirectory() {
#if !defined(_WIN32)
        auto pattern = (std::filesystem::temp_directory_path() / "kuni-telegram-check-XXXXXX").string();
        std::vector<char> writable(pattern.begin(), pattern.end());
        writable.push_back('\0');
        const auto* created = ::mkdtemp(writable.data());
        if (!created) throw std::runtime_error("temporary directory unavailable");
        path = created;
#else
        throw std::runtime_error("POSIX fixture required");
#endif
    }
    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
    std::filesystem::path path;
};

TEST(TelegramInteractiveCheck, InspectChecksRolesAndExactGroupWithoutMutation) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    scriptGroupVerification(telegram);

    const auto result = util::await_synchronously(run(telegram, -500, 200, Phase::Inspect, false, receipt));

    EXPECT_EQ(result.status, "passed");
    EXPECT_TRUE(result.rolesDistinct);
    EXPECT_TRUE(result.groupVerified);
    EXPECT_TRUE(result.selfOnlyVerified);
    EXPECT_FALSE(result.papikIsMember);
    EXPECT_EQ(result.memberCount, 1);
    EXPECT_EQ(result.mutationRequests, 0);
    EXPECT_EQ(telegram.requests, 3);
    EXPECT_FALSE(telegram.unexpectedRequest);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, SameUserRefusesBeforeAnyTdlibRequest) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    telegram.me = 200;

    const auto result = util::await_synchronously(run(telegram, -500, 200, Phase::AddPapik, true, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "papik_must_differ_from_kuni");
    EXPECT_EQ(telegram.requests, 0);
    EXPECT_EQ(result.mutationRequests, 0);
}

TEST(TelegramInteractiveCheck, MissingAddConfirmationRefusesBeforeTdlibRequest) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;

    const auto result = util::await_synchronously(run(telegram, -500, 200, Phase::AddPapik, false, receipt));

    EXPECT_EQ(result.errorClass, "explicit_add_confirmation_required");
    EXPECT_EQ(telegram.requests, 0);
}

TEST(TelegramInteractiveCheck, UnrelatedGroupMemberBlocksAdd) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    scriptGroupVerification(telegram, {100, 300});

    const auto result = util::await_synchronously(run(telegram, -500, 200, Phase::AddPapik, true, receipt));

    EXPECT_EQ(result.errorClass, "unrelated_group_member_present");
    EXPECT_EQ(result.mutationRequests, 0);
    EXPECT_EQ(telegram.requests, 3);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, AddFlushesReceiptBeforeOneExactInviteAndVerifiesMembership) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    scriptGroupVerification(telegram);
    telegram.steps.emplace_back([&receipt](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), addChatMember::ID);
        auto& add = static_cast<addChatMember&>(function);
        EXPECT_EQ(add.chat_id_, -500);
        EXPECT_EQ(add.user_id_, 200);
        EXPECT_EQ(add.forward_limit_, 0);
        EXPECT_GE(receipt.states.size(), 4U);
        if (receipt.states.size() >= 4U) {
            const auto& pending = receipt.states.back();
            EXPECT_EQ(pending.status, "pending");
            EXPECT_EQ(pending.addOutcome, "unknown_do_not_retry");
            EXPECT_EQ(pending.mutationRequests, 1);
        }
        auto result = make_object<failedToAddMembers>();
        co_return result;
    });
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), getChatMember::ID);
        auto& query = static_cast<getChatMember&>(function);
        EXPECT_EQ(query.chat_id_, -500);
        EXPECT_NE(query.member_id_, nullptr);
        if (query.member_id_) {
            EXPECT_EQ(query.member_id_->get_id(), messageSenderUser::ID);
            if (query.member_id_->get_id() == messageSenderUser::ID)
                EXPECT_EQ(static_cast<messageSenderUser&>(*query.member_id_).user_id_, 200);
        }
        auto result = make_object<chatMember>();
        result->member_id_ = make_object<messageSenderUser>(200);
        result->status_ = make_object<chatMemberStatusMember>();
        co_return result;
    });

    const auto result = util::await_synchronously(run(telegram, -500, 200, Phase::AddPapik, true, receipt));

    EXPECT_EQ(result.status, "passed");
    EXPECT_EQ(result.addOutcome, "added_and_verified");
    EXPECT_TRUE(result.papikIsMember);
    EXPECT_FALSE(result.selfOnlyVerified);
    EXPECT_EQ(result.memberCount, 2);
    EXPECT_EQ(result.mutationRequests, 1);
    EXPECT_EQ(telegram.requests, 5);
    EXPECT_FALSE(telegram.unexpectedRequest);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, FailedInviteResultDoesNotQueryOrClaimMembership) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    scriptGroupVerification(telegram);
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), addChatMember::ID);
        auto result = make_object<failedToAddMembers>();
        auto failed = make_object<failedToAddMember>();
        failed->user_id_ = 200;
        result->failed_to_add_members_.push_back(std::move(failed));
        co_return result;
    });

    const auto result = util::await_synchronously(run(telegram, -500, 200, Phase::AddPapik, true, receipt));

    EXPECT_EQ(result.errorClass, "papik_privacy_or_invite_restriction");
    EXPECT_EQ(result.addOutcome, "unknown_do_not_retry");
    EXPECT_FALSE(result.papikIsMember);
    EXPECT_EQ(result.mutationRequests, 1);
    EXPECT_EQ(telegram.requests, 4);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, ErrorDetailsAreNeverCopiedIntoResultOrReceipt) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    scriptGroupVerification(telegram);
    telegram.steps.emplace_back([](Function&) -> AFuture<TdObject> {
        co_return make_object<error>(400, "RAW PRIVATE TELEGRAM ERROR");
    });

    const auto result = util::await_synchronously(run(telegram, -500, 200, Phase::AddPapik, true, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "telegram_operation_failed_details_redacted");
    EXPECT_EQ(result.addOutcome, "unknown_do_not_retry");
    EXPECT_TRUE(receipt.states.size() >= 2U);
    EXPECT_EQ(result.mutationRequests, 1);
}

TEST(TelegramInteractiveCheck, PendingReceiptFailurePreventsInvite) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    scriptGroupVerification(telegram);
    receipt.failPending = true;

    const auto result = util::await_synchronously(run(telegram, -500, 200, Phase::AddPapik, true, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "receipt_write_failed");
    EXPECT_EQ(result.mutationRequests, 0);
    EXPECT_EQ(telegram.requests, 3);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, CreateGroupFlushesPendingBeforeOneEmptyMemberRequestAndVerifiesSelfOnly) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), createNewBasicGroupChat::ID);
        const auto& request = static_cast<const createNewBasicGroupChat&>(function);
        EXPECT_TRUE(request.user_ids_.empty());
        EXPECT_EQ(request.title_, "Kuni interactive test");
        EXPECT_EQ(request.message_auto_delete_time_, 0);
        auto created = make_object<createdBasicGroupChat>();
        created->chat_id_ = -500;
        co_return created;
    });
    scriptGroupVerification(telegram);

    const auto result = util::await_synchronously(
        createSelfOnlyGroup(telegram, "Kuni interactive test", true, receipt));

    EXPECT_EQ(result.status, "passed");
    EXPECT_EQ(result.creationOutcome, "confirmed");
    EXPECT_TRUE(result.selfOnlyVerified);
    EXPECT_EQ(result.createRequests, 1);
    EXPECT_EQ(result.groupId, -500);
    EXPECT_EQ(telegram.requests, 4);
    ASSERT_GE(receipt.states.size(), 3U);
    EXPECT_EQ(receipt.states[1].status, "pending");
    EXPECT_EQ(receipt.states[1].creationOutcome, "unknown");
    EXPECT_EQ(receipt.states[1].createRequests, 1);
}

TEST(TelegramInteractiveCheck, CreateGroupWithoutConfirmationSendsNoRequest) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;

    const auto result = util::await_synchronously(
        createSelfOnlyGroup(telegram, "Kuni interactive test", false, receipt));

    EXPECT_EQ(result.errorClass, "explicit_group_creation_confirmation_required");
    EXPECT_EQ(result.createRequests, 0);
    EXPECT_EQ(telegram.requests, 0);
}

TEST(TelegramInteractiveCheck, CreateGroupPendingReceiptFailurePreventsRequest) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    receipt.failPending = true;

    const auto result = util::await_synchronously(
        createSelfOnlyGroup(telegram, "Kuni interactive test", true, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "receipt_write_failed");
    EXPECT_EQ(result.creationOutcome, "not_sent");
    EXPECT_EQ(result.createRequests, 0);
    EXPECT_EQ(telegram.requests, 0);
}

TEST(TelegramInteractiveCheck, GroupTextSmokeFlushesReceiptAndWaitsForExactSendSuccess) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    scriptGroupVerification(telegram);
    telegram.steps.emplace_back([&telegram, &receipt](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), sendMessage::ID);
        const auto& request = static_cast<const sendMessage&>(function);
        EXPECT_EQ(request.chat_id_, -500);
        if (!request.input_message_content_ || request.input_message_content_->get_id() != inputMessageText::ID)
            co_return make_object<error>(500, "invalid local text fixture");
        const auto& text = static_cast<const inputMessageText&>(*request.input_message_content_);
        if (!text.text_) co_return make_object<error>(500, "invalid local text fixture");
        EXPECT_EQ(text.text_->text_, "Kuni interactive check: text delivery test.");
        EXPECT_GE(receipt.states.size(), 2U);
        EXPECT_EQ(receipt.states.back().status, "pending");
        EXPECT_EQ(receipt.states.back().sendOutcome, "unknown");
        EXPECT_EQ(receipt.states.back().sendRequests, 1);

        auto update = make_object<updateMessageSendSucceeded>();
        update->message_ = sentTextMessage(700, -500, "Kuni interactive check: text delivery test.", false);
        update->old_message_id_ = 700;
        telegram.emitEvent(std::move(update));
        co_return sentTextMessage(700, -500, "Kuni interactive check: text delivery test.", true);
    });

    const auto result = util::await_synchronously(sendSelfOnlyGroupText(
        telegram, -500, "Kuni interactive test", "Kuni interactive check: text delivery test.", true, receipt));

    EXPECT_EQ(result.status, "passed");
    EXPECT_EQ(result.sendOutcome, "confirmed");
    EXPECT_EQ(result.sendRequests, 1);
    EXPECT_EQ(result.messageId, 700);
    EXPECT_TRUE(result.selfOnlyVerified);
    EXPECT_EQ(telegram.requests, 4);
    EXPECT_FALSE(telegram.unexpectedRequest);
}

TEST(TelegramInteractiveCheck, PapikDmVerifiesRegularPrivateTargetAndMatchesTemporarySendId) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), getUser::ID);
        EXPECT_EQ(static_cast<const getUser&>(function).user_id_, 200);
        co_return successfulPapikUser();
    });
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), createPrivateChat::ID);
        const auto& request = static_cast<const createPrivateChat&>(function);
        EXPECT_EQ(request.user_id_, 200);
        EXPECT_FALSE(request.force_);
        co_return successfulPrivateChat();
    });
    telegram.steps.emplace_back([&telegram, &receipt](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), sendMessage::ID);
        const auto& request = static_cast<const sendMessage&>(function);
        EXPECT_EQ(request.chat_id_, 200);
        if (!request.options_) co_return make_object<error>(500, "missing message options fixture");
        EXPECT_EQ(request.options_->paid_message_star_count_, 0);
        EXPECT_FALSE(request.options_->allow_paid_broadcast_);
        if (!request.input_message_content_
            || request.input_message_content_->get_id() != inputMessageText::ID)
            co_return make_object<error>(500, "missing input text fixture");
        const auto& content = static_cast<const inputMessageText&>(*request.input_message_content_);
        if (!content.text_) co_return make_object<error>(500, "missing formatted text fixture");
        EXPECT_EQ(content.text_->text_, "Kuni interactive check: direct message delivery test.");
        if (!content.link_preview_options_)
            co_return make_object<error>(500, "missing link preview fixture");
        EXPECT_TRUE(content.link_preview_options_->is_disabled_);
        EXPECT_GE(receipt.states.size(), 2U);
        EXPECT_EQ(receipt.states.back().status, "pending");
        EXPECT_EQ(receipt.states.back().sendOutcome, "unknown");
        EXPECT_EQ(receipt.states.back().sendRequests, 1);

        auto update = make_object<updateMessageSendSucceeded>();
        update->message_ = sentTextMessage(701, 200,
                                            "Kuni interactive check: direct message delivery test.", false);
        update->old_message_id_ = 700;
        telegram.emitEvent(std::move(update));
        co_return sentTextMessage(700, 200,
                                   "Kuni interactive check: direct message delivery test.", true);
    });

    const auto result = util::await_synchronously(sendPapikDirectMessage(
        telegram, 200, "Kuni interactive check: direct message delivery test.", true, receipt));

    EXPECT_EQ(result.status, "passed");
    EXPECT_EQ(result.sendOutcome, "confirmed");
    EXPECT_EQ(result.sendRequests, 1);
    EXPECT_EQ(result.mutationRequests, 1);
    EXPECT_EQ(result.chatId, 200);
    EXPECT_EQ(result.messageId, 701);
    EXPECT_TRUE(result.rolesDistinct);
    EXPECT_TRUE(result.targetVerified);
    EXPECT_EQ(telegram.requests, 3);
    EXPECT_FALSE(telegram.unexpectedRequest);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, PapikDmRequiresExplicitConfirmationBeforeTargetLookup) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;

    const auto result = util::await_synchronously(sendPapikDirectMessage(
        telegram, 200, "Kuni interactive check: direct message delivery test.", false, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "explicit_dm_confirmation_required");
    EXPECT_EQ(result.sendRequests, 0);
    EXPECT_EQ(result.mutationRequests, 0);
    EXPECT_EQ(telegram.requests, 0);
}

TEST(TelegramInteractiveCheck, PapikDmRefusesPaidMessagesBeforePrivateChatOrSend) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), getUser::ID);
        co_return successfulPapikUser(200, 1);
    });

    const auto result = util::await_synchronously(sendPapikDirectMessage(
        telegram, 200, "Kuni interactive check: direct message delivery test.", true, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "paid_message_required");
    EXPECT_EQ(result.sendRequests, 0);
    EXPECT_EQ(result.mutationRequests, 0);
    EXPECT_EQ(telegram.requests, 1);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, PapikDmRefusesNonPrivateTargetBeforeSend) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    telegram.steps.emplace_back([](Function&) -> AFuture<TdObject> {
        co_return successfulPapikUser();
    });
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), createPrivateChat::ID);
        co_return successfulChat(200, "not a private chat");
    });

    const auto result = util::await_synchronously(sendPapikDirectMessage(
        telegram, 200, "Kuni interactive check: direct message delivery test.", true, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "papik_private_chat_required");
    EXPECT_EQ(result.sendRequests, 0);
    EXPECT_EQ(result.mutationRequests, 0);
    EXPECT_EQ(telegram.requests, 2);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, PapikDmPendingReceiptFailurePreventsSend) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    receipt.failPending = true;
    telegram.steps.emplace_back([](Function&) -> AFuture<TdObject> {
        co_return successfulPapikUser();
    });
    telegram.steps.emplace_back([](Function&) -> AFuture<TdObject> {
        co_return successfulPrivateChat();
    });

    const auto result = util::await_synchronously(sendPapikDirectMessage(
        telegram, 200, "Kuni interactive check: direct message delivery test.", true, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "receipt_write_failed");
    EXPECT_EQ(result.sendOutcome, "not_sent");
    EXPECT_EQ(result.sendRequests, 0);
    EXPECT_EQ(result.mutationRequests, 0);
    EXPECT_EQ(telegram.requests, 2);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, PapikDmReadAcceptsOnlyIncomingReplyAfterSentMessage) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), getUser::ID);
        co_return successfulPapikUser();
    });
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), createPrivateChat::ID);
        co_return successfulPrivateChat();
    });
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), getChatHistory::ID);
        const auto& request = static_cast<const getChatHistory&>(function);
        EXPECT_EQ(request.chat_id_, 200);
        EXPECT_EQ(request.from_message_id_, 700);
        EXPECT_EQ(request.offset_, -10);
        EXPECT_EQ(request.limit_, 11);
        EXPECT_FALSE(request.only_local_);
        co_return successfulReplyHistory();
    });

    const auto result = util::await_synchronously(readPapikDirectReply(
        telegram, VerifiedDmReceipt{200, 200, 100, 700}, receipt));

    EXPECT_EQ(result.status, "passed");
    EXPECT_TRUE(result.replyFound);
    EXPECT_EQ(result.replyText, "Papik reply fixture");
    EXPECT_TRUE(result.targetVerified);
    EXPECT_EQ(result.readRequests, 1);
    EXPECT_EQ(result.messageId, 701);
    EXPECT_EQ(telegram.requests, 3);
    EXPECT_FALSE(telegram.unexpectedRequest);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, PapikDmReadRejectsReceiptFromAnotherKuniSessionBeforeLookup) {
    ScriptedTelegram telegram;
    telegram.me = 101;
    MemoryReceipt receipt;

    const auto result = util::await_synchronously(readPapikDirectReply(
        telegram, VerifiedDmReceipt{200, 200, 100, 700}, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "dm_receipt_account_mismatch");
    EXPECT_EQ(result.readRequests, 0);
    EXPECT_EQ(telegram.requests, 0);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, PapikDmReadRejectsChangedPrivateChatBeforeHistory) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), getUser::ID);
        co_return successfulPapikUser();
    });
    telegram.steps.emplace_back([](Function& function) -> AFuture<TdObject> {
        EXPECT_EQ(function.get_id(), createPrivateChat::ID);
        co_return successfulPrivateChat();
    });

    const auto result = util::await_synchronously(readPapikDirectReply(
        telegram, VerifiedDmReceipt{201, 200, 100, 700}, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "papik_private_chat_required");
    EXPECT_EQ(result.readRequests, 0);
    EXPECT_EQ(telegram.requests, 2);
    EXPECT_TRUE(telegram.steps.empty());
}

TEST(TelegramInteractiveCheck, GroupTextSmokeRejectsMultipleMembersBeforeSend) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    scriptGroupVerification(telegram, {100, 200});

    const auto result = util::await_synchronously(sendSelfOnlyGroupText(
        telegram, -500, "Kuni interactive test", "Kuni interactive check: text delivery test.", true, receipt));

    EXPECT_EQ(result.errorClass, "self_only_verification_failed");
    EXPECT_EQ(result.sendRequests, 0);
    EXPECT_EQ(telegram.requests, 2);
    EXPECT_EQ(telegram.steps.size(), 1U); // Full-info is unnecessary once the member count is unsafe.
}

TEST(TelegramInteractiveCheck, GroupTextPendingReceiptFailurePreventsSend) {
    ScriptedTelegram telegram;
    MemoryReceipt receipt;
    scriptGroupVerification(telegram);
    receipt.failPending = true;

    const auto result = util::await_synchronously(sendSelfOnlyGroupText(
        telegram, -500, "Kuni interactive test", "Kuni interactive check: text delivery test.", true, receipt));

    EXPECT_EQ(result.status, "failed_do_not_repeat");
    EXPECT_EQ(result.errorClass, "receipt_write_failed");
    EXPECT_EQ(result.sendOutcome, "not_sent");
    EXPECT_EQ(result.sendRequests, 0);
    EXPECT_EQ(result.mutationRequests, 0);
    EXPECT_EQ(telegram.requests, 3);
    EXPECT_TRUE(telegram.steps.empty());
}

#if !defined(_WIN32)
TEST(TelegramInteractiveCheck, PrivateReceiptIsExclusiveAndMode0600) {
    TemporaryDirectory directory;
    const auto path = directory.path / "one-shot.receipt";
    {
        PrivateReceipt receipt(path);
        Result state;
        state.phase = "inspect";
        receipt.save(state);
        struct stat info {};
        ASSERT_EQ(::stat(path.c_str(), &info), 0);
        EXPECT_EQ(info.st_mode & 0777, 0600);
        EXPECT_EQ(info.st_uid, ::getuid());
        EXPECT_THROW(PrivateReceipt duplicate(path), std::exception);
    }
    std::ifstream input(path);
    std::ostringstream text;
    text << input.rdbuf();
    EXPECT_EQ(AJson::fromString(text.str())["phase"].asString(), "inspect");
}

TEST(TelegramInteractiveCheck, CreatedGroupReceiptMustMatchSafeVerifiedSchema) {
    TemporaryDirectory directory;
    const auto path = directory.path / "created.receipt";
    {
        std::ofstream output(path);
        output << R"({"status":"created","creation_outcome":"confirmed","title":"Kuni interactive test","create_requests_sent":1,"close_completed":true,"self_only_verified":true,"chat_id":-500})";
    }
    ::chmod(path.c_str(), 0600);
    const auto verified = readVerifiedGroupReceipt(path);
    EXPECT_EQ(verified.chatId, -500);
    EXPECT_EQ(verified.title, "Kuni interactive test");
}

TEST(TelegramInteractiveCheck, UnverifiedOrChangedGroupReceiptIsRefused) {
    TemporaryDirectory directory;
    const auto path = directory.path / "rejected.receipt";
    {
        std::ofstream output(path);
        output << R"({"status":"created_unverified","creation_outcome":"confirmed","title":"Kuni interactive test","create_requests_sent":1,"self_only_verified":false,"chat_id":-500})";
    }
    ::chmod(path.c_str(), 0600);
    EXPECT_THROW(readVerifiedGroupReceipt(path), std::exception);
}

TEST(TelegramInteractiveCheck, PrivateReceiptWritesAGroupReceiptAcceptedByTheVerifier) {
    TemporaryDirectory directory;
    const auto path = directory.path / "created-by-cpp.receipt";
    {
        PrivateReceipt receipt(path);
        Result state;
        state.phase = "create_group";
        state.status = "created";
        state.creationOutcome = "confirmed";
        state.title = "Kuni interactive test";
        state.groupId = -500;
        state.createRequests = 1;
        state.closeCompleted = true;
        state.selfOnlyVerified = true;
        receipt.save(state);
    }
    const auto verified = readVerifiedGroupReceipt(path);
    EXPECT_EQ(verified.chatId, -500);
    EXPECT_EQ(verified.title, "Kuni interactive test");
}

TEST(TelegramInteractiveCheck, VerifiedDmReceiptAcceptsOnlyConfirmedOneShotSchema) {
    TemporaryDirectory directory;
    const auto path = directory.path / "dm.receipt";
    {
        std::ofstream output(path);
        output << R"({"phase":"send_papik_dm","status":"sent","send_outcome":"confirmed","send_requests_sent":1,"mutation_requests":1,"close_completed":true,"roles_distinct":true,"target_verified":true,"chat_id":200,"papik_id":200,"kuni_id":100,"message_id":700})";
    }
    ::chmod(path.c_str(), 0600);
    const auto verified = readVerifiedDmReceipt(path);
    EXPECT_EQ(verified.chatId, 200);
    EXPECT_EQ(verified.papikId, 200);
    EXPECT_EQ(verified.kuniId, 100);
    EXPECT_EQ(verified.messageId, 700);
}

TEST(TelegramInteractiveCheck, UnconfirmedDmReceiptIsRefusedForRead) {
    TemporaryDirectory directory;
    const auto path = directory.path / "dm-rejected.receipt";
    {
        std::ofstream output(path);
        output << R"({"phase":"send_papik_dm","status":"sent_unverified_close","send_outcome":"confirmed","send_requests_sent":1,"mutation_requests":1,"close_completed":false,"roles_distinct":true,"target_verified":true,"chat_id":200,"papik_id":200,"kuni_id":100,"message_id":700})";
    }
    ::chmod(path.c_str(), 0600);
    EXPECT_THROW(readVerifiedDmReceipt(path), std::exception);
}

TEST(TelegramInteractiveCheck, DmReceiptRejectsWrongOperationOrAccountSchema) {
    TemporaryDirectory directory;
    const auto path = directory.path / "dm-schema.receipt";
    Result state;
    state.phase = "send_papik_dm";
    state.status = "sent";
    state.sendOutcome = "confirmed";
    state.sendRequests = 1;
    state.mutationRequests = 1;
    state.closeCompleted = true;
    state.targetVerified = true;
    state.rolesDistinct = true;
    state.chatId = 200;
    state.papikId = 200;
    state.kuniId = 100;
    state.messageId = 700;
    PrivateReceipt receipt(path);
    receipt.save(state);
    EXPECT_NO_THROW(readVerifiedDmReceipt(path));

    state.phase = "send_group_text";
    receipt.save(state);
    EXPECT_THROW(readVerifiedDmReceipt(path), std::exception);
    state.phase = "send_papik_dm";
    state.kuniId = state.papikId;
    receipt.save(state);
    EXPECT_THROW(readVerifiedDmReceipt(path), std::exception);
    state.kuniId = 100;
    state.rolesDistinct = false;
    receipt.save(state);
    EXPECT_THROW(readVerifiedDmReceipt(path), std::exception);
    state.rolesDistinct = true;
    state.targetVerified = false;
    receipt.save(state);
    EXPECT_THROW(readVerifiedDmReceipt(path), std::exception);
}
#endif

} // namespace
