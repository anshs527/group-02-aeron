#pragma once
#include "hft/service_counters.hpp"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

namespace hft::metrics {
// A private tmpfs directory per deployment, one persistent inode per role.
// Reserve space and fault in the page before entering any measured loop.
class Writer {
  public:
    explicit Writer(const char* filename) {
        const char* directory = std::getenv("HFT_METRICS_DIR");
        if (!directory)
            return;
        const int dir = open(directory, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        if (dir < 0)
            return;
        initialize(dir, filename);
        close(dir);
        if (!page_ && fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        fd_ = openat(dir, filename, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
        close(dir);
        struct stat info {};
        struct statfs fs {};
        if (fd_ < 0 || fstat(fd_, &info) || !S_ISREG(info.st_mode) || fstatfs(fd_, &fs) ||
            fs.f_type != TMPFS_MAGIC || flock(fd_, LOCK_EX | LOCK_NB) ||
            (info.st_size != 0 && info.st_size != sizeof(Page)) ||
            posix_fallocate(fd_, 0, sizeof(Page)))
            return;
        void* page = mmap(nullptr, sizeof(Page), PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (page != MAP_FAILED) {
            counters = static_cast<Word*>(page);
            add(starts);
        }
    }
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    ~Writer() {
        if (page_) {
            counters = nullptr;
            munmap(page_, sizeof(Page));
        }
        if (counters)
            munmap(counters, sizeof(Page));
        counters = nullptr;
        if (fd_ >= 0)
            close(fd_);
    }

  private:
    void initialize(int dir, const char* filename) {
        struct statfs fs {};
        if (fstatfs(dir, &fs) || fs.f_type != TMPFS_MAGIC || counters)
            return;

        fd_ = openat(dir, filename, O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        const bool creating = fd_ < 0 && errno == ENOENT;
        if (creating)
            fd_ = openat(dir, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
        struct stat info {};
        if (fd_ < 0 || fstat(fd_, &info) || !S_ISREG(info.st_mode) ||
            flock(fd_, LOCK_EX | LOCK_NB) ||
            (creating ? posix_fallocate(fd_, 0, sizeof(Page)) != 0 : info.st_size != sizeof(Page)))
            return;

        void* page = mmap(nullptr, sizeof(Page), PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (page == MAP_FAILED)
            return;
        auto* words = static_cast<Word*>(page);
        std::atomic_ref<Word> launches(words[starts]);
        launches.store(launches.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        if (creating) {
            // Link the locked, initialized inode without replacing a competing writer.
            // /proc/self/fd also permits unprivileged callers to publish O_TMPFILE.
            char source[64];
            std::snprintf(source, sizeof(source), "/proc/self/fd/%d", fd_);
            if (linkat(AT_FDCWD, source, dir, filename, AT_SYMLINK_FOLLOW)) {
                munmap(page, sizeof(Page));
                return;
            }
        }
        page_ = words;
        counters = words;
    }
    Word* page_ = nullptr;
    int fd_ = -1;
};
} // namespace hft::metrics
