#pragma once

// DevTools over a pipe (--remote-debugging-pipe), as Chrome speaks it to the
// program that started it: file descriptor 3 is what comes in, 4 what goes
// out, each message JSON with a zero byte after it. Only that program holds the
// other ends, so there is nobody else to keep out.

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace bro::cdp {

class Pipe {
public:
    /// Whether this process was started with the two pipes. Asked first thing,
    /// before a file it opens itself takes one of the numbers.
    static bool given();

    /// `got` for each message and `ended` once the other end is closed, both on
    /// a thread of the pipe's own. False when it was not given.
    bool open(std::function<void(std::string)> got, std::function<void()> ended);
    void send(std::string_view text);
    /// What was sent is written first, unless the other end has stopped reading.
    void close();

private:
    struct State;
    std::shared_ptr<State> state_;
};

}  // namespace bro::cdp
