#pragma once
#include <okuread/app/session.hpp>

namespace okuread::prototype {
// A manual reading hold belongs to one accepted document. Refresh must not
// inherit time already spent reading the previous snapshot.
class ReadingHold final {
public:
    void observe(RequestToken token,std::int64_t now_ms) noexcept {
        if(!token_ || *token_!=token) { token_=token;started_ms_=now_ms; }
    }
    [[nodiscard]] bool elapsed(std::int64_t now_ms,std::int64_t duration_ms) const noexcept {
        return token_.has_value() && now_ms>=started_ms_ && now_ms-started_ms_>=duration_ms;
    }
private:
    std::optional<RequestToken> token_;std::int64_t started_ms_{};
};
}
