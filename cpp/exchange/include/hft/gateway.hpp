#pragma once

#include "hft/protocol.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace hft {
class CommandSink {
  public:
    virtual ~CommandSink() = default;
    virtual void submit(const NewOrder& order) = 0;
    virtual void cancel(const CancelOrder& request) = 0;
    virtual void replace(const ReplaceOrder& request) = 0;
};

enum class GatewayAction : std::uint8_t { forwarded, rejected, session_closed };

struct GatewayResult {
    GatewayAction action;
    std::optional<OrderRejected> reject;
    bool operator==(const GatewayResult&) const = default;
};

class GatewaySession {
  public:
    GatewaySession(std::optional<std::uint32_t> bound_client_id,
                   std::span<const std::uint32_t> symbols, CommandSink& engine);
    GatewaySession(const GatewaySession&) = delete;
    GatewaySession& operator=(const GatewaySession&) = delete;

    GatewayResult on_frame(std::span<char> frame);

    bool closed() const { return closed_; }
    std::uint64_t uncorrelatable_frames() const { return uncorrelatable_frames_; }
    std::uint64_t frames_after_close() const { return frames_after_close_; }

  private:
    GatewayResult close();
    GatewayResult reject(std::uint64_t client_order_id, std::optional<std::uint32_t> symbol_id,
                         RequestType type, RejectReason reason) const;
    bool known_symbol(std::uint32_t symbol_id) const;
    GatewayResult on_new_order(std::span<char> frame, std::uint16_t version, std::uint16_t block,
                               std::uint64_t client_order_id);
    GatewayResult on_cancel_order(std::span<char> frame, std::uint16_t version, std::uint16_t block,
                                  std::uint64_t client_order_id);
    GatewayResult on_replace_order(std::span<char> frame, std::uint16_t version,
                                   std::uint16_t block, std::uint64_t client_order_id);

    std::optional<std::uint32_t> bound_client_id_;
    std::vector<std::uint32_t> symbols_;
    CommandSink& engine_;
    bool closed_ = false;
    std::uint64_t uncorrelatable_frames_ = 0;
    std::uint64_t frames_after_close_ = 0;
};
} // namespace hft
