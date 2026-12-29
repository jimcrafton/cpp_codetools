#include "dbg/bobruntime.h"

#include <cstddef>
#include <iterator>

namespace dbg {

std::string bobTrapText(std::int32_t reason) {
    // By bob::abi::TrapReason; the words are the first of bobTrapReasonText in bob's src/runtime/core/trap.cpp (a test compares).
    static const char* const texts[] = {
        "",
        "integer overflow",
        "division by zero",
        "conversion out of range",
        "shift amount out of range",
        "unreachable code reached",
        "value out of range",
        "no next or previous member",
        "index out of range",
        "key not found",
        "invalid UTF-8",
        "out of memory",
        "message not understood",
        "unowned reference to a destroyed object",
        "reflection mismatch",
        "invalid pointer (null or misaligned)",
        "a message re-entered a @[shareable] object",
        "waited for a task queued behind the waiting message",
        "waited for a task queued behind the waiting task on a one-thread pool",
        "copied a @[shareable] object whose field a copy would share",
        "took a lock the thread already holds",
        "waited with no other task running to wake it",
        "bound a second object to an interrupt handler",
        "called a C function that only the final program links in",
        "a message sent through perform: failed",
        "a contract failed",
        "a string passed to C contains a NUL",
        "copied an object whose class has a 'destroy'",
        "a 'do:' ran a for loop's body after the loop stopped",
        "a string doesn't fit the buffer it's written into",
        "couldn't start a thread",
        "no native thread handle",
        "a @[threadLocal] variable needs itself to be made, or is made again each time its thread releases it",
        "work for an executor that isn't running",
        "an executor was run twice at the same time",
    };
    if (reason > 0 && static_cast<std::size_t>(reason) < std::size(texts)) {
        return texts[reason];
    }
    return "trap reason " + std::to_string(reason);
}

std::string bobContractText(std::int32_t part, const std::string& message, const std::string& text) {
    const char* what = part == 0 ? "precondition failed" : part == 1 ? "postcondition failed" : "check failed";
    return std::string(what) + " in '" + message + "': " + text;
}

} // namespace dbg
