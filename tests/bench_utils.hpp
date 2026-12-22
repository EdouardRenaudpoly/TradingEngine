#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

namespace bench {

// Median cost of two back-to-back steady_clock::now() calls.
inline int64_t clockOverheadNs() {
    static const int64_t overhead = [] {
        std::vector<int64_t> s(10'000);
        for (auto& x : s) {
            auto t0 = std::chrono::steady_clock::now();
            auto t1 = std::chrono::steady_clock::now();
            x = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
        }
        std::sort(s.begin(), s.end());
        return s[s.size() / 2];
    }();
    return overhead;
}

template<typename Fn>
int64_t timeNs(Fn&& fn) {
    auto t0 = std::chrono::steady_clock::now();
    fn();
    auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
}

// Percentiles of the samples, with the clock overhead subtracted.
inline void report(const std::string& name, std::vector<int64_t> s) {
    if (s.empty()) return;
    std::sort(s.begin(), s.end());
    const int64_t overhead = clockOverheadNs();
    auto at = [&](double q) {
        auto i = static_cast<std::size_t>(q * (s.size() - 1));
        return std::max<int64_t>(0, s[i] - overhead);
    };
    std::cout << "[bench] " << std::left << std::setw(28) << name
              << " n=" << std::setw(6) << s.size()
              << " p50=" << std::setw(6) << at(0.50)
              << " p90=" << std::setw(6) << at(0.90)
              << " p99=" << std::setw(6) << at(0.99)
              << " ns (clock overhead " << overhead << " ns subtracted)\n";
}

} // namespace bench
