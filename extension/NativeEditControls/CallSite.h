#pragma once

#include <cstddef>
#include <string>

namespace newui::text { class PieceTree; }

namespace CodeToolsVsix
{
    // The C++ call whose arguments a caret is among, by tokens alone (signature help's "where am I"; libclang then says
    // what is called).
    struct CallSite
    {
        bool found = false;
        std::size_t open = 0;       // the offset of its (
        std::size_t argument = 0;   // where the argument at the caret starts: just after the ( or the last , before it
    };

    // The innermost call around `caret`: what is open there is a ( that follows a name, > or ) - not a { or [, and not the
    // ( of an if, for, sizeof, ... Text in comments and strings doesn't count. Looks at most kCallSiteLines back.
    CallSite enclosingCall(const std::wstring& text, std::size_t caret);
    CallSite enclosingCall(const newui::text::PieceTree& text, std::size_t caret);   // copies only those lines

    // The name around `offset`, or the file name of a C++ #include with its quotes: what a Ctrl+click there follows.
    // Length 0: neither.
    struct LinkText
    {
        std::size_t start = 0;
        std::size_t length = 0;
        bool operator==(const LinkText& other) const { return start == other.start && length == other.length; }
    };
    LinkText linkTextAt(const newui::text::PieceTree& text, std::size_t offset, bool includes);
    constexpr std::size_t kMaxLinkText = 1024;   // characters looked at each way

    constexpr std::size_t kCallSiteLines = 100;
}
