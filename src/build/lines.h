// What a program writes to one pipe, cut into lines for ProcessOptions' handlers. Both versions of build::Process use it.
#pragma once

#include "build/process.h"
#include "text.h"

#include <string>

namespace build {

struct LineReader {
    LineHandler* handler = nullptr;
    const ProcessOptions* options = nullptr;
    std::string pending;      // a line without its end yet
    bool skipping = false;    // inside a line over options->maxLineBytes
    std::size_t dropped = 0;

    void oversize() {
        if (options->oversizeLine) {
            options->oversizeLine(dropped);
        }
        skipping = false;
        dropped = 0;
    }

    void add(const char* data, std::size_t size) {
        pending.append(data, size);
        deliver(false);
    }

    // all: the pipe has ended, and so has the last line.
    void deliver(bool all) {
        std::size_t start = 0;
        for (std::size_t nl = pending.find('\n'); nl != std::string::npos; nl = pending.find('\n', start)) {
            if (skipping) {
                dropped += nl - start;
                oversize();
            } else if (options->maxLineBytes > 0 && nl - start > options->maxLineBytes) {
                dropped = nl - start;
                oversize();
            } else {
                std::string line = pending.substr(start, nl - start);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (*handler) {
                    (*handler)(text::toUtf8(line));
                }
            }
            start = nl + 1;
        }
        pending.erase(0, start);
        if (options->maxLineBytes > 0 && pending.size() > options->maxLineBytes) {
            skipping = true;   // don't buffer the rest of it
            dropped += pending.size();
            pending.clear();
        }
        if (all) {
            if (skipping) {
                dropped += pending.size();
                oversize();
            } else if (!pending.empty() && *handler) {
                (*handler)(text::toUtf8(pending));
            }
            pending.clear();
        }
    }
};

} // namespace build
