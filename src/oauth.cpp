#include "dustcode/oauth.hpp"

#include <chrono>
#include <cstdint>
#include <vector>

namespace dustcode {
namespace {

std::string strip_trailing_slash(std::string_view u) {
    std::string out(u);
    while (!out.empty() && out.back() == '/') out.pop_back();
    return out;
}

int64_t now_epoch_sec() {
    auto now = std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
}

}  // namespace

std::string base64url_decode(std::string_view input) {
    static const int kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,62,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,63,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };

    std::string out;
    out.reserve((input.size() * 3) / 4);
    int val = 0;
    int valb = -8;
    for (unsigned char c : input) {
        if (c == '=') break;
        int d = kDec[c];
        if (d < 0) continue;
        val = (val << 6) + d;
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

std::optional<Json> decode_jwt_payload(std::string_view jwt) {
    size_t dot1 = jwt.find('.');
    if (dot1 == std::string_view::npos) return std::nullopt;
    size_t dot2 = jwt.find('.', dot1 + 1);
    if (dot2 == std::string_view::npos || dot2 <= dot1 + 1) return std::nullopt;

    std::string decoded = base64url_decode(jwt.substr(dot1 + 1, dot2 - dot1 - 1));
    if (decoded.empty()) return std::nullopt;
    auto parsed = Json::parse(decoded);
    if (!parsed || !parsed->is_object()) return std::nullopt;
    return parsed;
}

std::string normalize_dust_region(std::string_view raw_region) {
    if (raw_region == "europe-west1" || raw_region == "eu" || raw_region == "EU") {
        return "eu";
    }
    return "us";
}

JwtClaims extract_jwt_claims(std::string_view jwt, std::string_view claim_namespace) {
    JwtClaims claims;
    auto payload = decode_jwt_payload(jwt);
    if (!payload) return claims;

    claims.valid = true;
    claims.exp = payload->get("exp").as_int(0);
    claims.subject = payload->get("sub").as_string_or("");
    claims.email = payload->get("email").as_string_or("");

    std::string region_key = std::string(claim_namespace) + "region";
    claims.raw_region = payload->get(region_key).as_string_or("");
    claims.region = normalize_dust_region(claims.raw_region);
    return claims;
}

DeviceAuthStartResult oauth_start_device_flow(const HttpClient& http,
                                              std::string_view workos_base_url,
                                              std::string_view client_id) {
    DeviceAuthStartResult res;
    HttpRequest req;
    req.method = "POST";
    req.url = strip_trailing_slash(workos_base_url) + "/user_management/authorize/device";
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    req.headers["Accept"] = "application/json";
    req.body = "client_id=" + url_encode(client_id) + "&scope=" + url_encode(kWorkosScope);

    HttpResponse resp = http.request(req);
    if (!resp.ok()) {
        res.error = !resp.error.empty()
                        ? resp.error
                        : ("WorkOS device auth failed (HTTP " + std::to_string(resp.status_code) +
                           "): " + resp.body.substr(0, 240));
        return res;
    }

    std::string parse_err;
    auto parsed = Json::parse(resp.body, &parse_err);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from WorkOS device auth: " + parse_err;
        return res;
    }

    res.device_code = parsed->get("device_code").as_string_or("");
    res.user_code = parsed->get("user_code").as_string_or("");
    res.verification_uri = parsed->get("verification_uri").as_string_or("");
    res.verification_uri_complete = parsed->get("verification_uri_complete").as_string_or(res.verification_uri);
    res.expires_in = static_cast<int>(parsed->get("expires_in").as_int(600));
    res.interval = static_cast<int>(parsed->get("interval").as_int(5));
    if (res.interval < 1) res.interval = 5;

    if (res.device_code.empty() || res.user_code.empty()) {
        res.error = "WorkOS response missing device_code or user_code";
        return res;
    }
    res.ok = true;
    return res;
}

OAuthTokenResult oauth_poll_device_token(const HttpClient& http,
                                         std::string_view device_code,
                                         std::string_view workos_base_url,
                                         std::string_view client_id) {
    OAuthTokenResult res;
    HttpRequest req;
    req.method = "POST";
    req.url = strip_trailing_slash(workos_base_url) + "/user_management/authenticate";
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    req.headers["Accept"] = "application/json";
    req.body = "grant_type=" + url_encode("urn:ietf:params:oauth:grant-type:device_code") +
               "&device_code=" + url_encode(device_code) +
               "&client_id=" + url_encode(client_id);

    HttpResponse resp = http.request(req);
    if (!resp.error.empty()) {
        res.status = OAuthPollStatus::Failed;
        res.error = resp.error;
        return res;
    }

    auto parsed = Json::parse(resp.body);
    if (!parsed || !parsed->is_object()) {
        res.status = OAuthPollStatus::Failed;
        res.error = "HTTP " + std::to_string(resp.status_code) + ": non-JSON response from WorkOS";
        return res;
    }

    if (parsed->contains("error") && parsed->get("error").is_string()) {
        std::string err_code = parsed->get("error").as_string();
        std::string err_desc = parsed->get("error_description").as_string_or(err_code);
        if (err_code == "authorization_pending") {
            res.status = OAuthPollStatus::Pending;
            return res;
        }
        if (err_code == "slow_down") {
            res.status = OAuthPollStatus::SlowDown;
            return res;
        }
        res.status = OAuthPollStatus::Failed;
        res.error = err_desc;
        return res;
    }

    if (!resp.ok()) {
        res.status = OAuthPollStatus::Failed;
        res.error = "WorkOS authenticate HTTP " + std::to_string(resp.status_code);
        return res;
    }

    res.access_token = parsed->get("access_token").as_string_or("");
    res.refresh_token = parsed->get("refresh_token").as_string_or("");
    if (res.access_token.empty()) {
        res.status = OAuthPollStatus::Failed;
        res.error = "WorkOS response missing access_token";
        return res;
    }

    JwtClaims claims = extract_jwt_claims(res.access_token);
    if (claims.valid && claims.exp > 0) {
        res.expires_at = claims.exp;
    } else {
        int64_t expires_in = parsed->get("expires_in").as_int(300);
        res.expires_at = now_epoch_sec() + (expires_in > 0 ? expires_in : 300);
    }
    res.region = claims.valid ? claims.region : "us";
    res.status = OAuthPollStatus::Success;
    return res;
}

OAuthTokenResult oauth_refresh_tokens(const HttpClient& http,
                                      std::string_view refresh_token,
                                      std::string_view workos_base_url,
                                      std::string_view client_id) {
    OAuthTokenResult res;
    if (refresh_token.empty()) {
        res.status = OAuthPollStatus::Failed;
        res.error = "No refresh token available";
        return res;
    }

    HttpRequest req;
    req.method = "POST";
    req.url = strip_trailing_slash(workos_base_url) + "/user_management/authenticate";
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    req.headers["Accept"] = "application/json";
    req.body = "grant_type=refresh_token&client_id=" + url_encode(client_id) +
               "&refresh_token=" + url_encode(refresh_token);

    HttpResponse resp = http.request(req);
    if (!resp.ok()) {
        res.status = OAuthPollStatus::Failed;
        res.error = !resp.error.empty()
                        ? resp.error
                        : ("Token refresh failed (HTTP " + std::to_string(resp.status_code) + ")");
        return res;
    }

    auto parsed = Json::parse(resp.body);
    if (!parsed || !parsed->is_object()) {
        res.status = OAuthPollStatus::Failed;
        res.error = "Invalid JSON from WorkOS token refresh";
        return res;
    }

    res.access_token = parsed->get("access_token").as_string_or("");
    res.refresh_token = parsed->get("refresh_token").as_string_or(std::string(refresh_token));
    if (res.access_token.empty()) {
        res.status = OAuthPollStatus::Failed;
        res.error = "Refresh response missing access_token";
        return res;
    }

    JwtClaims claims = extract_jwt_claims(res.access_token);
    if (claims.valid && claims.exp > 0) {
        res.expires_at = claims.exp;
    } else {
        int64_t expires_in = parsed->get("expires_in").as_int(300);
        res.expires_at = now_epoch_sec() + (expires_in > 0 ? expires_in : 300);
    }
    res.region = claims.valid ? claims.region : "us";
    res.status = OAuthPollStatus::Success;
    return res;
}

}  // namespace dustcode
