#include <iostream>
#include <string>
#include <chrono>
#include "../include/json.hpp"

using json = nlohmann::json;

std::string extractJson(const std::string &s) {
    size_t a = s.find('{');
    size_t b = s.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) return "";
    return s.substr(a, b - a + 1);
}

int main() {
    using namespace std::chrono;
    auto lastWarn = steady_clock::time_point::min();
    const auto warnInterval = seconds(5); // short for test

    std::string line;
    while (std::getline(std::cin, line)) {
        auto payload = extractJson(line);
        if (payload.empty()) continue;
        std::cerr << "[DBG] payload='" << payload << "'\n";
        try {
            auto j = json::parse(payload);
            std::cerr << "[PARSED] '" << payload << "' -> " << j.dump() << "\n";
            std::cout << "[OK] Parsed: " << j.dump() << "\n";
        } catch (const nlohmann::json::parse_error &e) {
            auto now = steady_clock::now();
            if (now - lastWarn >= warnInterval) {
                lastWarn = now;
                std::cerr << "[WARN] JSON error: " << e.what() << "\n";
            }
            // else suppressed
        }
    }
    return 0;
}
