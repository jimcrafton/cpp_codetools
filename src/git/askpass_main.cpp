// codetools_askpass: what git and ssh start when they need a user name, a password or a yes (GIT_ASKPASS, SSH_ASKPASS). Hands the
// prompt to the codetools that started git, over a pipe made for that one command, and prints what the user typed there.
// Prints nothing else, and keeps nothing.
#include <mcp/json.h>
#include <mcp/pipe.h>

#include <windows.h>

#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <io.h>
#include <string>

namespace {

constexpr int kConnectMs = 5000;

}  // namespace

int wmain(int argc, wchar_t** argv) {
    wchar_t name[256] = L"";
    const DWORD length = ::GetEnvironmentVariableW(L"CODETOOLS_ASKPASS_PIPE", name, 256);
    if (length == 0 || length >= 256) {
        std::fprintf(stderr, "codetools_askpass: started by codetools only\n");
        return 1;
    }
    mcp::PipeClient pipe;
    mcp::PipeClient::ConnectOptions options;
    options.serverImageName = L"codetools.exe";
    if (!pipe.connect(name, kConnectMs, options)) {
        std::fprintf(stderr, "codetools_askpass: codetools doesn't answer %s\n", pipe.error().c_str());
        return 1;
    }
    const std::string ask = "{\"prompt\":" + mcp::jsonQuote(argc > 1 ? std::filesystem::path(argv[1]).u8string() : std::string()) + "}\n";
    if (!pipe.write(ask.data(), ask.size())) {
        return 1;
    }
    std::string answer;
    char buffer[1024];
    std::size_t got = 0;
    while (answer.find('\n') == std::string::npos && pipe.read(buffer, sizeof(buffer), got)) {
        answer.append(buffer, got);
    }
    json5::document doc;
    if (json5::from_string(answer, doc) || !doc.is_object() || !mcp::jget(doc, "answer").is_string()) {
        return 1;   // cancelled: git stops asking
    }
    const std::string text = mcp::jget(doc, "answer").get_c_str("");
    ::_setmode(::_fileno(stdout), _O_BINARY);
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fputc('\n', stdout);
    return 0;
}
