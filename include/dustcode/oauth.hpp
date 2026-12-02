#pragma once

#include "dustcode/http_client.hpp"
#include "dustcode/json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace dustcode {

// Verified production constants from official dust-tt/dust-cli (.env.production)
constexpr const char* kDefaultWorkosBaseUrl = "https://api.workos.com";
constexpr const char* kWorkosClientId = "client_01JGCT55T7FVDG9XF74925R1KT";
constexpr const char* kWorkosClaimNamespace = "https://dust.tt/";
constexpr const char* kWorkosScope = "openid profile email";

struct JwtClaims {
    int64_t exp = 0;
    std::string region;  // Normalized: "us" or "eu"
    std::string raw_region;
    std::string subject;
    std::string email;
    bool valid = false;
};

struct DeviceAuthStartResult {
    bool ok = false;
    std::string device_code;
    std::string user_code;
    std::string verification_uri;
    std::string verification_uri_complete;
    int expires_in = 600;
    int interval = 5;
    std::string error;
};

enum class OAuthPollStatus {
    Pending,
    SlowDown,
    Success,
    Failed
};

struct OAuthTokenResult {
    OAuthPollStatus status = OAuthPollStatus::Failed;
    std::string access_token;
    std::string refresh_token;
    int64_t expires_at = 0;
    std::string region = "us";
    std::string error;

    bool ok() const noexcept { return status == OAuthPollStatus::Success && !access_token.empty(); }
};

// Pure helpers (tested directly without network)
std::string base64url_decode(std::string_view input);
std::optional<Json> decode_jwt_payload(std::string_view jwt);
JwtClaims extract_jwt_claims(std::string_view jwt, std::string_view claim_namespace = kWorkosClaimNamespace);
std::string normalize_dust_region(std::string_view raw_region);

// WorkOS Device Authorization Grant (RFC 8628) — exact flow used by dust-tt/dust-cli
DeviceAuthStartResult oauth_start_device_flow(const HttpClient& http,
                                              std::string_view workos_base_url = kDefaultWorkosBaseUrl,
                                              std::string_view client_id = kWorkosClientId);

OAuthTokenResult oauth_poll_device_token(const HttpClient& http,
                                         std::string_view device_code,
                                         std::string_view workos_base_url = kDefaultWorkosBaseUrl,
                                         std::string_view client_id = kWorkosClientId);

OAuthTokenResult oauth_refresh_tokens(const HttpClient& http,
                                      std::string_view refresh_token,
                                      std::string_view workos_base_url = kDefaultWorkosBaseUrl,
                                      std::string_view client_id = kWorkosClientId);

}  // namespace dustcode
