#pragma once

#include <cstdint>
#include <string_view>

namespace telegram_auth {

enum class AuthenticationErrorKind {
    ClientUpdateRequired,
    InvalidApiCredentials,
    RestrictedApiCredentials,
    AuthenticationRateLimited,
    LoginNotAllowed,
    SignupNotAllowed,
    InvalidPhoneNumber,
    InvalidVerificationCode,
    ExpiredVerificationCode,
    InvalidCloudPassword,
    Unknown,
};

struct AuthenticationErrorClassification {
    AuthenticationErrorKind kind;
    bool retryable;

    [[nodiscard]] constexpr std::string_view safeDescription() const noexcept {
        switch (kind) {
            case AuthenticationErrorKind::ClientUpdateRequired:
                return "Telegram requires an updated or eligible client before login (details redacted)";
            case AuthenticationErrorKind::InvalidApiCredentials:
                return "Telegram rejected the configured application credentials (details redacted)";
            case AuthenticationErrorKind::RestrictedApiCredentials:
                return "Telegram restricted the configured application credentials (details redacted)";
            case AuthenticationErrorKind::AuthenticationRateLimited:
                return "Telegram rate-limited authentication; do not retry now (details redacted)";
            case AuthenticationErrorKind::LoginNotAllowed:
                return "Telegram did not allow login for this number (details redacted)";
            case AuthenticationErrorKind::SignupNotAllowed:
                return "Telegram does not allow signup from this client (details redacted)";
            case AuthenticationErrorKind::InvalidPhoneNumber:
                return "Telegram rejected the phone number; check its international format (details redacted)";
            case AuthenticationErrorKind::InvalidVerificationCode:
                return "Telegram rejected the verification code (details redacted)";
            case AuthenticationErrorKind::ExpiredVerificationCode:
                return "Telegram reports the verification code is expired (details redacted)";
            case AuthenticationErrorKind::InvalidCloudPassword:
                return "Telegram rejected the cloud password (details redacted)";
            case AuthenticationErrorKind::Unknown:
                return "Telegram rejected the authentication request (details redacted)";
        }
        return "Telegram rejected the authentication request (details redacted)";
    }
};

/** Classify only exact, documented server tokens; never include an error's raw text. */
[[nodiscard]] constexpr AuthenticationErrorClassification classifyAuthenticationError(
    std::int32_t code, std::string_view message) noexcept {
    using Kind = AuthenticationErrorKind;
    if (code == 406 && message == "UPDATE_APP_TO_LOGIN")
        return { Kind::ClientUpdateRequired, false };
    if (code == 400 && message == "API_ID_INVALID")
        return { Kind::InvalidApiCredentials, false };
    if (code == 400 && message == "API_ID_PUBLISHED_FLOOD")
        return { Kind::RestrictedApiCredentials, false };
    if ((code == 400 && message == "PHONE_NUMBER_FLOOD") ||
        (code == 406 && message == "PHONE_PASSWORD_FLOOD") || message.starts_with("FLOOD_WAIT_"))
        return { Kind::AuthenticationRateLimited, false };
    if (code == 400 && message == "PHONE_NUMBER_BANNED")
        return { Kind::LoginNotAllowed, false };
    if (code == 400 && message == "PHONE_NUMBER_APP_SIGNUP_FORBIDDEN")
        return { Kind::SignupNotAllowed, false };
    if (code == 406 && message == "PHONE_NUMBER_INVALID")
        return { Kind::InvalidPhoneNumber, true };
    if (code == 400 && (message == "PHONE_CODE_INVALID" || message == "EMAIL_CODE_INVALID"))
        return { Kind::InvalidVerificationCode, true };
    if (code == 400 && (message == "PHONE_CODE_EXPIRED" || message == "EMAIL_CODE_EXPIRED"))
        return { Kind::ExpiredVerificationCode, true };
    if (code == 400 && message == "PASSWORD_HASH_INVALID")
        return { Kind::InvalidCloudPassword, true };
    return { Kind::Unknown, true };
}

} // namespace telegram_auth
