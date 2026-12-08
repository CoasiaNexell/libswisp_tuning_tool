// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#include "proc.hpp"

#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace gui {

Proc::~Proc() {
    if (in_fd_ >= 0) { ::close(in_fd_); in_fd_ = -1; }   // a child reading stdin ends on EOF
    if (running_) terminate();
    wait();
}

bool Proc::write(const std::string& s) {
    if (in_fd_ < 0) return false;
    size_t off = 0;
    while (off < s.size()) {
        const ssize_t n = ::write(in_fd_, s.data() + off, s.size() - off);
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

bool Proc::start(const std::vector<std::string>& argv, const std::string& cwd, LineFn on_line, ExitFn on_exit,
                 bool with_stdin) {
    wait();
    if (in_fd_ >= 0) { ::close(in_fd_); in_fd_ = -1; }
    int p[2], q[2] = {-1, -1};
    if (pipe2(p, O_CLOEXEC) != 0) return false;
    if (with_stdin && pipe2(q, O_CLOEXEC) != 0) { ::close(p[0]); ::close(p[1]); return false; }
    const pid_t pid = fork();
    if (pid < 0) {
        ::close(p[0]); ::close(p[1]);
        if (q[0] >= 0) { ::close(q[0]); ::close(q[1]); }
        return false;
    }
    if (pid == 0) {
        dup2(p[1], 1);
        dup2(p[1], 2);
        if (with_stdin) {
            dup2(q[0], 0);
        } else {
            const int devnull = open("/dev/null", O_RDONLY);
            if (devnull >= 0) dup2(devnull, 0);
        }
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) _exit(127);
        // Own process group: SIGTERM reaches the sweep's parent only, which
        // stops its workers itself.
        setpgid(0, 0);
        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    ::close(p[1]);
    if (with_stdin) {
        ::close(q[0]);
        in_fd_ = q[1];
        signal(SIGPIPE, SIG_IGN);   // a write after the child is gone fails instead of killing the GUI
    }
    pid_ = pid;
    fd_ = p[0];
    running_ = true;
    reader_ = std::thread([this, on_line, on_exit] {
        std::string buf, all;
        char chunk[4096];
        for (;;) {
            const ssize_t n = ::read(fd_, chunk, sizeof chunk);
            if (n <= 0) break;
            buf.append(chunk, static_cast<size_t>(n));
            size_t nl;
            while ((nl = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                all += line + "\n";
                if (on_line) on_line(line);
            }
        }
        if (!buf.empty()) {
            all += buf;
            if (on_line) on_line(buf);
        }
        ::close(fd_);
        fd_ = -1;
        int status = 0;
        waitpid(pid_, &status, 0);
        const int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        running_ = false;
        if (on_exit) on_exit(code, all);
    });
    return true;
}

void Proc::terminate() {
    if (running_ && pid_ > 0) ::kill(pid_, SIGTERM);
}

void Proc::kill() {
    if (running_ && pid_ > 0) ::kill(-pid_, SIGKILL);
}

void Proc::wait() {
    if (reader_.joinable()) reader_.join();
}

} // namespace gui
