#include "hft/feed_session.hpp"
#include <array>
#include <cerrno>
#include <charconv>
#include <fcntl.h>
#include <filesystem>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace hft::md {
namespace {
class File {
  public:
    int fd;
    explicit File(int value) : fd(value) {
        if (fd < 0)
            throw std::system_error(errno, std::generic_category(), "market-data session: open");
    }
    ~File() {
        if (fd >= 0)
            ::close(fd);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};
void ensure(bool ok) {
    if (!ok)
        throw std::runtime_error("market-data session: malformed or exhausted state");
}
void syscall_ok(bool ok, const char* operation) {
    if (!ok)
        throw std::system_error(errno, std::generic_category(), operation);
}
void regular_file(int fd) {
    struct stat status {};
    syscall_ok(::fstat(fd, &status) == 0, "market-data session: fstat");
    ensure(S_ISREG(status.st_mode));
}
} // namespace
FeedSession::FeedSession(const std::string& path) {
    if (path.empty() || path.front() != '/')
        throw std::invalid_argument("market-data session state requires an absolute path");
    File lock(::open((path + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
    regular_file(lock.fd);
    syscall_ok(::flock(lock.fd, LOCK_EX | LOCK_NB) == 0, "market-data session: lock");
    std::uint64_t next = 1;
    const int input = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (input >= 0) {
        File file(input);
        regular_file(file.fd);
        std::array<char, 32> bytes{};
        const auto count = ::read(file.fd, bytes.data(), bytes.size());
        ensure(count > 1 && count < static_cast<ssize_t>(bytes.size()) &&
               bytes[static_cast<std::size_t>(count - 1)] == '\n');
        const auto end = bytes.data() + count - 1;
        const auto parsed = std::from_chars(bytes.data(), end, next);
        ensure(parsed.ec == std::errc{} && parsed.ptr == end && next > 0);
    } else {
        syscall_ok(errno == ENOENT, "market-data session: open state");
    }
    ensure(next < UINT64_MAX);
    const auto parent = std::filesystem::path(path).parent_path();
    File directory(::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    std::string temporary = path + ".tmp.XXXXXX";
    File output(::mkstemp(temporary.data()));
    try {
        const std::string bytes = std::to_string(next + 1) + "\n";
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = ::write(output.fd, bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR)
                continue;
            syscall_ok(count > 0, "market-data session: write");
            offset += static_cast<std::size_t>(count);
        }
        syscall_ok(::fsync(output.fd) == 0, "market-data session: fsync state");
        syscall_ok(::rename(temporary.c_str(), path.c_str()) == 0, "market-data session: rename");
        syscall_ok(::fsync(directory.fd) == 0, "market-data session: fsync directory");
    } catch (...) {
        ::unlink(temporary.c_str());
        throw;
    }
    id_ = next;
    lock_ = lock.fd;
    lock.fd = -1;
}
FeedSession::~FeedSession() {
    if (lock_ >= 0)
        ::close(lock_);
}
} // namespace hft::md
