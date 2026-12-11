#include "telegram/AuthenticationInput.h"
#include "telegram/AuthenticationError.h"
#include <gtest/gtest.h>

TEST(AuthenticationInput, EnvironmentCredentialIsConsumedOnlyOnce) {
    const util::Environment env({ { "KUNI_TELEGRAM_CODE", "00000" } }, [](auto) { return std::nullopt; });
    AuthenticationInput input;
    const auto first = input.next("KUNI_TELEGRAM_CODE", false, env);
    EXPECT_EQ(first.action, AuthenticationInput::Action::Environment);
    EXPECT_EQ(first.value, "00000");
    const auto again = input.next("KUNI_TELEGRAM_CODE", false, env);
    EXPECT_EQ(again.action, AuthenticationInput::Action::Unavailable);
    EXPECT_TRUE(again.value.empty());
}

TEST(AuthenticationInput, MissingAndRejectedValuesRespectInteractivePolicy) {
    const util::Environment env({ { "KUNI_TELEGRAM_PASSWORD", "secret" } }, [](auto) { return std::nullopt; });
    AuthenticationInput input;
    EXPECT_EQ(input.next("KUNI_TELEGRAM_PHONE", false, env).action, AuthenticationInput::Action::Unavailable);
    EXPECT_EQ(input.next("KUNI_TELEGRAM_CODE", true, env).action, AuthenticationInput::Action::Interactive);
    EXPECT_EQ(input.next("KUNI_TELEGRAM_PASSWORD", true, env).action, AuthenticationInput::Action::Environment);
    EXPECT_EQ(input.next("KUNI_TELEGRAM_PASSWORD", true, env).action, AuthenticationInput::Action::Interactive);
}

TEST(AuthenticationInput, SeparateAuthorizationStepsHaveSeparateBudgets) {
    const util::Environment env({ { "KUNI_TELEGRAM_PHONE", "+10000000000" }, { "KUNI_TELEGRAM_CODE", "12345" } },
                                [](auto) { return std::nullopt; });
    AuthenticationInput input;
    EXPECT_EQ(input.next("KUNI_TELEGRAM_PHONE", false, env).action, AuthenticationInput::Action::Environment);
    EXPECT_EQ(input.next("KUNI_TELEGRAM_CODE", false, env).action, AuthenticationInput::Action::Environment);
    EXPECT_EQ(input.next("KUNI_TELEGRAM_PHONE", false, env).action, AuthenticationInput::Action::Unavailable);
}

TEST(AuthenticationError, UpdateRequirementIsClassifiedWithoutRawDetails) {
    const auto error = telegram_auth::classifyAuthenticationError(406, "UPDATE_APP_TO_LOGIN");
    EXPECT_EQ(error.kind, telegram_auth::AuthenticationErrorKind::ClientUpdateRequired);
    EXPECT_FALSE(error.retryable);
    EXPECT_NE(error.safeDescription().find("updated or eligible client"), std::string_view::npos);
    EXPECT_EQ(telegram_auth::classifyAuthenticationError(400, "UPDATE_APP_TO_LOGIN").kind,
              telegram_auth::AuthenticationErrorKind::Unknown);
}

TEST(AuthenticationError, InvalidApplicationCredentialsAreTerminal) {
    EXPECT_EQ(telegram_auth::classifyAuthenticationError(400, "API_ID_INVALID").kind,
              telegram_auth::AuthenticationErrorKind::InvalidApiCredentials);
    EXPECT_EQ(telegram_auth::classifyAuthenticationError(400, "API_ID_PUBLISHED_FLOOD").kind,
              telegram_auth::AuthenticationErrorKind::RestrictedApiCredentials);
    EXPECT_FALSE(telegram_auth::classifyAuthenticationError(400, "API_ID_INVALID").retryable);
}

TEST(AuthenticationError, AccountAndSignupPoliciesAreTerminal) {
    const auto login = telegram_auth::classifyAuthenticationError(400, "PHONE_NUMBER_BANNED");
    EXPECT_EQ(login.kind, telegram_auth::AuthenticationErrorKind::LoginNotAllowed);
    EXPECT_FALSE(login.retryable);
    const auto signup = telegram_auth::classifyAuthenticationError(400, "PHONE_NUMBER_APP_SIGNUP_FORBIDDEN");
    EXPECT_EQ(signup.kind, telegram_auth::AuthenticationErrorKind::SignupNotAllowed);
    EXPECT_FALSE(signup.retryable);
}

TEST(AuthenticationError, RateLimitsAreClassifiedAndNeverRetried) {
    for (const auto error : {
             telegram_auth::classifyAuthenticationError(400, "PHONE_NUMBER_FLOOD"),
             telegram_auth::classifyAuthenticationError(420, "FLOOD_WAIT_60"),
             telegram_auth::classifyAuthenticationError(406, "PHONE_PASSWORD_FLOOD") }) {
        EXPECT_EQ(error.kind, telegram_auth::AuthenticationErrorKind::AuthenticationRateLimited);
        EXPECT_FALSE(error.retryable);
        EXPECT_NE(error.safeDescription().find("details redacted"), std::string_view::npos);
    }
}

TEST(AuthenticationError, CorrectableUserInputErrorsRemainRetryable) {
    EXPECT_TRUE(telegram_auth::classifyAuthenticationError(406, "PHONE_NUMBER_INVALID").retryable);
    EXPECT_EQ(telegram_auth::classifyAuthenticationError(400, "PHONE_CODE_INVALID").kind,
              telegram_auth::AuthenticationErrorKind::InvalidVerificationCode);
    EXPECT_EQ(telegram_auth::classifyAuthenticationError(400, "EMAIL_CODE_EXPIRED").kind,
              telegram_auth::AuthenticationErrorKind::ExpiredVerificationCode);
    EXPECT_EQ(telegram_auth::classifyAuthenticationError(400, "PASSWORD_HASH_INVALID").kind,
              telegram_auth::AuthenticationErrorKind::InvalidCloudPassword);
}

TEST(AuthenticationError, UnknownRemoteDetailsAreNeverCopiedToDiagnostics) {
    constexpr auto privateError = "unexpected detail with phone +15550001111 and secret value";
    const auto error = telegram_auth::classifyAuthenticationError(500, privateError);
    EXPECT_EQ(error.kind, telegram_auth::AuthenticationErrorKind::Unknown);
    EXPECT_TRUE(error.retryable);
    EXPECT_EQ(error.safeDescription().find(privateError), std::string_view::npos);
}
