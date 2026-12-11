#include "TelegramInteractiveCheck.h"

#include <AUI/Json/AJson.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <string_view>
#include "AUI/Util/kAUI.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace telegram_interactive {
namespace {

struct SafeFailure final : std::exception {
    explicit SafeFailure(const char* safeCategory): category(safeCategory) {}
    const char* category;
    const char* what() const noexcept override { return "interactive Telegram check failed (details redacted)"; }
};

[[noreturn]] void refuse(const char* category) { throw SafeFailure{ category }; }

std::string phaseName(Phase phase) {
    switch (phase) {
        case Phase::Inspect: return "inspect";
        case Phase::AddPapik: return "add_papik";
        case Phase::CreateGroup: return "create_group";
        case Phase::SendGroupText: return "send_group_text";
        case Phase::SendPapikDm: return "send_papik_dm";
        case Phase::ReadPapikDm: return "read_papik_dm";
    }
    refuse("phase_not_allowed");
}

std::string serialize(const Result& result) {
    const AJson record = AJson::Object {
        { "version", 1 },
        { "phase", result.phase },
        { "status", result.status },
        { "error_class", result.errorClass },
        { "add_outcome", result.addOutcome },
        { "creation_outcome", result.creationOutcome },
        { "send_outcome", result.sendOutcome },
        { "title", result.title },
        { "message_text", result.messageText },
        { "reply_text", result.replyText },
        { "chat_id", result.chatId != 0 ? result.chatId : result.groupId },
        { "papik_id", result.papikId },
        { "kuni_id", result.kuniId },
        { "message_id", result.messageId },
        { "member_count", result.memberCount },
        { "mutation_requests", result.mutationRequests },
        { "create_requests_sent", result.createRequests },
        { "send_requests_sent", result.sendRequests },
        { "read_requests_sent", result.readRequests },
        { "roles_distinct", result.rolesDistinct },
        { "group_verified", result.groupVerified },
        { "target_verified", result.targetVerified },
        { "self_only_verified", result.selfOnlyVerified },
        { "papik_is_member", result.papikIsMember },
        { "reply_found", result.replyFound },
        { "close_completed", result.closeCompleted },
        { "create_request_may_have_been_sent", result.creationOutcome == "unknown" },
        { "send_may_have_been_sent", result.sendOutcome == "unknown" },
    };
    return AJson::toString(record).toStdString() + "\n";
}

#if !defined(_WIN32)
void writeAll(int fd, std::string_view content) {
    size_t offset = 0;
    while (offset < content.size()) {
        const auto written = ::write(fd, content.data() + offset, content.size() - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) refuse("receipt_write_failed");
        offset += static_cast<size_t>(written);
    }
}

std::string readPrivateFile(const std::filesystem::path& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) refuse("private_file_unavailable");
    struct Close {
        int fd;
        ~Close() { ::close(fd); }
    } close{ fd };
    struct stat info {};
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != ::getuid()
        || (info.st_mode & 0777) != 0600 || info.st_size < 0 || info.st_size > 65536) {
        refuse("private_file_permissions_or_size");
    }
    std::string content;
    content.resize(static_cast<size_t>(info.st_size));
    size_t offset = 0;
    while (offset < content.size()) {
        const auto count = ::read(fd, content.data() + offset, content.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) refuse("private_file_read_failed");
        offset += static_cast<size_t>(count);
    }
    return content;
}
#endif

int64_t memberUserId(const td::td_api::chatMember& member) {
    if (!member.member_id_ || member.member_id_->get_id() != td::td_api::messageSenderUser::ID)
        refuse("test_group_members_invalid");
    return static_cast<const td::td_api::messageSenderUser&>(*member.member_id_).user_id_;
}

void require(bool condition, const char* category) {
    if (!condition) refuse(category);
}

AFuture<bool> verifySelfOnlyGroup(ITelegramClient& telegram, int64_t groupId,
                                  AString title, int64_t kuniId) {
    try {
        auto chat = co_await telegram.sendQueryWithResult(td::td_api::make_object<td::td_api::getChat>(groupId));
        if (chat->id_ != groupId || chat->title_ != title || !chat->type_
            || chat->type_->get_id() != td::td_api::chatTypeBasicGroup::ID) {
            co_return false;
        }
        const auto basicGroupId = static_cast<const td::td_api::chatTypeBasicGroup&>(*chat->type_).basic_group_id_;
        auto basic = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::getBasicGroup>(basicGroupId));
        if (basic->id_ != basicGroupId || !basic->is_active_ || basic->member_count_ != 1
            || !basic->status_ || basic->status_->get_id() != td::td_api::chatMemberStatusCreator::ID
            || !static_cast<const td::td_api::chatMemberStatusCreator&>(*basic->status_).is_member_) {
            co_return false;
        }
        auto info = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::getBasicGroupFullInfo>(basicGroupId));
        co_return info->creator_user_id_ == kuniId && info->members_.size() == 1
                 && info->members_.front() && memberUserId(*info->members_.front()) == kuniId;
    } catch (...) {
        co_return false;
    }
}

bool messageHasExactText(const td::td_api::message& message, int64_t chatId, std::string_view text) {
    if (message.chat_id_ != chatId || !message.is_outgoing_ || !message.content_
        || message.content_->get_id() != td::td_api::messageText::ID) {
        return false;
    }
    const auto& content = static_cast<const td::td_api::messageText&>(*message.content_);
    return content.text_ && AStringView(content.text_->text_) == AStringView(text);
}

AFuture<> sendExactText(ITelegramClient& telegram, int64_t chatId, std::string_view text,
                        int64_t& messageId) {
    AFuture<bool> sendUpdate;
    int64_t expectedMessageId = 0;
    int64_t observedMessageId = 0;
    bool updateCompleted = false;
    struct SendEvent {
        int64_t oldMessageId;
        int64_t messageId;
        bool succeeded;
    };
    std::vector<SendEvent> earlyUpdates;
    auto eventSubscription = AObject::connect(
        telegram.onEvent, AObject::GENERIC_OBSERVER,
        [&](AArc<const td::td_api::Object> event) {
            auto accept = [&](const td::td_api::message& message, int64_t oldMessageId, bool succeeded) {
                if (!messageHasExactText(message, chatId, text)) return;
                if (expectedMessageId == 0) {
                    earlyUpdates.push_back({oldMessageId, message.id_, succeeded});
                } else if ((oldMessageId == expectedMessageId || message.id_ == expectedMessageId)
                           && !updateCompleted) {
                    updateCompleted = true;
                    observedMessageId = message.id_;
                    sendUpdate.supplyValue(succeeded);
                }
            };
            if (auto succeeded = ITelegramClient::tryCastTo<const td::td_api::updateMessageSendSucceeded>(*event)) {
                if (succeeded->message_) accept(*succeeded->message_, succeeded->old_message_id_, true);
            } else if (auto failed = ITelegramClient::tryCastTo<const td::td_api::updateMessageSendFailed>(*event)) {
                if (failed->message_) accept(*failed->message_, failed->old_message_id_, false);
            }
        });
    AUI_DEFER { eventSubscription->disconnect(); };

    auto request = td::td_api::make_object<td::td_api::sendMessage>();
    request->chat_id_ = chatId;
    request->options_ = td::td_api::make_object<td::td_api::messageSendOptions>();
    require(request->options_->paid_message_star_count_ == 0
                && !request->options_->allow_paid_broadcast_,
            "paid_message_options_forbidden");
    auto content = td::td_api::make_object<td::td_api::inputMessageText>();
    content->text_ = td::td_api::make_object<td::td_api::formattedText>();
    content->text_->text_ = text;
    content->link_preview_options_ = td::td_api::make_object<td::td_api::linkPreviewOptions>();
    content->link_preview_options_->is_disabled_ = true;
    request->input_message_content_ = std::move(content);
    auto message = co_await telegram.sendQueryWithResult(std::move(request));
    require(messageHasExactText(*message, chatId, text), "text_send_response_mismatch");
    expectedMessageId = message->id_;

    if (message->sending_state_ && message->sending_state_->get_id() == td::td_api::messageSendingStateFailed::ID)
        refuse("telegram_message_rejected");
    if (message->sending_state_ && message->sending_state_->get_id() == td::td_api::messageSendingStatePending::ID) {
        bool succeeded = false;
        bool matched = false;
        for (const auto& event : earlyUpdates) {
            if (event.oldMessageId == expectedMessageId || event.messageId == expectedMessageId) {
                matched = true;
                succeeded = event.succeeded;
                observedMessageId = event.messageId;
                break;
            }
        }
        if (!matched) succeeded = co_await sendUpdate;
        require(succeeded, "telegram_message_rejected");
    } else if (message->sending_state_) {
        refuse("telegram_message_state_unrecognized");
    }
    messageId = observedMessageId != 0 ? observedMessageId : message->id_;
    co_return;
}

} // namespace

PrivateReceipt::PrivateReceipt(const std::filesystem::path& path) {
#if defined(_WIN32)
    (void)path;
    refuse("posix_operator_test_required");
#else
    if (path.empty() || path.filename().empty() || path.filename() == "." || path.filename() == "..")
        refuse("receipt_path_required");
    std::error_code error;
    const auto parent = std::filesystem::canonical(path.parent_path(), error);
    if (error) refuse("receipt_directory_unavailable");
    struct stat directoryInfo {};
    if (::stat(parent.c_str(), &directoryInfo) != 0 || !S_ISDIR(directoryInfo.st_mode)
        || directoryInfo.st_uid != ::getuid() || (directoryInfo.st_mode & 0022) != 0) {
        refuse("receipt_directory_must_be_private");
    }
    mPath = parent / path.filename();
    mFd = ::open(mPath.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (mFd < 0) refuse(errno == EEXIST ? "receipt_exists_do_not_repeat" : "receipt_reservation_failed");
    struct stat fileInfo {};
    if (::fstat(mFd, &fileInfo) != 0 || !S_ISREG(fileInfo.st_mode) || fileInfo.st_uid != ::getuid()
        || ::fchmod(mFd, 0600) != 0 || ::fsync(mFd) != 0) {
        ::close(mFd);
        mFd = -1;
        refuse("receipt_reservation_failed");
    }
    const int directoryFd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directoryFd < 0) {
        ::close(mFd);
        mFd = -1;
        refuse("receipt_directory_unavailable");
    }
    const auto synced = ::fsync(directoryFd);
    ::close(directoryFd);
    if (synced != 0) {
        ::close(mFd);
        mFd = -1;
        refuse("receipt_reservation_failed");
    }
#endif
}

PrivateReceipt::~PrivateReceipt() {
#if !defined(_WIN32)
    if (mFd >= 0) ::close(mFd);
#endif
}

void PrivateReceipt::save(const Result& result) {
#if !defined(_WIN32)
    if (mFd < 0 || ::ftruncate(mFd, 0) != 0 || ::lseek(mFd, 0, SEEK_SET) < 0)
        refuse("receipt_write_failed");
    writeAll(mFd, serialize(result));
    if (::fsync(mFd) != 0) refuse("receipt_write_failed");
#else
    (void)result;
    refuse("posix_operator_test_required");
#endif
}

VerifiedGroupReceipt readVerifiedGroupReceipt(const std::filesystem::path& path) {
#if defined(_WIN32)
    (void)path;
    refuse("posix_operator_test_required");
#else
    try {
        const auto json = AJson::fromString(readPrivateFile(path));
        if (json["status"].asString() != "created"
            || json["creation_outcome"].asString() != "confirmed"
            || json["title"].asString() != "Kuni interactive test"
            || json["create_requests_sent"].asNumber() != 1
            || !json["close_completed"].asBool()
            || !json["self_only_verified"].asBool()) {
            refuse("verified_group_receipt_required");
        }
        const auto rawId = json["chat_id"].asNumber();
        constexpr double maxExactInt53 = 9007199254740991.0;
        if (!std::isfinite(rawId) || std::trunc(rawId) != rawId || rawId >= 0 || rawId < -maxExactInt53) {
            refuse("verified_group_receipt_required");
        }
        return { static_cast<int64_t>(rawId), "Kuni interactive test" };
    } catch (const SafeFailure&) {
        throw;
    } catch (...) {
        refuse("verified_group_receipt_required");
    }
#endif
}

VerifiedDmReceipt readVerifiedDmReceipt(const std::filesystem::path& path) {
#if defined(_WIN32)
    (void)path;
    refuse("posix_operator_test_required");
#else
    try {
        const auto json = AJson::fromString(readPrivateFile(path));
        if (json["phase"].asString() != "send_papik_dm"
            || json["status"].asString() != "sent"
            || json["send_outcome"].asString() != "confirmed"
            || json["send_requests_sent"].asNumber() != 1
            || json["mutation_requests"].asNumber() != 1
            || !json["close_completed"].asBool()
            || !json["roles_distinct"].asBool()
            || !(json["target_verified"].asBool() || json["group_verified"].asBool())) {
            refuse("verified_dm_receipt_required");
        }
        constexpr double maxExactInt53 = 9007199254740991.0;
        const auto positiveInt53 = [&](const char* key) -> int64_t {
            const auto raw = json[key].asNumber();
            if (!std::isfinite(raw) || std::trunc(raw) != raw || raw <= 0 || raw > maxExactInt53)
                refuse("verified_dm_receipt_required");
            return static_cast<int64_t>(raw);
        };
        const auto chatId = positiveInt53("chat_id");
        const auto papikId = positiveInt53("papik_id");
        const auto kuniId = positiveInt53("kuni_id");
        require(kuniId != papikId, "verified_dm_receipt_required");
        return { chatId, papikId, kuniId, positiveInt53("message_id") };
    } catch (const SafeFailure&) {
        throw;
    } catch (...) {
        refuse("verified_dm_receipt_required");
    }
#endif
}

AFuture<Result> createSelfOnlyGroup(ITelegramClient& telegram, std::string title,
                                    bool explicitlyConfirmed, ReceiptSink& receipt) {
    Result result;
    result.phase = phaseName(Phase::CreateGroup);
    result.title = std::move(title);
    try {
        receipt.save(result);
        require(explicitlyConfirmed, "explicit_group_creation_confirmation_required");
        require(!result.title.empty() && result.title.size() <= 128, "test_group_title_invalid");
        result.kuniId = telegram.myId();
        require(result.kuniId > 0, "authenticated_kuni_identity_required");

        result.status = "pending";
        result.creationOutcome = "unknown";
        result.createRequests = 1;
        try {
            receipt.save(result); // durable uncertainty marker before the non-idempotent request
        } catch (...) {
            result.status = "failed_do_not_repeat";
            result.creationOutcome = "not_sent";
            result.createRequests = 0;
            refuse("receipt_write_failed");
        }

        auto request = td::td_api::make_object<td::td_api::createNewBasicGroupChat>();
        request->user_ids_.clear();
        request->title_ = result.title;
        request->message_auto_delete_time_ = 0;
        auto created = co_await telegram.sendQueryWithResult(std::move(request));
        require(created->chat_id_ < 0, "created_group_result_invalid");
        result.groupId = created->chat_id_;
        result.creationOutcome = "confirmed";
        result.status = "created_unverified";
        receipt.save(result); // preserve the returned chat before read-only verification

        require(co_await verifySelfOnlyGroup(telegram, result.groupId, AString(result.title), result.kuniId),
                "self_only_verification_failed");
        result.memberCount = 1;
        result.groupVerified = true;
        result.selfOnlyVerified = true;
        result.status = "passed";
    } catch (const SafeFailure& failure) {
        result.status = result.creationOutcome == "confirmed" ? "created_unverified" : "failed_do_not_repeat";
        result.errorClass = failure.category;
    } catch (...) {
        result.status = result.creationOutcome == "confirmed" ? "created_unverified" : "outcome_unknown_do_not_retry";
        result.errorClass = "telegram_operation_failed_details_redacted";
    }
    try {
        receipt.save(result);
    } catch (...) {
        result.status = result.creationOutcome == "confirmed" ? "created_unverified" : "failed_do_not_repeat";
        result.errorClass = "receipt_write_failed";
    }
    co_return result;
}

AFuture<Result> sendSelfOnlyGroupText(ITelegramClient& telegram, int64_t groupId,
                                      std::string title, std::string text,
                                      bool explicitlyConfirmed, ReceiptSink& receipt) {
    Result result;
    result.phase = phaseName(Phase::SendGroupText);
    result.groupId = groupId;
    result.title = std::move(title);
    result.messageText = std::move(text);
    try {
        receipt.save(result);
        require(explicitlyConfirmed, "explicit_group_text_confirmation_required");
        constexpr int64_t maxExactInt53 = 9007199254740991LL;
        require(groupId < 0 && groupId >= -maxExactInt53, "verified_group_id_required");
        require(result.title == "Kuni interactive test"
                    && result.messageText == "Kuni interactive check: text delivery test.",
                "predefined_text_smoke_required");
        result.kuniId = telegram.myId();
        require(result.kuniId > 0, "authenticated_kuni_identity_required");
        require(co_await verifySelfOnlyGroup(telegram, groupId, AString(result.title), result.kuniId),
                "self_only_verification_failed");
        result.memberCount = 1;
        result.groupVerified = true;
        result.selfOnlyVerified = true;

        result.status = "pending";
        result.sendOutcome = "unknown";
        result.sendRequests = 1;
        result.mutationRequests = 1;
        try {
            receipt.save(result); // durable uncertainty marker before the visible send
        } catch (...) {
            result.status = "failed_do_not_repeat";
            result.sendOutcome = "not_sent";
            result.sendRequests = 0;
            result.mutationRequests = 0;
            refuse("receipt_write_failed");
        }

        co_await sendExactText(telegram, groupId, result.messageText, result.messageId);
        result.sendOutcome = "confirmed";
        result.status = "passed";
    } catch (const SafeFailure& failure) {
        result.status = result.sendOutcome == "confirmed" ? "sent_unverified_close" : "failed_do_not_repeat";
        result.errorClass = failure.category;
    } catch (...) {
        result.status = result.sendOutcome == "confirmed" ? "sent_unverified_close" : "outcome_unknown_do_not_retry";
        result.errorClass = "telegram_operation_failed_details_redacted";
    }
    try {
        receipt.save(result);
    } catch (...) {
        result.status = "failed_do_not_repeat";
        result.errorClass = "receipt_write_failed";
    }
    co_return result;
}

AFuture<Result> sendPapikDirectMessage(ITelegramClient& telegram, int64_t papikId,
                                       std::string text, bool explicitlyConfirmed,
                                       ReceiptSink& receipt) {
    Result result;
    result.phase = phaseName(Phase::SendPapikDm);
    result.papikId = papikId;
    result.messageText = std::move(text);
    try {
        receipt.save(result);
        require(explicitlyConfirmed, "explicit_dm_confirmation_required");
        constexpr int64_t maxExactInt53 = 9007199254740991LL;
        require(papikId > 0 && papikId <= maxExactInt53, "explicit_papik_id_required");
        result.kuniId = telegram.myId();
        require(result.kuniId > 0 && result.kuniId != papikId, "papik_must_differ_from_kuni");
        result.rolesDistinct = true;

        auto user = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::getUser>(papikId));
        require(user->id_ == papikId && user->type_
                    && user->type_->get_id() == td::td_api::userTypeRegular::ID,
                "papik_regular_user_required");
        require(user->paid_message_star_count_ == 0, "paid_message_required");

        auto chat = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::createPrivateChat>(papikId, false));
        require(chat->id_ > 0 && chat->type_
                    && chat->type_->get_id() == td::td_api::chatTypePrivate::ID
                    && static_cast<const td::td_api::chatTypePrivate&>(*chat->type_).user_id_ == papikId,
                "papik_private_chat_required");
        result.chatId = chat->id_;
        result.groupId = chat->id_;
        result.targetVerified = true;

        result.status = "pending";
        result.sendOutcome = "unknown";
        result.sendRequests = 1;
        result.mutationRequests = 1;
        try {
            receipt.save(result); // durable uncertainty marker before the visible DM
        } catch (...) {
            result.status = "failed_do_not_repeat";
            result.sendOutcome = "not_sent";
            result.sendRequests = 0;
            result.mutationRequests = 0;
            refuse("receipt_write_failed");
        }

        co_await sendExactText(telegram, chat->id_, result.messageText, result.messageId);
        result.sendOutcome = "confirmed";
        result.status = "passed";
    } catch (const SafeFailure& failure) {
        result.status = result.sendOutcome == "confirmed" ? "sent_unverified_close" : "failed_do_not_repeat";
        result.errorClass = failure.category;
    } catch (...) {
        result.status = result.sendOutcome == "confirmed" ? "sent_unverified_close" : "outcome_unknown_do_not_retry";
        result.errorClass = "telegram_operation_failed_details_redacted";
    }
    try {
        receipt.save(result);
    } catch (...) {
        result.status = "failed_do_not_repeat";
        result.errorClass = "receipt_write_failed";
    }
    co_return result;
}

AFuture<Result> readPapikDirectReply(ITelegramClient& telegram, const VerifiedDmReceipt& sent,
                                     ReceiptSink& receipt) {
    Result result;
    result.phase = phaseName(Phase::ReadPapikDm);
    result.chatId = sent.chatId;
    result.papikId = sent.papikId;
    result.messageId = sent.messageId;
    try {
        receipt.save(result);
        constexpr int64_t maxExactInt53 = 9007199254740991LL;
        require(sent.chatId > 0 && sent.chatId <= maxExactInt53
                    && sent.papikId > 0 && sent.papikId <= maxExactInt53
                    && sent.kuniId > 0 && sent.kuniId <= maxExactInt53
                    && sent.messageId > 0 && sent.messageId <= maxExactInt53,
                "verified_dm_target_required");
        result.kuniId = telegram.myId();
        require(result.kuniId == sent.kuniId && result.kuniId != sent.papikId,
                "dm_receipt_account_mismatch");
        result.rolesDistinct = true;

        auto user = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::getUser>(sent.papikId));
        require(user->id_ == sent.papikId && user->type_
                    && user->type_->get_id() == td::td_api::userTypeRegular::ID,
                "papik_regular_user_required");
        auto chat = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::createPrivateChat>(sent.papikId, false));
        require(chat->id_ == sent.chatId && chat->type_
                    && chat->type_->get_id() == td::td_api::chatTypePrivate::ID
                    && static_cast<const td::td_api::chatTypePrivate&>(*chat->type_).user_id_ == sent.papikId,
                "papik_private_chat_required");
        result.chatId = chat->id_;
        result.targetVerified = true;

        result.readRequests = 1;
        receipt.save(result);
        auto history = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::getChatHistory>(chat->id_, sent.messageId, -10, 11, false));
        for (const auto& message : history->messages_) {
            if (!message || message->id_ <= sent.messageId || message->chat_id_ != chat->id_
                || message->is_outgoing_ || !message->sender_id_
                || message->sender_id_->get_id() != td::td_api::messageSenderUser::ID
                || static_cast<const td::td_api::messageSenderUser&>(*message->sender_id_).user_id_ != sent.papikId
                || !message->content_ || message->content_->get_id() != td::td_api::messageText::ID) {
                continue;
            }
            const auto& content = static_cast<const td::td_api::messageText&>(*message->content_);
            if (!content.text_) continue;
            result.messageId = message->id_;
            result.replyText = content.text_->text_;
            result.replyFound = true;
            break;
        }
        require(result.replyFound, "papik_reply_not_found");
        result.status = "passed";
    } catch (const SafeFailure& failure) {
        result.status = "failed_do_not_repeat";
        result.errorClass = failure.category;
    } catch (...) {
        result.status = "failed_do_not_repeat";
        result.errorClass = "telegram_operation_failed_details_redacted";
    }
    try {
        receipt.save(result);
    } catch (...) {
        result.status = "failed_do_not_repeat";
        result.errorClass = "receipt_write_failed";
    }
    co_return result;
}

AFuture<Result> run(ITelegramClient& telegram, int64_t groupId, int64_t papikId,
                    Phase phase, bool explicitlyConfirmed, ReceiptSink& receipt) {
    Result result;
    result.phase = phaseName(phase);
    result.groupId = groupId;
    result.papikId = papikId;

    try {
        receipt.save(result);
        constexpr int64_t maxExactInt53 = 9007199254740991LL;
        require(groupId < 0 && groupId >= -maxExactInt53 && papikId > 0 && papikId <= maxExactInt53,
                "explicit_group_and_owner_ids_required");
        require(phase != Phase::AddPapik || explicitlyConfirmed, "explicit_add_confirmation_required");
        result.kuniId = telegram.myId();
        require(result.kuniId > 0 && result.kuniId != papikId, "papik_must_differ_from_kuni");
        result.rolesDistinct = true;
        receipt.save(result);

        auto chat = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::getChat>(groupId));
        require(chat->id_ == groupId && chat->title_ == "Kuni interactive test" && chat->type_
                    && chat->type_->get_id() == td::td_api::chatTypeBasicGroup::ID,
                "test_group_identity_mismatch");
        const auto basicGroupId = static_cast<const td::td_api::chatTypeBasicGroup&>(*chat->type_).basic_group_id_;

        auto basic = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::getBasicGroup>(basicGroupId));
        require(basic->id_ == basicGroupId && basic->is_active_ && basic->status_
                    && basic->status_->get_id() == td::td_api::chatMemberStatusCreator::ID
                    && static_cast<const td::td_api::chatMemberStatusCreator&>(*basic->status_).is_member_,
                "kuni_must_own_the_test_group");

        auto info = co_await telegram.sendQueryWithResult(
            td::td_api::make_object<td::td_api::getBasicGroupFullInfo>(basicGroupId));
        require(info->creator_user_id_ == result.kuniId && basic->member_count_ >= 1
                    && static_cast<size_t>(basic->member_count_) == info->members_.size(),
                "test_group_members_invalid");
        std::vector<int64_t> members;
        members.reserve(info->members_.size());
        for (const auto& member : info->members_) {
            require(static_cast<bool>(member), "test_group_members_invalid");
            const auto id = memberUserId(*member);
            require(id == result.kuniId || id == papikId, "unrelated_group_member_present");
            members.push_back(id);
        }
        std::sort(members.begin(), members.end());
        require(std::adjacent_find(members.begin(), members.end()) == members.end()
                    && std::binary_search(members.begin(), members.end(), result.kuniId),
                "test_group_members_invalid");
        result.memberCount = static_cast<int>(members.size());
        result.groupVerified = true;
        result.papikIsMember = std::binary_search(members.begin(), members.end(), papikId);
        result.selfOnlyVerified = members.size() == 1 && members.front() == result.kuniId;
        receipt.save(result);

        if (phase == Phase::AddPapik && !result.papikIsMember) {
            result.status = "pending";
            result.mutationRequests = 1;
            result.addOutcome = "unknown_do_not_retry";
            try {
                receipt.save(result); // durable marker before the single non-idempotent request
            } catch (...) {
                result.status = "failed_do_not_repeat";
                result.mutationRequests = 0;
                result.addOutcome = "not_sent";
                refuse("receipt_write_failed");
            }

            auto add = co_await telegram.sendQueryWithResult(
                td::td_api::make_object<td::td_api::addChatMember>(groupId, papikId, 0));
            require(add->failed_to_add_members_.empty(), "papik_privacy_or_invite_restriction");
            result.addOutcome = "response_received";
            receipt.save(result);

            auto member = co_await telegram.sendQueryWithResult(td::td_api::make_object<td::td_api::getChatMember>(
                groupId, td::td_api::make_object<td::td_api::messageSenderUser>(papikId)));
            require(member->member_id_ && member->member_id_->get_id() == td::td_api::messageSenderUser::ID
                        && static_cast<const td::td_api::messageSenderUser&>(*member->member_id_).user_id_ == papikId
                        && member->status_ && member->status_->get_id() == td::td_api::chatMemberStatusMember::ID,
                    "added_member_verification_failed");
            result.papikIsMember = true;
            result.memberCount = 2;
            result.selfOnlyVerified = false;
            result.addOutcome = "added_and_verified";
        } else if (phase == Phase::AddPapik) {
            result.addOutcome = "already_member_no_request";
        }
        result.status = "passed";
    } catch (const SafeFailure& failure) {
        result.status = "failed_do_not_repeat";
        result.errorClass = failure.category;
    } catch (...) {
        result.status = "failed_do_not_repeat";
        result.errorClass = "telegram_operation_failed_details_redacted";
    }

    try {
        receipt.save(result);
    } catch (...) {
        result.status = "failed_do_not_repeat";
        result.errorClass = "receipt_write_failed";
    }
    co_return result;
}

} // namespace telegram_interactive
