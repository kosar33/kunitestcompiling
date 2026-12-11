#pragma once

#include "telegram/ITelegramClient.h"

#include <filesystem>
#include <string>
#include <vector>

namespace telegram_interactive {

enum class Phase { Inspect, AddPapik, CreateGroup, SendGroupText, SendPapikDm, ReadPapikDm };

struct Result {
    std::string phase;
    std::string status = "reserved";
    std::string errorClass;
    std::string addOutcome = "not_sent";
    std::string creationOutcome = "not_sent";
    std::string sendOutcome = "not_sent";
    std::string title;
    std::string messageText;
    std::string replyText;
    int64_t groupId = 0;
    int64_t chatId = 0;
    int64_t papikId = 0;
    int64_t kuniId = 0;
    int64_t messageId = 0;
    int memberCount = 0;
    int mutationRequests = 0;
    int createRequests = 0;
    int sendRequests = 0;
    int readRequests = 0;
    bool rolesDistinct = false;
    bool groupVerified = false;
    bool targetVerified = false;
    bool selfOnlyVerified = false;
    bool papikIsMember = false;
    bool replyFound = false;
    bool closeCompleted = false;
};

class ReceiptSink {
public:
    virtual ~ReceiptSink() = default;
    virtual void save(const Result& result) = 0;
};

/** Exclusive mode-0600 receipt. Any existing path blocks another operation. */
class PrivateReceipt final : public ReceiptSink {
public:
    explicit PrivateReceipt(const std::filesystem::path& path);
    ~PrivateReceipt() override;
    PrivateReceipt(const PrivateReceipt&) = delete;
    PrivateReceipt& operator=(const PrivateReceipt&) = delete;

    void save(const Result& result) override;

private:
    int mFd = -1;
    std::filesystem::path mPath;
};

struct VerifiedGroupReceipt {
    int64_t chatId;
    std::string title;
};

VerifiedGroupReceipt readVerifiedGroupReceipt(const std::filesystem::path& path);

struct VerifiedDmReceipt {
    int64_t chatId;
    int64_t papikId;
    int64_t kuniId;
    int64_t messageId;
};

VerifiedDmReceipt readVerifiedDmReceipt(const std::filesystem::path& path);

AFuture<Result> run(ITelegramClient& telegram, int64_t groupId, int64_t papikId,
                    Phase phase, bool explicitlyConfirmed, ReceiptSink& receipt);

AFuture<Result> createSelfOnlyGroup(ITelegramClient& telegram, std::string title,
                                    bool explicitlyConfirmed, ReceiptSink& receipt);

AFuture<Result> sendSelfOnlyGroupText(ITelegramClient& telegram, int64_t groupId,
                                      std::string title, std::string text,
                                      bool explicitlyConfirmed, ReceiptSink& receipt);

AFuture<Result> sendPapikDirectMessage(ITelegramClient& telegram, int64_t papikId,
                                       std::string text, bool explicitlyConfirmed,
                                       ReceiptSink& receipt);

AFuture<Result> readPapikDirectReply(ITelegramClient& telegram, const VerifiedDmReceipt& sent,
                                     ReceiptSink& receipt);

} // namespace telegram_interactive
