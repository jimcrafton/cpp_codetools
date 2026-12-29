#include "Declarations.h"

#include <lex/bob_language.h>
#include <lex/bob_outline.h>
#include <lex/cpp_language.h>
#include <lex/cpp_lexer.h>
#include <lex/python_language.h>

#include <string_view>

namespace codetools
{
    namespace
    {
        constexpr std::size_t kLongestName = 120;   // characters

        // Runs of spaces and line ends as one space.
        std::wstring onOneLine(std::wstring_view text)
        {
            std::wstring out;
            for (const wchar_t c : text)
            {
                const bool space = c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
                if (!space)
                {
                    out += c;
                }
                else if (!out.empty() && out.back() != L' ' && out.back() != L'(')
                {
                    out += L' ';
                }
            }
            if (!out.empty() && out.back() == L' ')
            {
                out.pop_back();
            }
            if (out.size() > kLongestName)
            {
                out.resize(kLongestName - 3);
                out += L"...";
            }
            return out;
        }

        // Finds the classes and functions of a C++ text: what stands before each { outside a function's body.
        class CppScanner
        {
        public:
            explicit CppScanner(const std::wstring& text) : text_(text), lexer_(text_) {}

            std::vector<Declaration> run()
            {
                for (lex::Token token = lexer_.next(); !token.isEof(); token = lexer_.next())
                {
                    if (token.kind == lex::cpp::Directive)
                    {
                        directive(token);
                    }
                    else if (token.cls == lex::TokenClass::Newline)
                    {
                        inDirective_ = inDirective_ && spliced_;
                    }
                    else if (!inDirective_ && !lex::isTrivia(token.cls) && token.cls != lex::TokenClass::Comment)
                    {
                        take(token);
                    }
                    spliced_ = token.cls == lex::TokenClass::Whitespace && textOf(token) == L"\\";
                }
                return std::move(found_);
            }

        private:
            static constexpr std::size_t kNone = static_cast<std::size_t>(-1);
            enum class ScopeKind
            {
                Outside,   // a namespace, extern "C"
                Class,
                Body,      // a function's, and any { } in it
                Value      // the { } of an initializer: what is before it goes on after it
            };
            struct Scope
            {
                ScopeKind kind = ScopeKind::Outside;
                std::size_t declaration = kNone;
            };

            std::wstring_view textOf(const lex::Token& token) const { return std::wstring_view(text_).substr(token.offset, token.length); }
            bool is(std::size_t at, std::wstring_view what) const { return at < header_.size() && textOf(header_[at]) == what; }

            void directive(const lex::Token& token)
            {
                inDirective_ = true;
                std::wstring_view name = textOf(token);
                name.remove_prefix(name.find_first_not_of(L"# \t") == std::wstring_view::npos ? name.size() : name.find_first_not_of(L"# \t"));
                // Each branch of an #if starts in the scopes the first one did.
                if (name == L"if" || name == L"ifdef" || name == L"ifndef")
                {
                    branches_.push_back(scopes_);
                }
                else if (name.substr(0, 2) == L"el" && !branches_.empty())
                {
                    scopes_ = branches_.back();
                    header_.clear();
                }
                else if (name == L"endif" && !branches_.empty())
                {
                    branches_.pop_back();
                }
            }

            void take(const lex::Token& token)
            {
                const ScopeKind here = scopes_.empty() ? ScopeKind::Outside : scopes_.back().kind;
                if (token.kind == lex::cpp::RBrace)
                {
                    if (scopes_.empty())
                    {
                        return;
                    }
                    if (scopes_.back().declaration != kNone)
                    {
                        found_[scopes_.back().declaration].lastLine = token.line;
                    }
                    scopes_.pop_back();
                    if (here == ScopeKind::Value)
                    {
                        header_.push_back(token);
                    }
                    else
                    {
                        header_.clear();
                    }
                    return;
                }
                if (here == ScopeKind::Body || here == ScopeKind::Value)
                {
                    if (token.kind == lex::cpp::LBrace)
                    {
                        scopes_.push_back({ here });
                    }
                    return;
                }
                if (token.kind == lex::cpp::LBrace)
                {
                    open();
                }
                else if (token.kind == lex::cpp::Semicolon)
                {
                    header_.clear();
                }
                else if (textOf(token) == L":" && header_.size() == 1 && here == ScopeKind::Class)
                {
                    header_.clear();   // public:
                }
                else
                {
                    header_.push_back(token);
                }
            }

            // Just past the bracket that closes the one at `at`.
            std::size_t past(std::size_t at) const
            {
                std::size_t depth = 0;
                for (; at < header_.size(); ++at)
                {
                    const lex::TokenKind kind = header_[at].kind;
                    if (kind == lex::cpp::LParen || kind == lex::cpp::LBracket)
                    {
                        ++depth;
                    }
                    else if ((kind == lex::cpp::RParen || kind == lex::cpp::RBracket) && --depth == 0)
                    {
                        return at + 1;
                    }
                }
                return at;
            }

            // Just past the > of the < at `at`.
            std::size_t pastAngles(std::size_t at) const
            {
                std::size_t depth = 0;
                while (at < header_.size())
                {
                    if (header_[at].kind == lex::cpp::LParen)
                    {
                        at = past(at);
                        continue;
                    }
                    const std::wstring_view token = textOf(header_[at++]);
                    if (token == L"<")
                    {
                        ++depth;
                    }
                    else if (token == L">" || token == L">>")
                    {
                        const std::size_t closed = token.size();
                        if (depth <= closed)
                        {
                            return at;
                        }
                        depth -= closed;
                    }
                }
                return at;
            }

            void open()
            {
                std::size_t depth = 0;
                for (const lex::Token& token : header_)
                {
                    depth += token.kind == lex::cpp::LParen ? 1 : 0;
                    depth -= token.kind == lex::cpp::RParen && depth > 0 ? 1 : 0;
                }
                std::size_t type = kNone;
                std::size_t parameters = kNone;
                bool outside = false;
                bool value = depth > 0;
                for (std::size_t at = 0; at < header_.size() && !value && parameters == kNone;)
                {
                    const std::wstring_view token = textOf(header_[at]);
                    if (token == L"template" && is(at + 1, L"<"))
                    {
                        at = pastAngles(at + 1);
                    }
                    else if (token == L"operator")
                    {
                        // Its own signs, up to the parameters: "operator()(".
                        at += is(at + 1, L"(") ? 3 : 1;
                        while (at < header_.size() && header_[at].kind != lex::cpp::LParen)
                        {
                            ++at;
                        }
                        parameters = at < header_.size() ? at : kNone;
                    }
                    else if (header_[at].kind == lex::cpp::LBracket)
                    {
                        at = past(at);
                    }
                    else if (header_[at].kind == lex::cpp::LParen)
                    {
                        const std::wstring_view before = at > 0 ? textOf(header_[at - 1]) : std::wstring_view();
                        const bool attribute = before == L"__declspec" || before == L"__attribute__" || before == L"alignas" || before == L"decltype" ||
                                               before == L"explicit" || before == L"requires";
                        if (attribute || at == 0)
                        {
                            at = past(at);
                        }
                        else
                        {
                            parameters = at;
                        }
                    }
                    else
                    {
                        outside = outside || token == L"namespace" || (token == L"extern" && at + 2 == header_.size());
                        value = token == L"=" || token == L"return";
                        if (type == kNone && (token == L"class" || token == L"struct" || token == L"union" || token == L"enum"))
                        {
                            type = at;
                        }
                        ++at;
                    }
                }
                if (outside)
                {
                    push(ScopeKind::Outside);
                }
                else if (value || (parameters == kNone && type == kNone))
                {
                    scopes_.push_back({ ScopeKind::Value });
                }
                else if (parameters != kNone)
                {
                    openFunction(parameters);
                }
                else
                {
                    openClass(type);
                }
            }

            void openFunction(std::size_t parameters)
            {
                const std::size_t end = past(parameters);
                // A brace after a member's name in the list of a constructor is that member's.
                bool list = false;
                for (std::size_t at = end; at < header_.size(); ++at)
                {
                    list = list || is(at, L":");
                }
                const lex::Token& last = header_.back();
                if (list && (last.kind == lex::cpp::Identifier || textOf(last) == L">"))
                {
                    scopes_.push_back({ ScopeKind::Value });
                    return;
                }
                std::size_t from = nameStart(parameters);
                std::wstring name = onOneLine(std::wstring_view(text_).substr(header_[from].offset, header_[end - 1].end() - header_[from].offset));
                bool member = false;
                for (std::size_t at = from; at < parameters; ++at)
                {
                    member = member || is(at, L"::");
                }
                if (!scopes_.empty() && scopes_.back().kind == ScopeKind::Class)
                {
                    member = true;
                    const std::size_t owner = scopes_.back().declaration;
                    name = owner != kNone && !found_[owner].name.empty() ? found_[owner].name + L"::" + name : name;
                }
                name += is(end, L"const") ? L" const" : L"";
                push(ScopeKind::Body, member ? "method" : "function", std::move(name));
            }

            // The first token of the name before `parameters`: "Box<T>::~Box", "operator ==".
            std::size_t nameStart(std::size_t parameters) const
            {
                std::size_t at = parameters - 1;
                for (std::size_t back = parameters; back-- > 0;)
                {
                    if (is(back, L"operator"))
                    {
                        at = back;
                        break;
                    }
                }
                while (at > 0)
                {
                    if (is(at - 1, L"~"))
                    {
                        --at;
                    }
                    else if (is(at - 1, L"::") && at > 1)
                    {
                        at -= 2;
                        std::size_t depth = 0;
                        while (true)   // Box<T>
                        {
                            depth += is(at, L">") ? 1 : is(at, L">>") ? 2 : 0;
                            depth -= is(at, L"<") && depth > 0 ? 1 : 0;
                            if (depth == 0 && !is(at, L"<"))
                            {
                                break;
                            }
                            if (at == 0)
                            {
                                break;
                            }
                            --at;
                        }
                    }
                    else
                    {
                        break;
                    }
                }
                return at;
            }

            void openClass(std::size_t type)
            {
                std::string kind = is(type, L"enum") ? "enum" : is(type, L"class") ? "class" : is(type, L"union") ? "union" : "struct";
                std::wstring name;
                for (std::size_t at = type + 1; at < header_.size() && !is(at, L":"); ++at)
                {
                    if (header_[at].kind == lex::cpp::LParen || header_[at].kind == lex::cpp::LBracket)
                    {
                        at = past(at) - 1;
                    }
                    else if (is(at, L"<"))
                    {
                        at = pastAngles(at) - 1;
                    }
                    else if (header_[at].kind == lex::cpp::Identifier)
                    {
                        name = textOf(header_[at]);   // the last: a macro may be before it
                    }
                }
                if (!name.empty() && !scopes_.empty() && scopes_.back().kind == ScopeKind::Class && scopes_.back().declaration != kNone)
                {
                    name = found_[scopes_.back().declaration].name + L"::" + name;
                }
                push(ScopeKind::Class, std::move(kind), std::move(name));
            }

            void push(ScopeKind kind, std::string word = {}, std::wstring name = {})
            {
                scopes_.push_back({ kind, name.empty() ? kNone : found_.size() });
                if (!name.empty())
                {
                    const std::size_t line = header_.front().line;
                    found_.push_back({ std::move(word), std::move(name), line, line });
                }
                header_.clear();
            }

            const std::wstring& text_;
            lex::CppLexer lexer_;
            std::vector<lex::Token> header_;   // since the last ; { or }
            std::vector<Scope> scopes_;
            std::vector<std::vector<Scope>> branches_;   // the scopes at each open #if
            std::vector<Declaration> found_;
            bool inDirective_ = false;
            bool spliced_ = false;
        };

        void addBob(const std::vector<lex::bob::OutlineItem>& items, const std::wstring& owner, std::vector<Declaration>& out)
        {
            using Kind = lex::bob::OutlineKind;
            for (const lex::bob::OutlineItem& item : items)
            {
                const bool type = item.kind == Kind::Class || item.kind == Kind::Protocol || item.kind == Kind::Record || item.kind == Kind::Enum || item.kind == Kind::Extends;
                if (type || item.kind == Kind::Message)
                {
                    out.push_back({ lex::bob::outlineKindName(item.kind), onOneLine(owner.empty() || type ? item.name : owner + L" " + item.name), item.line, item.endLine });
                }
                addBob(item.children, type ? item.name : owner, out);
            }
        }

        std::vector<Declaration> pythonIn(const std::wstring& text)
        {
            std::vector<Declaration> found;
            struct Open
            {
                std::size_t indent = 0;
                std::size_t declaration = 0;
            };
            std::vector<Open> open;
            std::size_t line = 0;
            std::size_t last = 0;   // the last line with something on it
            const std::unique_ptr<lex::LexerBase> lexer = lex::pythonLanguage().createLexer(text, lex::LexerOptions());
            const auto close = [&](std::size_t indent) {
                while (!open.empty() && open.back().indent >= indent)
                {
                    found[open.back().declaration].lastLine = last;
                    open.pop_back();
                }
            };
            bool first = true;            // on its line
            std::size_t brackets = 0;
            std::size_t start = 0;        // of the header being read
            bool header = false;
            std::string kind;
            std::size_t indent = 0;
            for (lex::Token token = lexer->next(); !token.isEof(); token = lexer->next())
            {
                if (token.cls == lex::TokenClass::Newline)
                {
                    first = first || brackets == 0;
                    continue;
                }
                if (lex::isTrivia(token.cls) || token.cls == lex::TokenClass::Comment)
                {
                    continue;
                }
                const std::wstring_view word = std::wstring_view(text).substr(token.offset, token.length);
                if (first)
                {
                    first = false;
                    indent = token.column;
                    line = token.line;
                    header = false;
                    close(indent);
                }
                if (brackets == 0 && !header && kind.empty() && token.line == line && (word == L"def" || word == L"class") && (token.column == indent || word == L"def"))
                {
                    kind = word == L"def" ? "def" : "class";
                    header = true;
                    start = token.end();
                }
                else if (word == L"(" || word == L"[" || word == L"{")
                {
                    ++brackets;
                }
                else if ((word == L")" || word == L"]" || word == L"}") && brackets > 0)
                {
                    --brackets;
                }
                else if (header && brackets == 0 && (word == L":" || word == L"->"))
                {
                    std::wstring name = onOneLine(std::wstring_view(text).substr(start, token.offset - start));
                    name.erase(0, name.find_first_not_of(L' ') == std::wstring::npos ? name.size() : name.find_first_not_of(L' '));
                    if (!open.empty() && found[open.back().declaration].kind == "class")
                    {
                        const std::wstring& owner = found[open.back().declaration].name;
                        name = owner.substr(0, owner.find(L'(')) + L"." + name;
                    }
                    open.push_back({ indent, found.size() });
                    found.push_back({ kind, std::move(name), line, line });
                    header = false;
                    kind.clear();
                }
                last = token.endLine;
            }
            close(0);
            return found;
        }
    }

    std::vector<Declaration> declarationsIn(const std::wstring& text, const lex::Language* language)
    {
        if (language == &lex::cppLanguage())
        {
            return CppScanner(text).run();
        }
        if (language == &lex::pythonLanguage())
        {
            return pythonIn(text);
        }
        std::vector<Declaration> found;
        if (language == &lex::bobLanguage())
        {
            addBob(lex::bob::outline(text), {}, found);
        }
        return found;
    }

    const Declaration* declarationAt(const std::vector<Declaration>& declarations, std::size_t line)
    {
        const Declaration* inner = nullptr;
        for (const Declaration& one : declarations)
        {
            if (one.firstLine <= line && line <= one.lastLine && (inner == nullptr || one.lastLine - one.firstLine <= inner->lastLine - inner->firstLine))
            {
                inner = &one;
            }
        }
        return inner;
    }
}
