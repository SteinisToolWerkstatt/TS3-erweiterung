#pragma once
#include <algorithm>
#include <string>

namespace rufnamen {
inline std::string trim(std::string text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

inline std::string automatic(std::string nickname) {
    nickname = trim(nickname);
    // A tag must have a matching bracket and leave a name behind.
    while (!nickname.empty() && nickname.front() == '[') {
        auto close = nickname.find(']');
        if (close == std::string::npos || close > 25) break;
        auto rest = trim(nickname.substr(close + 1));
        if (rest.empty()) break;
        nickname = rest;
    }

    auto separator = nickname.find_first_of("|/");
    if (separator != std::string::npos) {
        auto pilot = trim(nickname.substr(0, separator));
        auto call = trim(nickname.substr(separator + 1));
        nickname = call.empty() ? pilot : call;
    }
    if (nickname.size() > 4 && nickname.compare(0, 2, "oO") == 0 &&
        nickname.compare(nickname.size()-2, 2, "Oo") == 0)
        nickname = nickname.substr(2, nickname.size() - 4);
    std::replace(nickname.begin(), nickname.end(), '_', ' ');
    return trim(nickname);
}
} // namespace rufnamen
