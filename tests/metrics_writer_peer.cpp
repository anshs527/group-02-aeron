#include "hft/service_metrics.hpp"
#include <cerrno>
#include <iostream>
#include <string>

// Pause a real Writer at allocation so a separate exporter can scrape at
// exactly the point where the public role used to be empty.
extern "C" int __real_posix_fallocate(int fd, off_t offset, off_t length);
extern "C" int __wrap_posix_fallocate(int fd, off_t offset, off_t length) {
    std::cout << "allocating" << std::endl;
    std::string instruction;
    if (!std::getline(std::cin, instruction) || instruction != "allocate")
        return ENOSPC;
    return __real_posix_fallocate(fd, offset, length);
}

int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    hft::metrics::Writer writer(argv[1]);
    std::cout << (hft::metrics::counters ? "active" : "inactive") << std::endl;
    std::string stop;
    std::getline(std::cin, stop);
}
