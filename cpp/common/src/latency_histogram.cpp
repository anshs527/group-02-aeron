#include "hft/latency_histogram.hpp"

#include <hdr/hdr_histogram.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <limits>
#include <map>
#include <new>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace hft {
namespace {
constexpr auto int64_max = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());

// ceil(q * n / 100 000), at least 1; exact in 128-bit integers.
std::uint64_t rank_of(Quantile q, std::uint64_t n) {
    if (q.per_100k > 100'000)
        throw std::invalid_argument("latency histogram: quantile above 100%");
    __extension__ using u128 = unsigned __int128;
    const auto scaled = static_cast<u128>(q.per_100k) * n;
    const auto rank = static_cast<std::uint64_t>((scaled + 99'999) / 100'000);
    return std::max<std::uint64_t>(rank, 1);
}

std::uint64_t parse_u64(std::string_view text, const char* what) {
    std::uint64_t value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size())
        throw std::invalid_argument(std::string("latency histogram raw dump: invalid ") + what);
    return value;
}
} // namespace

LatencyHistogram::LatencyHistogram()
    : LatencyHistogram(default_lowest_ns, default_highest_ns, default_significant_digits) {}

LatencyHistogram::LatencyHistogram(std::uint64_t lowest_ns, std::uint64_t highest_ns,
                                   int significant_digits)
    : lowest_(lowest_ns), highest_(highest_ns), digits_(significant_digits) {
    if (lowest_ns < 1 || highest_ns > int64_max || highest_ns < 2 * lowest_ns ||
        significant_digits < 1 || significant_digits > 5)
        throw std::invalid_argument("latency histogram: invalid range or precision");
    const int status = hdr_init(static_cast<std::int64_t>(lowest_ns),
                                static_cast<std::int64_t>(highest_ns), significant_digits, &h_);
    if (status == ENOMEM)
        throw std::bad_alloc();
    if (status != 0 || h_ == nullptr)
        throw std::invalid_argument("latency histogram: hdr_init rejected the configuration");
}

LatencyHistogram::LatencyHistogram(LatencyHistogram&& other) noexcept
    : h_(std::exchange(other.h_, nullptr)), lowest_(other.lowest_), highest_(other.highest_),
      digits_(other.digits_), overflow_(other.overflow_), overflow_max_(other.overflow_max_) {}

LatencyHistogram& LatencyHistogram::operator=(LatencyHistogram&& other) noexcept {
    if (this != &other) {
        if (h_)
            hdr_close(h_);
        h_ = std::exchange(other.h_, nullptr);
        lowest_ = other.lowest_;
        highest_ = other.highest_;
        digits_ = other.digits_;
        overflow_ = other.overflow_;
        overflow_max_ = other.overflow_max_;
    }
    return *this;
}

LatencyHistogram::~LatencyHistogram() {
    if (h_)
        hdr_close(h_);
}

bool LatencyHistogram::record(std::uint64_t ns) noexcept { return record(ns, 1); }

bool LatencyHistogram::record(std::uint64_t ns, std::uint64_t count) noexcept {
    // HdrHistogram rounds its top bucket up, so it would accept some values above
    // highest(). The explicit check makes the overflow boundary exactly highest().
    if (ns > highest_ || count > int64_max ||
        !hdr_record_values(h_, static_cast<std::int64_t>(ns), static_cast<std::int64_t>(count))) {
        overflow_ += count;
        overflow_max_ = std::max(overflow_max_, ns);
        return false;
    }
    return true;
}

void LatencyHistogram::add(const LatencyHistogram& other) {
    if (other.lowest_ != lowest_ || other.highest_ != highest_ || other.digits_ != digits_)
        throw std::invalid_argument("latency histogram: add with a different configuration");
    if (hdr_add(h_, other.h_) != 0)
        throw std::logic_error("latency histogram: add dropped values");
    overflow_ += other.overflow_;
    overflow_max_ = std::max(overflow_max_, other.overflow_max_);
}

void LatencyHistogram::reset() noexcept {
    hdr_reset(h_);
    overflow_ = 0;
    overflow_max_ = 0;
}

std::uint64_t LatencyHistogram::count() const noexcept {
    return static_cast<std::uint64_t>(hdr_total_count(h_));
}

std::uint64_t LatencyHistogram::min() const {
    if (count() == 0)
        throw std::logic_error("latency histogram: no samples");
    return static_cast<std::uint64_t>(hdr_min(h_));
}

std::uint64_t LatencyHistogram::max() const {
    if (count() == 0)
        throw std::logic_error("latency histogram: no samples");
    return static_cast<std::uint64_t>(hdr_max(h_));
}

double LatencyHistogram::mean() const {
    if (count() == 0)
        throw std::logic_error("latency histogram: no samples");
    return hdr_mean(h_);
}

std::uint64_t LatencyHistogram::value_at_rank(std::uint64_t rank,
                                              std::uint64_t* lowest_equivalent) const {
    hdr_iter iter;
    hdr_iter_recorded_init(&iter, h_);
    while (hdr_iter_next(&iter)) {
        if (static_cast<std::uint64_t>(iter.cumulative_count) >= rank) {
            if (lowest_equivalent)
                *lowest_equivalent = static_cast<std::uint64_t>(iter.lowest_equivalent_value);
            return static_cast<std::uint64_t>(iter.highest_equivalent_value);
        }
    }
    throw std::logic_error("latency histogram: rank beyond the recorded count");
}

std::uint64_t LatencyHistogram::percentile(Quantile q) const {
    const auto n = count();
    if (n == 0)
        throw std::logic_error("latency histogram: no samples");
    return value_at_rank(rank_of(q, n), nullptr);
}

std::optional<std::uint64_t> LatencyHistogram::censored_percentile(Quantile q,
                                                                   std::uint64_t denominator,
                                                                   std::uint64_t bound) const {
    const auto n = count();
    if (denominator < n)
        throw std::invalid_argument("latency histogram: denominator below the sample count");
    if (denominator == 0)
        return std::nullopt;
    const auto rank = rank_of(q, denominator);
    if (rank > n)
        return std::nullopt;
    const auto value = value_at_rank(rank, nullptr);
    if (n < denominator && value > bound)
        return std::nullopt;
    return value;
}

bool LatencyHistogram::equivalent(std::uint64_t a, std::uint64_t b) const {
    return hdr_values_are_equivalent(h_, static_cast<std::int64_t>(std::min(a, int64_max)),
                                     static_cast<std::int64_t>(std::min(b, int64_max)));
}

std::uint64_t LatencyHistogram::equivalent_range(std::uint64_t ns) const {
    return static_cast<std::uint64_t>(
        hdr_size_of_equivalent_value_range(h_, static_cast<std::int64_t>(std::min(ns, int64_max))));
}

void LatencyHistogram::write_raw(std::ostream& out, std::string_view name) const {
    if (name.empty() || name.find_first_of(" \t\n=") != std::string_view::npos)
        throw std::invalid_argument("latency histogram: invalid name");
    out << "histogram=" << name << " unit=ns lowest=" << lowest_ << " highest=" << highest_
        << " significantDigits=" << digits_ << " totalCount=" << count()
        << " overflow=" << overflow_ << " overflowMaxNs=" << overflow_max_ << '\n';
    hdr_iter iter;
    hdr_iter_recorded_init(&iter, h_);
    while (hdr_iter_next(&iter))
        out << iter.lowest_equivalent_value << ' ' << iter.count << '\n';
    out << "end\n";
}

LatencyHistogram LatencyHistogram::read_raw(std::istream& in, std::string* name) {
    std::string line;
    if (!std::getline(in, line))
        throw std::invalid_argument("latency histogram raw dump: missing header");
    std::map<std::string, std::string, std::less<>> header;
    std::istringstream fields(line);
    std::string field;
    while (fields >> field) {
        const auto equal = field.find('=');
        if (equal == std::string::npos ||
            !header.emplace(field.substr(0, equal), field.substr(equal + 1)).second)
            throw std::invalid_argument("latency histogram raw dump: bad header field " + field);
    }
    for (const auto* key : {"histogram", "unit", "lowest", "highest", "significantDigits",
                            "totalCount", "overflow", "overflowMaxNs"})
        if (!header.contains(key))
            throw std::invalid_argument(std::string("latency histogram raw dump: missing ") + key);
    if (header.size() != 8 || header["unit"] != "ns")
        throw std::invalid_argument("latency histogram raw dump: unexpected header");
    const auto digits = parse_u64(header["significantDigits"], "significantDigits");
    if (digits > 5)
        throw std::invalid_argument("latency histogram raw dump: invalid significantDigits");
    LatencyHistogram result(parse_u64(header["lowest"], "lowest"),
                            parse_u64(header["highest"], "highest"), static_cast<int>(digits));
    while (true) {
        if (!std::getline(in, line))
            throw std::invalid_argument("latency histogram raw dump: missing end");
        if (line == "end")
            break;
        const auto space = line.find(' ');
        if (space == std::string::npos)
            throw std::invalid_argument("latency histogram raw dump: bad bucket line");
        const auto value = parse_u64(std::string_view(line).substr(0, space), "value");
        const auto count = parse_u64(std::string_view(line).substr(space + 1), "count");
        if (count == 0 || !result.record(value, count))
            throw std::invalid_argument("latency histogram raw dump: bucket out of range");
    }
    if (result.count() != parse_u64(header["totalCount"], "totalCount"))
        throw std::invalid_argument("latency histogram raw dump: totalCount mismatch");
    result.overflow_ = parse_u64(header["overflow"], "overflow");
    result.overflow_max_ = parse_u64(header["overflowMaxNs"], "overflowMaxNs");
    if (name)
        *name = header["histogram"];
    return result;
}

bool LatencyHistogram::write_percentiles(std::FILE* out) const {
    return hdr_percentiles_print(h_, out, 5, 1.0, CLASSIC) == 0;
}
} // namespace hft
