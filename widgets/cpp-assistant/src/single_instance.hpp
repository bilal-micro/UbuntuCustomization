#pragma once
// Kernel-managed single-instance lock (no stale locks after SIGKILL / power loss).
//
// Usage:
//   SingleInstanceLock lock("theme-companion");
//   if (!lock.acquired()) return 0;   // another instance already owns the lock

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

class SingleInstanceLock {
public:
    explicit SingleInstanceLock(const std::string& name) {
        const char* runtime = std::getenv("XDG_RUNTIME_DIR");
        std::string dir = (runtime && *runtime) ? runtime : "/tmp";
        path_ = dir + "/" + name + ".lock";

        fd_ = ::open(path_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd_ < 0) {
            // Fail-open: never block the app just because the lock file is unusable.
            acquired_ = true;
            return;
        }

        if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            acquired_ = false;
            char buf[32] = {0};
            ssize_t n = ::pread(fd_, buf, sizeof(buf) - 1, 0);
            if (n > 0) {
                std::string pid(buf, static_cast<std::size_t>(n));
                while (!pid.empty() && (pid.back() == '\n' || pid.back() == '\r' ||
                                        pid.back() == ' ' || pid.back() == '\t')) {
                    pid.pop_back();
                }
                pid_ = pid;
            }
            ::close(fd_);
            fd_ = -1;
            return;
        }

        acquired_ = true;
        if (::ftruncate(fd_, 0) == 0) {
            std::string pid = std::to_string(::getpid()) + "\n";
            ssize_t written = ::pwrite(fd_, pid.c_str(), pid.size(), 0);
            (void)written;
        }
    }

    ~SingleInstanceLock() {
        if (fd_ >= 0) {
            ::flock(fd_, LOCK_UN);
            ::close(fd_);
            fd_ = -1;
        }
    }

    SingleInstanceLock(const SingleInstanceLock&) = delete;
    SingleInstanceLock& operator=(const SingleInstanceLock&) = delete;

    bool acquired() const { return acquired_; }
    const std::string& running_pid() const { return pid_; }
    const std::string& path() const { return path_; }

private:
    int fd_ = -1;
    bool acquired_ = false;
    std::string path_;
    std::string pid_;
};
