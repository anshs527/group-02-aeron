#pragma once

#include <cstdint>
#include <cstdio>
#include <istream>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

struct hdr_histogram;

// Latency distribution over HdrHistogram_c (issue #23, docs/experiments/workload.md section 8).
// Values are integer nanoseconds. The histogram is allocated once, in the
// constructor; record() never allocates, locks, logs or makes a system call.
// A value above the configured highest value is counted as overflow, never
// dropped and never clamped into the distribution.
namespace hft {

// A quantile in parts per 100 000: 50 000 is p50, 99 900 is p99.9. Integer, so
// ranks are exact and do not depend on floating-point rounding.
struct Quantile {
    std::uint32_t per_100k;
};
inline constexpr Quantile p50{50'000}, p95{95'000}, p99{99'000}, p999{99'900};

class LatencyHistogram {
  public:
    // Fixed run configuration: 1 ns to 1 h at 3 significant digits. Every run
    // uses it, so histograms from any two runs can be merged with add().
    static constexpr std::uint64_t default_lowest_ns = 1;
    static constexpr std::uint64_t default_highest_ns = 3'600'000'000'000;
    static constexpr int default_significant_digits = 3;

    LatencyHistogram();
    // Throws std::invalid_argument for a configuration HdrHistogram rejects
    // (lowest < 1, highest < 2 * lowest, digits outside 1..5) and
    // std::bad_alloc when the counts cannot be allocated.
    LatencyHistogram(std::uint64_t lowest_ns, std::uint64_t highest_ns, int significant_digits);
    LatencyHistogram(LatencyHistogram&& other) noexcept;
    LatencyHistogram& operator=(LatencyHistogram&& other) noexcept;
    LatencyHistogram(const LatencyHistogram&) = delete;
    LatencyHistogram& operator=(const LatencyHistogram&) = delete;
    ~LatencyHistogram();

    // Records one value. Returns false, and counts it as overflow, when the value
    // is above highest(). Allocation-free.
    bool record(std::uint64_t ns) noexcept;
    // Records `count` copies of a value; for replaying a raw dump.
    bool record(std::uint64_t ns, std::uint64_t count) noexcept;
    // Adds every count and the overflow of `other`; the configurations must match.
    void add(const LatencyHistogram& other);
    void reset() noexcept;

    std::uint64_t lowest() const noexcept { return lowest_; }
    std::uint64_t highest() const noexcept { return highest_; }
    int significant_digits() const noexcept { return digits_; }

    // In-range samples only; overflow() counts the rest.
    std::uint64_t count() const noexcept;
    std::uint64_t overflow() const noexcept { return overflow_; }
    std::uint64_t overflow_max() const noexcept { return overflow_max_; }
    // Precondition for the value queries: count() > 0. They throw std::logic_error
    // otherwise, so an empty distribution never yields a made-up value.
    std::uint64_t min() const;
    std::uint64_t max() const; // highest equivalent value of the largest sample
    double mean() const;
    // The highest equivalent value of the sample at rank ceil(q * count()).
    std::uint64_t percentile(Quantile q) const;
    // The same quantile over `denominator` >= count() commands, where the
    // `denominator - count()` missing ones (timeouts) are known to be worse than
    // every recorded sample and than `bound`. Returns nullopt ("unobserved") when
    // the rank falls among the missing commands, or when the recorded sample at
    // that rank may exceed `bound`, so a missing command could rank below it.
    std::optional<std::uint64_t> censored_percentile(Quantile q, std::uint64_t denominator,
                                                     std::uint64_t bound) const;

    // HdrHistogram's value equivalence at this precision.
    bool equivalent(std::uint64_t a, std::uint64_t b) const;
    std::uint64_t equivalent_range(std::uint64_t ns) const;

    // Lossless text dump (docs/experiments/workload.md section 8.3): a header line, one
    // "<lowestEquivalentNs> <count>" line per non-empty bucket, then "end".
    void write_raw(std::ostream& out, std::string_view name) const;
    // Reads one block written by write_raw; returns its histogram. Throws
    // std::invalid_argument on malformed input.
    static LatencyHistogram read_raw(std::istream& in, std::string* name = nullptr);
    // HdrHistogram's classic percentile distribution (.hgrm), values in ns.
    // Returns false if writing failed.
    bool write_percentiles(std::FILE* out) const;

  private:
    std::uint64_t value_at_rank(std::uint64_t rank, std::uint64_t* lowest_equivalent) const;

    hdr_histogram* h_ = nullptr;
    std::uint64_t lowest_ = 0, highest_ = 0;
    int digits_ = 0;
    std::uint64_t overflow_ = 0, overflow_max_ = 0;
};
} // namespace hft
