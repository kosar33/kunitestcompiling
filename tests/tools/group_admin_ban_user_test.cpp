#include "tools/group_admin_ban_user.h"
#include "../common.h"
#include "AUI/Thread/AAsyncHolder.h"
#include "util/await_synchronously.h"

#include <gmock/gmock.h>

namespace {
class TelegramMock : public ITelegramClient {
public:
    MOCK_METHOD(AFuture<Object>, sendQuery, (td::td_api::object_ptr<td::td_api::Function>), (override));
    MOCK_METHOD(const AFuture<>&, waitForConnection, (), (const, noexcept, override));
    MOCK_METHOD(int64_t, myId, (), (const, override));
};

OpenAITools::Ctx context(AJson args) {
    static OpenAITools tools{};
    static const IOpenAIChat::Session temporaryContext{};
    static const AVector<IOpenAIChat::Message::ToolCall> allToolCalls{};
    return {
        .tools = tools,
        .args = std::move(args),
        .temporaryContext = temporaryContext,
        .allToolCalls = allToolCalls,
    };
}

_<td::td_api::chat> chatWithType(td::td_api::object_ptr<td::td_api::ChatType> type) {
    auto chat = _new<td::td_api::chat>();
    chat->id_ = -500;
    chat->title_ = "Test group";
    chat->type_ = std::move(type);
    return chat;
}
}

TEST(GroupAdminBanUserTest, RefusesBasicGroupBeforeAnyTelegramRequest) {
    auto telegram = _new<TelegramMock>();
    EXPECT_CALL(*telegram, sendQuery(testing::_)).Times(0);

    auto tool = tools::groupAdminBanUser(std::move(telegram),
        chatWithType(td::td_api::make_object<td::td_api::chatTypeBasicGroup>()));
    const auto result = util::await_synchronously(tool.handler(context(AJson::Object{{"user_id", 42}})));

    EXPECT_EQ(result,
              "Error: permanent group bans require a supergroup; a basic-group ban only removes the member and cannot prevent rejoining.");
}

TEST(GroupAdminBanUserTest, SupergroupStillLooksUpAndBansRequestedUser) {
    auto telegram = _new<TelegramMock>();
    EXPECT_CALL(*telegram, sendQuery(testing::_))
        .WillOnce([](td::td_api::object_ptr<td::td_api::Function> function) -> AFuture<ITelegramClient::Object> {
            EXPECT_EQ(function->get_id(), td::td_api::getUser::ID);
            auto& request = static_cast<td::td_api::getUser&>(*function);
            EXPECT_EQ(request.user_id_, 42);
            auto user = td::td_api::make_object<td::td_api::user>();
            user->id_ = 42;
            user->first_name_ = "Test";
            user->last_name_ = "User";
            co_return user;
        })
        .WillOnce([](td::td_api::object_ptr<td::td_api::Function> function) -> AFuture<ITelegramClient::Object> {
            EXPECT_EQ(function->get_id(), td::td_api::banChatMember::ID);
            auto& request = static_cast<td::td_api::banChatMember&>(*function);
            EXPECT_EQ(request.chat_id_, -500);
            EXPECT_NE(request.member_id_, nullptr);
            if (!request.member_id_) {
                ADD_FAILURE() << "banChatMember must contain a member sender";
                co_return td::td_api::make_object<td::td_api::ok>();
            }
            EXPECT_EQ(request.member_id_->get_id(), td::td_api::messageSenderUser::ID);
            if (request.member_id_->get_id() != td::td_api::messageSenderUser::ID) {
                ADD_FAILURE() << "banChatMember must target a user sender";
                co_return td::td_api::make_object<td::td_api::ok>();
            }
            EXPECT_EQ(static_cast<td::td_api::messageSenderUser&>(*request.member_id_).user_id_, 42);
            EXPECT_EQ(request.banned_until_date_, 0);
            EXPECT_FALSE(request.revoke_messages_);
            co_return td::td_api::make_object<td::td_api::ok>();
        });

    auto tool = tools::groupAdminBanUser(std::move(telegram),
        chatWithType(td::td_api::make_object<td::td_api::chatTypeSupergroup>()));
    const auto result = util::await_synchronously(tool.handler(context(AJson::Object{{"user_id", 42}})));

    EXPECT_EQ(result, "User Test User were banned successfully from \"Test group\" chat.");
}
