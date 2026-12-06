#pragma once
#include <cstdint>
#include <string>
namespace hft::md {
// Local persistent filesystem only. Hold the stable lock across counter replacement.
class FeedSession {
  public:
    explicit FeedSession(const std::string& path);
    ~FeedSession();
    FeedSession(const FeedSession&) = delete;
    FeedSession& operator=(const FeedSession&) = delete;
    std::uint64_t id() const { return id_; }

  private:
    int lock_ = -1;
    std::uint64_t id_ = 0;
};
} // namespace hft::md
