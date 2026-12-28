#pragma once

#include <cstddef>

namespace single_window::experiments::host {

// Report inherited numeric settings without changing the collector or logging arbitrary
// environment contents. Unity chooses its own defaults when a setting is absent.
template <std::size_t N, class Reader>
const char* ReadGcSetting(const char* name, char (&buffer)[N], Reader read) noexcept {
    const auto length = read(name, buffer, N);
    if (!length || length >= N) return "unset";
    for (std::size_t i = 0; i < length; ++i) {
        if (buffer[i] < '0' || buffer[i] > '9') return "invalid";
    }
    buffer[length] = '\0';
    return buffer;
}

}  // namespace single_window::experiments::host
