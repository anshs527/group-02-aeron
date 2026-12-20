#include <aeron_counters.h>
#include <aeronc.h>
#include <concurrent/aeron_counters_manager.h>

#include <cstring>
#include <iostream>
#include <string_view>

namespace {
void print_position(int64_t value, int32_t id, int32_t type, const uint8_t* bytes, size_t length,
                    const char*, size_t, void*) {
    if (type == AERON_COUNTER_SYSTEM_COUNTER_TYPE_ID) {
        int32_t system_id{};
        if (length >= sizeof(system_id)) {
            std::memcpy(&system_id, bytes, sizeof(system_id));
            std::cout << "system\t" << id << '\t' << system_id << '\t' << value << '\n';
        }
        return;
    }
    if (type != AERON_COUNTER_SUBSCRIPTION_POSITION_TYPE_ID &&
        type != AERON_COUNTER_PUBLISHER_POSITION_TYPE_ID &&
        type != AERON_COUNTER_SENDER_POSITION_TYPE_ID &&
        type != AERON_COUNTER_RECEIVER_POSITION_TYPE_ID)
        return;

    aeron_stream_position_counter_key_layout_t key{};
    if (length < sizeof(key))
        return;
    std::memcpy(&key, bytes, sizeof(key));
    if (key.channel_length <= 0 || static_cast<size_t>(key.channel_length) > sizeof(key.channel) ||
        value < 0)
        return;
    const std::string_view channel(key.channel, static_cast<size_t>(key.channel_length));
    if ((channel != "aeron:ipc" && !channel.starts_with("aeron:udp?")) ||
        channel.find_first_of("\r\n\t") != channel.npos)
        return;
    std::cout << type << '\t' << id << '\t' << key.registration_id << '\t' << key.session_id << '\t'
              << key.stream_id << '\t' << value << '\t' << channel << '\n';
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    aeron_cnc_t* cnc = nullptr;
    if (aeron_cnc_init(&cnc, argv[1], 150) < 0)
        return 1;
    aeron_counters_reader_foreach_counter(aeron_cnc_counters_reader(cnc), print_position, nullptr);
    aeron_cnc_close(cnc);
    return std::cout.flush() ? 0 : 1;
}
