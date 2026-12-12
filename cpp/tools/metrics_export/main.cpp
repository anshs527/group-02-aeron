#include "hft/service_metrics.hpp"
#include <cerrno>
#include <iostream>

// Emit a complete Prometheus textfile to stdout. Missing roles are optional.
int main(int argc, char** argv) {
    using namespace hft::metrics;
    if (argc != 2) {
        std::cerr << "usage: metrics_export METRICS_DIR\n";
        return 2;
    }
    int dir = open(argv[1], O_RDONLY | O_DIRECTORY);
    if (dir < 0)
        return 1;
    for (auto name : names)
        std::cout << "# TYPE hft_" << name << "_total counter\n";
    std::cout << "# TYPE hft_restarts_total counter\n";
    for (const auto role : {"local_exchange", "scripted_trader", "workload_trader"}) {
        auto filename = std::string(role) + ".v1";
        int fd = openat(dir, filename.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
        if (fd < 0 && errno == ENOENT)
            continue;
        struct stat info {};
        if (fd < 0 || fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size != sizeof(Page))
            return 1;
        void* page = mmap(nullptr, sizeof(Page), PROT_READ, MAP_SHARED, fd, 0);
        if (page == MAP_FAILED)
            return 1;
        for (std::size_t i = 0; i < count; ++i) {
            const auto value =
                std::atomic_ref<Word>(static_cast<Word*>(page)[i]).load(std::memory_order_relaxed);
            if (i == starts)
                std::cout << "hft_restarts_total{service=\"" << role << "\"} "
                          << (value ? value - 1 : 0) << '\n';
            std::cout << "hft_" << names[i] << "_total{service=\"" << role << "\"} " << value
                      << '\n';
        }
        munmap(page, sizeof(Page));
        close(fd);
    }
    close(dir);
    return std::cout.flush() ? 0 : 1;
}
