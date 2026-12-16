// A scripted stand-in for tools/claude_panel/claude_panel.py: speaks the same line protocol, with no engine and no
// account, so every billing and error case can be tested (unit and GUI). Usage: fake_sidecar <scenario>
//   normal          ready; start -> started; prompt -> delta, message, turnEnd, turnFinished; contextRequest -> context
//   env             ready, then {"type":"env","credentials":[...],"marker":...,"pythonPath":...}
//   noReady         never says ready
//   exitEarly       writes to stderr and exits 2 before ready
//   crashOnPrompt   ready; a prompt -> stderr line, exit 5
//   garbage         ready, then lines that are not protocol messages, then {"type":"afterGarbage"}
//   huge            ready, then one 17 MB line, then {"type":"afterHuge"}
//   warn            normal, but each prompt first reports 85% of the five-hour limit
//   limit           prompt -> rateLimit rejected, limitReached, turnFinished (limit)
//   paid            prompt -> rateLimit overage, paidUsageDetected, turnFinished (paid)
//   overageOn       normal, but each prompt reports overage_status allowed (pay-as-you-go available)
//   offer           prompt -> paidOfferRefused, turnFinished (paidOffer)
//   slowTurn        prompt -> delta, then waits for interrupt -> turnFinished (user)
//   ignoreShutdown  ready; ignores shutdown and the end of its input
//   readShare       prompt -> checkPath for a \\127.0.0.1 share file, <cwd>\inside.cpp and C:\Windows\win.ini (as Read
//                   would); the host's pathCheck is echoed as {"type":"pathCheckSeen","answer":...}, then, as the real
//                   sidecar does for a path that is not local, pathDenied and the end of the turn
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

namespace {

void send(const std::string& line) {
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

void sleepForever() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::hours(1));
    }
}

std::string typeOf(const std::string& line) {
    const std::string key = "\"type\":\"";
    const size_t at = line.find(key);
    if (at == std::string::npos) {
        return {};
    }
    const size_t start = at + key.size();
    return line.substr(start, line.find('"', start) - start);
}

std::string envValue(const char* name) {
    char buffer[4096];
    const DWORD n = ::GetEnvironmentVariableA(name, buffer, sizeof(buffer));
    return n > 0 && n < sizeof(buffer) ? std::string(buffer, n) : std::string();
}

void reportEnvironment() {
    std::string names;
    for (const char* name : {"ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN", "CLAUDE_CODE_OAUTH_TOKEN", "ANTHROPIC_BASE_URL",
                             "GOOGLE_APPLICATION_CREDENTIALS", "CLAUDE_CODE_USE_BEDROCK", "CLAUDE_CODE_USE_VERTEX",
                             "AWS_ACCESS_KEY_ID", "AWS_PROFILE", "ANTHROPIC_VERTEX_PROJECT_ID"}) {
        if (!envValue(name).empty()) {
            names += std::string(names.empty() ? "" : ",") + "\"" + name + "\"";
        }
    }
    send("{\"type\":\"env\",\"credentials\":[" + names + "],\"marker\":\"" + envValue("CODETOOLS_PANEL_API_KEY_CHOSEN") +
         "\",\"apiKey\":\"" + envValue("ANTHROPIC_API_KEY") + "\",\"pythonPath\":\"" + envValue("PYTHONPATH") + "\"}");
}

void turnEnd(const std::string& stopReason) {
    send(R"({"type":"turnEnd","conversationId":"c1","sessionId":"s1","costUsdEstimate":0.0123,)"
         R"("usage":{"input_tokens":12,"output_tokens":5,"cache_read_input_tokens":3000,"cache_creation_input_tokens":400}})");
    send(R"({"type":"turnFinished","conversationId":"c1","stopReason":")" + stopReason + "\"}");
}

void normalTurn() {
    send(R"({"type":"delta","conversationId":"c1","text":"Hello "})");
    send(R"({"type":"delta","conversationId":"c1","text":"from the fake."})");
    send(R"({"type":"message","conversationId":"c1","content":[{"type":"text","text":"Hello from the fake."}]})");
    turnEnd("completed");
}

// The JSON-escaped value of "key":"..." in line, as written (escapes kept), or empty.
std::string rawString(const std::string& line, const std::string& key) {
    const std::string marker = "\"" + key + "\":\"";
    const size_t at = line.find(marker);
    if (at == std::string::npos) {
        return {};
    }
    size_t end = at + marker.size();
    while (end < line.size() && line[end] != '"') {
        end += line[end] == '\\' ? 2 : 1;
    }
    return line.substr(at + marker.size(), end - at - marker.size());
}

const char* const kSharePath = R"(\\\\127.0.0.1\\c$\\codetools-guitest-share\\secret.txt)";   // JSON-escaped

} // namespace

int main(int argc, char** argv) {
    const std::string scenario = argc > 1 ? argv[1] : "normal";
    std::ios::sync_with_stdio(false);
    if (scenario == "noReady") {
        sleepForever();
    }
    if (scenario == "exitEarly") {
        std::fprintf(stderr, "fake: cannot start\n");
        return 2;
    }
    send(R"({"type":"ready","protocol":1,"sdkVersion":"fake"})");
    if (scenario == "env") {
        reportEnvironment();
    } else if (scenario == "garbage") {
        send("not json at all");
        send("[1,2,3]");
        send(R"({"no":"type"})");
        send(R"({"type":42})");
        send(R"({"type":"afterGarbage"})");
    } else if (scenario == "huge") {
        send(std::string(17u << 20, 'x'));
        send(R"({"type":"afterHuge"})");
    }

    std::string line;
    std::string cwd;   // JSON-escaped, from start
    while (std::getline(std::cin, line)) {
        const std::string type = typeOf(line);
        if (type == "shutdown") {
            if (scenario == "ignoreShutdown") {
                continue;
            }
            return 0;
        }
        if (type == "start") {
            cwd = rawString(line, "cwd");
            send(R"({"type":"started","conversationId":"c1"})");
        } else if (type == "pathCheck" && scenario == "readShare") {
            send("{\"type\":\"pathCheckSeen\",\"answer\":" + line + "}");
            if (line.find("\"local\":false") != std::string::npos) {
                send(std::string("{\"type\":\"pathDenied\",\"conversationId\":\"c1\",\"tool\":\"Read\",\"text\":\"") + kSharePath +
                     " is on a network share. Claude may only read files on this computer: opening it would send your "
                     "Windows sign-in to that machine.\"}");
            }
            turnEnd("completed");
        } else if (type == "contextRequest") {
            send(R"({"type":"context","conversationId":"c1","usage":{"totalTokens":1234,"maxTokens":200000}})");
        } else if (type == "interrupt" && scenario == "slowTurn") {
            turnEnd("user");
        } else if (type == "prompt") {
            // As the engine's init message at each turn's start.
            send(R"({"type":"account","conversationId":"c1","auth":"login","apiKeySource":"none"})");
            if (scenario == "crashOnPrompt") {
                std::fprintf(stderr, "fake: dying mid-turn\n");
                std::fflush(stderr);
                std::_Exit(5);
            } else if (scenario == "limit") {
                send(R"({"type":"rateLimit","status":"rejected","window":"five_hour","resetsAt":1765000000,"utilization":1.0})");
                send(R"({"type":"limitReached","conversationId":"c1","window":"five_hour","resetsAt":1765000000,"raw":{"status":"rejected"}})");
                turnEnd("limit");
            } else if (scenario == "paid") {
                send(R"({"type":"rateLimit","status":"allowed","window":"overage","overageStatus":"allowed"})");
                send(R"({"type":"paidUsageDetected","conversationId":"c1","why":"the engine reported pay-as-you-go usage","raw":{"rate_limit_type":"overage"}})");
                turnEnd("paid");
            } else if (scenario == "offer") {
                send(R"({"type":"paidOfferRefused","conversationId":"c1","raw":{"subtype":"notification"}})");
                turnEnd("paidOffer");
            } else if (scenario == "readShare") {
                send(R"({"type":"tool","conversationId":"c1","toolUseId":"t1","name":"Read"})");
                send(std::string("{\"type\":\"checkPath\",\"conversationId\":\"c1\",\"requestId\":\"r1\",\"paths\":[\"") +
                     kSharePath + "\",\"" + cwd + "\\\\inside.cpp\",\"C:\\\\Windows\\\\win.ini\"]}");
            } else if (scenario == "slowTurn") {
                send(R"({"type":"delta","conversationId":"c1","text":"thinking..."})");
            } else {
                if (scenario == "warn") {
                    send(R"({"type":"rateLimit","status":"allowed_warning","window":"five_hour","resetsAt":1765000000,"utilization":0.85})");
                } else if (scenario == "overageOn") {
                    send(R"({"type":"rateLimit","status":"allowed","window":"five_hour","utilization":0.2,"overageStatus":"allowed"})");
                }
                normalTurn();
            }
        }
    }
    if (scenario == "ignoreShutdown") {
        sleepForever();
    }
    return 0;
}
