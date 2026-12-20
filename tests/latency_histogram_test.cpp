// Range, precision, overflow and sample-count tests for the HdrHistogram wrapper
// (issue #23, docs/experiments/workload.md section 8).
#include "hft/latency_histogram.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>
#include <string>

namespace {
using hft::LatencyHistogram;
using hft::p50;
using hft::p95;
using hft::p99;
using hft::p999;
using hft::Quantile;

constexpr std::uint64_t highest = LatencyHistogram::default_highest_ns;

TEST(LatencyHistogram, FixedConfigurationIsNanosecondsToOneHourAtThreeDigits) {
    LatencyHistogram h;
    EXPECT_EQ(h.lowest(), 1U);
    EXPECT_EQ(h.highest(), 3'600'000'000'000U);
    EXPECT_EQ(h.significant_digits(), 3);
    EXPECT_EQ(h.count(), 0U);
    EXPECT_EQ(h.overflow(), 0U);
    EXPECT_THROW((void)h.min(), std::logic_error) << "no made-up value for an empty histogram";
    EXPECT_THROW((void)h.percentile(p50), std::logic_error);
}

TEST(LatencyHistogram, RejectsInvalidConfigurations) {
    EXPECT_THROW(LatencyHistogram(0, 1000, 3), std::invalid_argument);
    EXPECT_THROW(LatencyHistogram(10, 15, 3), std::invalid_argument) << "highest < 2 * lowest";
    EXPECT_THROW(LatencyHistogram(1, 1000, 0), std::invalid_argument);
    EXPECT_THROW(LatencyHistogram(1, 1000, 6), std::invalid_argument);
    EXPECT_THROW(LatencyHistogram(1, std::numeric_limits<std::uint64_t>::max(), 3),
                 std::invalid_argument);
}

TEST(LatencyHistogram, RangeEndsAreRecordedAndOverflowIsCountedNotLost) {
    LatencyHistogram h;
    EXPECT_TRUE(h.record(0));
    EXPECT_TRUE(h.record(1));
    EXPECT_TRUE(h.record(highest));
    EXPECT_EQ(h.count(), 3U);
    EXPECT_EQ(h.min(), 0U);
    EXPECT_TRUE(h.equivalent(h.max(), highest));
    EXPECT_FALSE(h.record(highest + 1)) << "HdrHistogram's rounded-up top bucket is not used";
    EXPECT_FALSE(h.record(std::numeric_limits<std::uint64_t>::max()));
    EXPECT_FALSE(h.record(highest + 7, 5));
    EXPECT_EQ(h.count(), 3U) << "overflow never enters the distribution";
    EXPECT_EQ(h.overflow(), 7U);
    EXPECT_EQ(h.overflow_max(), std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(h.count() + h.overflow(), 10U) << "every attempted sample is accounted for";
    h.reset();
    EXPECT_EQ(h.count() + h.overflow(), 0U);
}

TEST(LatencyHistogram, SmallConfigurationOverflowBoundaryIsExact) {
    LatencyHistogram h(1, 1000, 2);
    EXPECT_TRUE(h.record(1000));
    EXPECT_FALSE(h.record(1001));
    EXPECT_EQ(h.count(), 1U);
    EXPECT_EQ(h.overflow(), 1U);
}

TEST(LatencyHistogram, PrecisionIsThreeSignificantDigits) {
    LatencyHistogram h;
    // 1 ns resolution up to 2047 ns (2048 sub-buckets).
    for (std::uint64_t v : {1U, 2U, 1000U, 2047U}) {
        EXPECT_EQ(h.equivalent_range(v), 1U) << v;
        EXPECT_FALSE(h.equivalent(v, v + 1)) << v;
    }
    // Relative bucket width never exceeds 0.1 %: 3 significant digits.
    for (std::uint64_t v = 2048; v < highest / 2; v = v * 3 + 7)
        EXPECT_LE(h.equivalent_range(v) * 1000, v) << v;
    EXPECT_EQ(h.equivalent_range(1'000'000), 512U);
    constexpr std::uint64_t bucket = std::uint64_t{1} << 20; // first value of a bucket
    EXPECT_EQ(h.equivalent_range(bucket), 1024U);
    EXPECT_TRUE(h.equivalent(bucket, bucket + 1023));
    EXPECT_FALSE(h.equivalent(bucket, bucket + 1024));
    // A recorded value comes back within its bucket.
    h.record(123'456'789);
    EXPECT_LE(h.max() - 123'456'789, h.equivalent_range(123'456'789));
    EXPECT_LE(123'456'789 - h.min(), h.equivalent_range(123'456'789));
}

TEST(LatencyHistogram, SampleCountsAndKnownPercentiles) {
    LatencyHistogram h;
    for (std::uint64_t v = 1; v <= 100'000; ++v)
        ASSERT_TRUE(h.record(v));
    EXPECT_EQ(h.count(), 100'000U);
    EXPECT_EQ(h.overflow(), 0U);
    const auto near = [&](std::uint64_t got, std::uint64_t want) {
        EXPECT_GE(got, want) << "highest equivalent value is reported";
        EXPECT_LE(got - want, h.equivalent_range(want)) << want;
    };
    near(h.percentile(p50), 50'000);
    near(h.percentile(p95), 95'000);
    near(h.percentile(p99), 99'000);
    near(h.percentile(p999), 99'900);
    near(h.max(), 100'000);
    EXPECT_EQ(h.min(), 1U);
    EXPECT_NEAR(h.mean(), 50'000.5, 50.0);
    EXPECT_LE(h.percentile(p50), h.percentile(p95));
    EXPECT_LE(h.percentile(p99), h.max());
    EXPECT_EQ(h.percentile(Quantile{100'000}), h.max());
    // Ranks are ceil(q * n): p50 of {10, 20} is the first sample.
    LatencyHistogram two;
    two.record(10);
    two.record(20);
    EXPECT_EQ(two.percentile(p50), 10U);
    EXPECT_EQ(two.percentile(Quantile{50'001}), 20U);
    EXPECT_THROW((void)two.percentile(Quantile{100'001}), std::invalid_argument);
}

TEST(LatencyHistogram, CensoredPercentilesNeverInventValues) {
    LatencyHistogram h;
    for (std::uint64_t v = 1; v <= 90; ++v)
        h.record(v * 1000);
    const std::uint64_t bound = 1'000'000;
    // 90 answered of 100: the 10 missing are worse than every sample.
    EXPECT_EQ(h.censored_percentile(p50, 100, bound), h.percentile(Quantile{55'555}))
        << "rank 50 of 90";
    EXPECT_EQ(h.censored_percentile(Quantile{90'000}, 100, bound), h.percentile(Quantile{100'000}));
    EXPECT_FALSE(h.censored_percentile(p95, 100, bound).has_value()) << "rank 95 > 90 answered";
    EXPECT_FALSE(h.censored_percentile(p99, 100, bound).has_value());
    // A sample above the bound could rank above a missing command: unobserved.
    EXPECT_FALSE(h.censored_percentile(p50, 100, 10'000).has_value());
    // With nothing missing the bound does not apply and the result is percentile().
    EXPECT_EQ(h.censored_percentile(p99, 90, 0), h.percentile(p99));
    EXPECT_THROW((void)h.censored_percentile(p50, 89, bound), std::invalid_argument);
    LatencyHistogram empty;
    EXPECT_FALSE(empty.censored_percentile(p50, 0, bound).has_value());
    EXPECT_FALSE(empty.censored_percentile(p50, 5, bound).has_value());
}

TEST(LatencyHistogram, AddMergesCountsAndOverflow) {
    LatencyHistogram a, b;
    a.record(100);
    a.record(highest + 1);
    b.record(200);
    b.record(300);
    a.add(b);
    EXPECT_EQ(a.count(), 3U);
    EXPECT_EQ(a.overflow(), 1U);
    EXPECT_EQ(a.max(), 300U);
    LatencyHistogram other(1, 1000, 3);
    EXPECT_THROW(a.add(other), std::invalid_argument);
}

TEST(LatencyHistogram, RawDumpRoundTripsLosslessly) {
    LatencyHistogram h;
    std::uint64_t v = 1;
    for (int i = 0; i < 2000; ++i) {
        h.record(v % 5'000'000'000);
        v = v * 6364136223846793005ULL + 1442695040888963407ULL;
    }
    h.record(0, 3);
    h.record(highest + 9);
    std::stringstream text;
    h.write_raw(text, "service.accepted");
    EXPECT_EQ(text.str().rfind("histogram=service.accepted unit=ns lowest=1 highest=3600000000000 "
                               "significantDigits=3 totalCount=2003 overflow=1 overflowMaxNs=",
                               0),
              0U);
    std::string name;
    const auto back = LatencyHistogram::read_raw(text, &name);
    EXPECT_EQ(name, "service.accepted");
    EXPECT_EQ(back.count(), h.count());
    EXPECT_EQ(back.overflow(), 1U);
    EXPECT_EQ(back.overflow_max(), highest + 9);
    EXPECT_EQ(back.min(), h.min());
    EXPECT_EQ(back.max(), h.max());
    for (const auto q : {p50, p95, p99, p999, Quantile{1}, Quantile{100'000}})
        EXPECT_EQ(back.percentile(q), h.percentile(q)) << q.per_100k;
    std::stringstream again;
    back.write_raw(again, "service.accepted");
    EXPECT_EQ(again.str(), [&] {
        std::stringstream first;
        h.write_raw(first, "service.accepted");
        return first.str();
    }()) << "the dump is a fixed point";
}

TEST(LatencyHistogram, RawDumpRejectsMalformedInput) {
    for (const char* text :
         {"",
          "histogram=x unit=us lowest=1 highest=10 significantDigits=1 totalCount=0 "
          "overflow=0 overflowMaxNs=0\nend\n",
          "histogram=x unit=ns lowest=1 highest=10 significantDigits=1 totalCount=1 "
          "overflow=0 overflowMaxNs=0\n5 1\n",
          "histogram=x unit=ns lowest=1 highest=10 significantDigits=1 totalCount=2 "
          "overflow=0 overflowMaxNs=0\n5 1\nend\n",
          "histogram=x unit=ns lowest=1 highest=10 significantDigits=1 totalCount=1 "
          "overflow=0 overflowMaxNs=0\n11 1\nend\n"}) {
        std::istringstream in(text);
        EXPECT_THROW(LatencyHistogram::read_raw(in), std::invalid_argument) << text;
    }
    LatencyHistogram h;
    std::ostringstream out;
    EXPECT_THROW(h.write_raw(out, "has space"), std::invalid_argument);
}

TEST(LatencyHistogram, PercentileDistributionIsHgrmInNanoseconds) {
    LatencyHistogram h;
    for (std::uint64_t v = 1000; v <= 2000; ++v)
        h.record(v);
    char* buffer = nullptr;
    std::size_t size = 0;
    std::FILE* file = ::open_memstream(&buffer, &size);
    ASSERT_NE(file, nullptr);
    EXPECT_TRUE(h.write_percentiles(file));
    std::fclose(file);
    const std::string text(buffer, size);
    std::free(buffer);
    EXPECT_NE(text.find("Value"), std::string::npos);
    EXPECT_NE(text.find("Percentile"), std::string::npos);
    EXPECT_NE(text.find("Total count    =         1001]"), std::string::npos) << text;
    EXPECT_NE(text.find("#[Max     =     2000.000"), std::string::npos) << text;
    EXPECT_NE(text.find("#[Mean    =     1500.000"), std::string::npos) << text;
}
} // namespace
