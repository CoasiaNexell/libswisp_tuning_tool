// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#pragma once
// proc.hpp - a child process whose stdout+stderr come back line by line on a
// reader thread. The GUI runs the Python half (`python3 -u -m swisp_tune ...`)
// through this: no port, no server, one process per action.

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

namespace gui {

class Proc {
public:
    using LineFn = std::function<void(const std::string&)>;
    using ExitFn = std::function<void(int code, const std::string& all_output)>;

    ~Proc();
    // argv[0] is looked up in PATH; cwd "" = inherit. Callbacks run on the
    // reader thread.
    // with_stdin: keep a pipe to the child's stdin for write() (else /dev/null).
    bool start(const std::vector<std::string>& argv, const std::string& cwd, LineFn on_line, ExitFn on_exit,
               bool with_stdin = false);
    bool running() const { return running_; }
    bool write(const std::string& s);   // to the child's stdin (start(..., true))
    void terminate();   // SIGTERM
    void kill();        // SIGKILL
    void wait();

private:
    pid_t pid_ = -1;
    int fd_ = -1;
    int in_fd_ = -1;
    std::atomic<bool> running_{false};
    std::thread reader_;
};

} // namespace gui
