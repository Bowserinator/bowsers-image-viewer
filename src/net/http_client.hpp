#pragma once

// Minimal cross-platform HTTP GET client for map tile fetching.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace biv::net {

struct HttpResponse {
    int status_code = 0;
    std::vector<std::byte> body;
    std::optional<std::int64_t> max_age_seconds;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return error.empty() && status_code >= 200 && status_code < 300; }
};

[[nodiscard]] HttpResponse http_get(std::string_view url, std::string_view user_agent, int timeout_seconds = 10);

}  // namespace biv::net
