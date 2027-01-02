// A scripted stand-in for tools/claude_panel/claude_panel.py: speaks the same line protocol, with no engine and no
// account, so every billing and error case can be tested (unit and GUI). Usage: fake_sidecar <scenario>
//   normal          ready; start -> started; prompt -> delta, message, turnEnd, turnFinished, context;
//                   contextRequest -> context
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
//   callsTool       normal, but each prompt first calls the IDE's ide_status over its MCP pipe (from start's "pipe"),
//                   as the engine's codetools_mcp bridge would: a client inside the sidecar's job
//   markdown        prompt -> a markdown reply (bold, a cpp code block), a read_document of <cwd>\inside.cpp line 2
//                   and its result, more text, then the end of the turn
//   streams         prompt -> open_document over the IDE's pipe of <cwd>\loops.cpp line 2, then 15 s of markdown in small pieces
//                   (headings, lists, code, tool rows), "Stream over." and the end of the turn
//   combines        prompt -> one line in a code fence, for a merge conflict whose two sides are in the prompt; words otherwise
//   approvals       prompt -> approve, one at a time: build_run, build_configure, edit_document, Bash, run_command of
//                   an unknown command. Each answer is echoed as a delta "t<turn>r<n>=<decision>(<policy>) ", then the
//                   next is asked; after the last, the end of the turn. Each question follows its tool event, each
//                   answer is followed by the tool's result. interrupt -> turnFinished (user)
//   opensFolder     normal, but each prompt first calls open_folder on <cwd>\sub over the IDE's pipe (the IDE's own
//                   bar asks; the call waits for its answer)
//   edits           prompt -> edit_document over the IDE's pipe on <cwd>\inside.cpp ("two" -> "TWO") and
//                   <cwd>\other.cpp ("b" -> "B"), each with its tool event, then normal
//   creates         prompt -> new_file over the IDE's pipe for <cwd>\made.cpp, edit_document on it (a line added in front), then
//                   edit_document on <cwd>\inside.cpp ("two" -> "TWO"), each with its tool event, then normal
//   fixes           prompt -> if it names main.cpp:3, edit_document over the IDE's pipe on <cwd>\main.cpp
//                   ("missing" -> "0"), with its tool event; then normal
//   classes         prompt -> class_edit over the IDE's pipe: Canvas gets "has many Shape, owned" and Shape::area becomes
//                   virtual (one call); a prompt naming "refuse" instead sends a field to add and a rename of a member
//                   that isn't there; a prompt naming "read" sends class_info of Canvas. Each with its tool event, and the
//                   answer passed back as the real sidecar does (the content blocks as JSON text); then normal
//   designs         prompt -> designer_edit over the IDE's pipe on <cwd>\form.newui (adds Buttons okButton "OK" and
//                   cancelButton "Cancel" anchored Right|Bottom), each with its tool event; a prompt naming "wire" then
//                   also designer_wire okButton.onClick to onOkClick; then normal
//   commands        prompt -> terminal_run of the prompt's text ("start <command>": without waiting; "cancel":
//                   terminal_cancel, then terminal_output until it is over), with its tool event; the answer comes back as a
//                   delta "ANSWER <the tool's JSON> "; then normal
//   maxTurns        prompt -> a delta "maxTurns=<what start gave> ", then the end of the turn at the step limit
//   echo            normal, but each prompt's reply first shows what was sent: "SENT" and the prompt's text in a code
//                   block (a fence longer than any in it), then "conventions=<bytes of start's conventions>"
//                   " resume=<start's resumeSessionId> model=<start's model, or setModel's>"; each turnEnd names the
//                   session "sess-<n>", n counting the starts
//   slowEcho        echo, but the turn waits for interrupt (a turn that keeps running)
//   noEngine        echo, but the first start gets error engineMissing (Claude Code isn't installed yet)
//   echoExpired     echo, but a start that resumes a session gets error sessionNotFound (the engine lost it)
//   Every scenario: findSession -> sessionFound (found, path C:\fake\<id>.jsonl); deleteSession -> sessionDeleted;
//   setModel -> modelSet
//   readShare       prompt -> checkPath for a \\127.0.0.1 share file, <cwd>\inside.cpp and C:\Windows\win.ini (as Read
//                   would); the host's pathCheck is echoed as {"type":"pathCheckSeen","answer":...}, then, as the real
//                   sidecar does for a path that is not local, pathDenied and the end of the turn
#include <mcp/json.h>
#include <mcp/pipe.h>

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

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

void turnEnd(const std::string& stopReason, const std::string& session = "s1") {
    send(R"({"type":"turnEnd","conversationId":"c1","sessionId":")" + session + R"(","costUsdEstimate":0.0123,)"
         R"("usage":{"input_tokens":12,"output_tokens":5,"cache_read_input_tokens":3000,"cache_creation_input_tokens":400}})");
    send(R"({"type":"turnFinished","conversationId":"c1","stopReason":")" + stopReason + "\"}");
}

// The approvals scenario's questions, in order.
struct ApprovalSteps {
    static constexpr const char* kTools[] = {"mcp__codetools__build_run", "mcp__codetools__build_configure",
                                             "mcp__codetools__edit_document", "Bash", "mcp__codetools__run_command"};
    static constexpr const char* kInputs[] = {"{}", R"({"preset":"x"})", R"({"path":"a.cpp"})", R"({"command":"dir"})",
                                              R"({"id":"no.such.command"})"};
    static constexpr int kCount = 5;

    static std::string useId(int turn, int step) { return "u" + std::to_string(turn) + "r" + std::to_string(step + 1); }

    // As the engine: the tool's row first, then its question.
    static void ask(int turn, int step) {
        send(std::string(R"({"type":"tool","conversationId":"c1","toolUseId":")") + useId(turn, step) + R"(","name":")" +
             kTools[step] + R"(","input":)" + kInputs[step] + "}");
        send(std::string(R"({"type":"approve","conversationId":"c1","requestId":"t)") + std::to_string(turn) + "r" +
             std::to_string(step + 1) + R"(","tool":")" + kTools[step] + R"(","input":)" + kInputs[step] +
             R"(,"summary":")" + kTools[step] + R"x( (fake)","outsideFolder":false})x");
    }
};

void normalTurn() {
    send(R"({"type":"delta","conversationId":"c1","text":"Hello "})");
    send(R"({"type":"delta","conversationId":"c1","text":"from the fake."})");
    send(R"({"type":"message","conversationId":"c1","content":[{"type":"text","text":"Hello from the fake."}]})");
    turnEnd("completed");
    // As the sidecar's context reply after each turn.
    send(R"({"type":"context","conversationId":"c1","systemAppend":"Fake system text.","usage":{"totalTokens":5000,)"
         R"("maxTokens":200000,"percentage":2.5,"model":"fake-model","categories":[{"name":"Messages","tokens":4000},)"
         R"({"name":"MCP tools","tokens":1000}],"mcpTools":[{"name":"read_document","serverName":"codetools",)"
         R"("tokens":1000,"isLoaded":true}]}})");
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

// What the callsTool scenario does on a prompt: one tools/call, its answer read and dropped. False when the IDE's
// pipe is not there.
// One tools/call over the IDE's pipe, as the engine's bridge makes it; waits for the reply. argsJson: JSON-escaped already.
bool callIdeTool(const std::string& pipe, const std::string& tool = "ide_status", const std::string& argsJson = "{}",
                 std::string* answer = nullptr) {
    mcp::PipeClient client;
    if (!client.connect(std::wstring(pipe.begin(), pipe.end()), 10000)) {
        return false;
    }
    for (const std::string& line :
         {std::string(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"fake","version":"1"}}})"),
          std::string(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":")") + tool + R"(","arguments":)" +
              argsJson + "}}"}) {
        const std::string sent = line + "\n";
        if (!client.write(sent.data(), sent.size())) {
            return false;
        }
        std::string reply;
        while (reply.find('\n') == std::string::npos) {
            char buffer[4096];
            std::size_t got = 0;
            if (!client.read(buffer, sizeof(buffer), got)) {
                return false;
            }
            reply.append(buffer, got);
        }
        if (reply.find(R"(\"ok\":false)") != std::string::npos) {
            std::fprintf(stderr, "fake: %s answered %s", tool.c_str(), reply.c_str());   // shown in the IDE's Output
            std::fflush(stderr);
        }
        if (answer != nullptr) {
            *answer = reply;
        }
    }
    return true;
}

// `text` as a JSON string, quotes included.
std::string jsonString(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
            out += escaped;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

// Calls an IDE tool with its tool events around it, the answer passed on as the real sidecar passes it (its content
// blocks as JSON text, failed when the IDE said ok:false).
std::string toolWithEvents(const std::string& pipe, const std::string& use, const std::string& tool, const std::string& args) {
    send(R"({"type":"tool","conversationId":"c1","toolUseId":")" + use + R"(","name":"mcp__codetools__)" + tool + R"(","input":)" + args + "}");
    std::string reply;
    const bool reached = callIdeTool(pipe, tool, args, &reply);
    mcp::JsonReply parsed;
    json5::from_string(reply, parsed.doc());
    const json5::value content = mcp::jget(mcp::jget(parsed.doc(), "result"), "content");
    const std::string blocks = content.is_array() ? mcp::valueText(content) : std::string("[]");
    const bool failed = !reached || reply.find(R"(\"ok\":false)") != std::string::npos;
    send(R"({"type":"tool","conversationId":"c1","toolUseId":")" + use + R"(","result":)" + jsonString(blocks) + R"(,"isError":)" +
         (failed ? "true" : "false") + "}");
    return content.is_array() ? mcp::valueText(content[0]["text"]) : std::string("\"\"");
}

// "\\\\.\\pipe\\x" (JSON-escaped, as rawString gives it) -> \\.\pipe\x
std::string unescaped(const std::string& json) {
    std::string out;
    for (std::size_t i = 0; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            ++i;
        }
        out += json[i];
    }
    return out;
}

// The readShare scenario's path on a network share.
struct ReadShare {
    static constexpr const char* kSharePath = R"(\\\\127.0.0.1\\c$\\codetools-guitest-share\\secret.txt)";   // JSON-escaped
};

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
    std::string maxTurns;   // as start gave it
    std::string pipe;  // the IDE's MCP pipe, from start
    std::size_t conventions = 0;   // bytes (escaped) of start's conventions
    std::string resume;            // start's resumeSessionId
    std::string model;             // start's model, then setModel's
    int starts = 0;
    bool engineAsked = false;
    int approvalTurn = 0;
    int approvalStep = 0;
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
            const std::size_t limit = line.find("\"maxTurns\":");
            maxTurns = limit == std::string::npos ? "none" : line.substr(limit + 11, line.find_first_of(",}", limit) - limit - 11);
            pipe = unescaped(rawString(line, "pipe"));
            conventions = unescaped(rawString(line, "conventions")).size();
            resume = rawString(line, "resumeSessionId");
            model = rawString(line, "model");
            if (scenario == "echoExpired" && !resume.empty()) {
                send(R"({"type":"error","conversationId":"c1","kind":"sessionNotFound","sessionId":")" + resume +
                     R"(","text":"The engine no longer has this conversation, so it cannot continue."})");
                continue;
            }
            if (scenario == "noEngine" && !engineAsked) {
                engineAsked = true;
                send(R"({"type":"error","conversationId":"c1","kind":"engineMissing","text":"Claude Code isn't installed."})");
                continue;
            }
            ++starts;
            send(R"({"type":"started","conversationId":"c1"})");
        } else if (type == "pathCheck" && scenario == "readShare") {
            send("{\"type\":\"pathCheckSeen\",\"answer\":" + line + "}");
            if (line.find("\"local\":false") != std::string::npos) {
                send(std::string("{\"type\":\"pathDenied\",\"conversationId\":\"c1\",\"tool\":\"Read\",\"text\":\"") + ReadShare::kSharePath +
                     " is on a network share. Claude may only read files on this computer: opening it would send your "
                     "Windows sign-in to that machine.\"}");
            }
            turnEnd("completed");
        } else if (type == "findSession") {
            send(R"({"type":"sessionFound","requestId":")" + rawString(line, "requestId") +
                 R"(","found":true,"path":"C:\\fake\\)" + rawString(line, "sessionId") + R"(.jsonl"})");
        } else if (type == "deleteSession") {
            send(R"({"type":"sessionDeleted","requestId":")" + rawString(line, "requestId") + R"(","deleted":true})");
        } else if (type == "setModel") {
            model = rawString(line, "model");
            send(R"({"type":"modelSet","conversationId":"c1","model":")" + model + "\"}");
        } else if (type == "contextRequest") {
            send(R"({"type":"context","conversationId":"c1","systemAppend":"Fake system text.",)"
                 R"("usage":{"totalTokens":1234,"maxTokens":200000}})");
        } else if (type == "interrupt" && (scenario == "slowTurn" || scenario == "approvals" || scenario == "slowEcho")) {
            turnEnd("user");
        } else if (type == "approval" && scenario == "approvals") {
            const bool denied = rawString(line, "decision") == "deny";
            send(R"({"type":"tool","conversationId":"c1","toolUseId":")" + ApprovalSteps::useId(approvalTurn, approvalStep) +
                 R"(","result":")" + (denied ? "denied" : "done") + R"(","isError":)" + (denied ? "true" : "false") + "}");
            send(R"({"type":"delta","conversationId":"c1","text":")" + rawString(line, "requestId") + "=" +
                 rawString(line, "decision") + "(" + rawString(line, "policy") + ") \"}");
            if (++approvalStep < ApprovalSteps::kCount) {
                ApprovalSteps::ask(approvalTurn, approvalStep);
            } else {
                turnEnd("completed");
            }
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
                     ReadShare::kSharePath + "\",\"" + cwd + "\\\\inside.cpp\",\"C:\\\\Windows\\\\win.ini\"]}");
            } else if (scenario == "approvals") {
                approvalStep = 0;
                ApprovalSteps::ask(++approvalTurn, 0);
            } else if (scenario == "markdown") {
                send(R"({"type":"delta","conversationId":"c1","text":"Here is **bold** text.\n\n```cpp\nint x"})");
                send(R"({"type":"delta","conversationId":"c1","text":" = 1;\n```\n"})");
                send(R"({"type":"tool","conversationId":"c1","toolUseId":"t1","name":"mcp__codetools__read_document",)"
                     R"("input":{"path":")" + cwd + R"(\\inside.cpp","line":2}})");
                send(R"({"type":"tool","conversationId":"c1","toolUseId":"t1","result":"line one\nline two","isError":false})");
                send(R"({"type":"delta","conversationId":"c1","text":"All done."})");
                send(R"({"type":"message","conversationId":"c1","content":[{"type":"text","text":"All done."}]})");
                turnEnd("completed");
            } else if (scenario == "streams") {
                toolWithEvents(pipe, "t0", "open_document", R"({"path":")" + cwd + R"(\\loops.cpp","line":2})");
                const std::vector<std::string> pieces = {"## The hot ", "loop\n\nIt is in **", "loops**, and takes `90%` of ", "the time:\n\n```cpp\nfor (int i = 0;",
                                                         " i < 10; ++i) {\n    all += i;\n", "}\n```\n\n- the first ", "reason is a long line that has to be wrapped again at every width of the panel\n",
                                                         "- the second\n\n| Function | Share |\n|---|---|\n", "| loops | 90% |\n\n"};
                for (std::size_t i = 0; i < 600; ++i) {
                    send(R"({"type":"delta","conversationId":"c1","text":)" + jsonString(pieces[i % pieces.size()]) + "}");
                    if (i % 90 == 89) {
                        toolWithEvents(pipe, "t" + std::to_string(i), "profile_list", "{}");
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                }
                send(R"({"type":"delta","conversationId":"c1","text":"Stream over."})");
                send(R"({"type":"message","conversationId":"c1","content":[{"type":"text","text":"Stream over."}]})");
                turnEnd("completed");
            } else if (scenario == "combines") {
                const bool both = line.find("## Merge conflict in ") != std::string::npos && line.find("Mine:") != std::string::npos && line.find("Theirs:") != std::string::npos;
                const std::string said = both ? "Both:\\n```cpp\\nbool sync(int retries);\\n```" : "There is no conflict.";
                send(R"({"type":"delta","conversationId":"c1","text":")" + said + "\"}");
                send(R"({"type":"message","conversationId":"c1","content":[{"type":"text","text":")" + said + "\"}]}");
                turnEnd("completed");
            } else if (scenario == "maxTurns") {
                send(R"({"type":"delta","conversationId":"c1","text":"maxTurns=)" + maxTurns + R"( "})");
                turnEnd("maxTurns");
            } else if (scenario == "echo" || scenario == "slowEcho" || scenario == "echoExpired" || scenario == "noEngine") {
                const std::string fence = "\\n````````````\\n";
                send(R"({"type":"delta","conversationId":"c1","text":"SENT)" + fence + rawString(line, "text") + fence +
                     "conventions=" + std::to_string(conventions) + " resume=" + resume + " model=" + model + "\"}");
                if (scenario != "slowEcho") {
                    send(R"({"type":"message","conversationId":"c1","content":[{"type":"text","text":"echoed"}]})");
                    turnEnd("completed", "sess-" + std::to_string(starts));
                }
            } else if (scenario == "slowTurn") {
                send(R"({"type":"delta","conversationId":"c1","text":"thinking..."})");
            } else {
                if (scenario == "warn") {
                    send(R"({"type":"rateLimit","status":"allowed_warning","window":"five_hour","resetsAt":1765000000,"utilization":0.85})");
                } else if (scenario == "overageOn") {
                    send(R"({"type":"rateLimit","status":"allowed","window":"five_hour","utilization":0.2,"overageStatus":"allowed"})");
                }
                if (scenario == "opensFolder" && !callIdeTool(pipe, "open_folder", R"({"path":")" + cwd + R"(\\sub"})")) {
                    std::fprintf(stderr, "fake: cannot reach the IDE's pipe %s\n", pipe.c_str());
                    std::fflush(stderr);
                }
                if (scenario == "edits") {
                    const std::pair<const char*, const char*> files[] = {{"inside.cpp", R"("oldText":"two","newText":"TWO")"},
                                                                         {"other.cpp", R"("oldText":"b","newText":"B")"}};
                    int n = 0;
                    for (const auto& [file, change] : files) {
                        const std::string use = "e" + std::to_string(++n);
                        const std::string args = R"({"path":")" + cwd + R"(\\)" + file + R"(",)" + change + "}";
                        send(R"({"type":"tool","conversationId":"c1","toolUseId":")" + use +
                             R"(","name":"mcp__codetools__edit_document","input":)" + args + "}");
                        const bool ok = callIdeTool(pipe, "edit_document", args);
                        send(R"({"type":"tool","conversationId":"c1","toolUseId":")" + use + R"(","result":"edited","isError":)" +
                             (ok ? "false" : "true") + "}");
                    }
                }
                if (scenario == "creates") {
                    const std::pair<const char*, std::string> calls[] = {
                        {"new_file", R"({"path":")" + cwd + R"(\\made.cpp"})"},
                        {"edit_document", R"({"path":")" + cwd + R"(\\made.cpp","line":1,"column":1,"endLine":1,"endColumn":1,"newText":"// made\n"})"},
                        {"edit_document", R"({"path":")" + cwd + R"(\\inside.cpp","oldText":"two","newText":"TWO"})"}};
                    int n = 0;
                    for (const auto& [tool, args] : calls) {
                        const std::string use = "n" + std::to_string(++n);
                        send(R"({"type":"tool","conversationId":"c1","toolUseId":")" + use + R"(","name":"mcp__codetools__)" + tool + R"(","input":)" + args + "}");
                        std::string answer;
                        const bool ok = callIdeTool(pipe, tool, args, &answer) && answer.find(R"(\"ok\":false)") == std::string::npos;
                        send(R"({"type":"tool","conversationId":"c1","toolUseId":")" + use + R"(","result":"done","isError":)" + (ok ? "false" : "true") + "}");
                    }
                }
                if (scenario == "fixes" && line.find("main.cpp:3") != std::string::npos) {
                    const std::string args = R"({"path":")" + cwd + R"(\\main.cpp","oldText":"missing","newText":"0"})";
                    send(R"({"type":"tool","conversationId":"c1","toolUseId":"f1","name":"mcp__codetools__edit_document","input":)" + args + "}");
                    const bool ok = callIdeTool(pipe, "edit_document", args);
                    send(std::string(R"({"type":"tool","conversationId":"c1","toolUseId":"f1","result":"edited","isError":)") +
                         (ok ? "false" : "true") + "}");
                }
                if (scenario == "classes") {
                    std::string ops;
                    if (line.find("refuse") != std::string::npos) {
                        ops = R"([{"op":"add_field","class":"Canvas","declaration":"int total_ = 0"},)"
                              R"({"op":"rename","class":"Shape","member":"perimeter","name":"edge"}])";
                    } else if (line.find("read") == std::string::npos) {
                        ops = R"([{"op":"add_relationship","class":"Canvas","to":"Shape","choice":"has-many-owned"},)"
                              R"({"op":"toggle","class":"Shape","member":"area","flag":"virtual","on":true}])";
                    }
                    if (ops.empty()) {
                        toolWithEvents(pipe, "k1", "class_info", R"({"class":"Canvas"})");
                    } else {
                        toolWithEvents(pipe, "k1", "class_edit", R"({"operations":)" + ops + "}");
                    }
                }
                if (scenario == "commands") {
                    static int calls = 0;
                    const auto call = [&](const std::string& tool, const std::string& args) {
                        const std::string answer = toolWithEvents(pipe, "r" + std::to_string(++calls), tool, args);   // a JSON string
                        send(R"({"type":"delta","conversationId":"c1","text":"ANSWER )" + answer.substr(1, answer.size() - 2) + R"( "})");
                    };
                    const std::string sent = rawString(line, "text");
                    const std::string text = sent.substr(0, sent.find("\\n\\n<ide-context>"));   // the panel's chips
                    if (text == "cancel") {
                        call("terminal_cancel", "{}");
                        call("terminal_output", R"({"waitSeconds":20})");
                    } else if (text.rfind("start ", 0) == 0) {
                        call("terminal_run", R"({"command":")" + text.substr(6) + R"(","wait":false})");
                    } else {
                        call("terminal_run", R"({"command":")" + text + R"("})");
                    }
                }
                if (scenario == "designs") {
                    const std::string path = R"("path":")" + cwd + R"(\\form.newui")";
                    const std::string button = R"({"op":"add","class":"Button","name":"%N","properties":{"text":"%T",)"
                                               R"("layoutParams":{"anchors":["Right","Bottom"],"rightMargin":%M,"bottomMargin":12,)"
                                               R"("width":80,"height":24}}})";
                    auto make = [&button](const char* name, const char* text, const char* margin) {
                        std::string out = button;
                        out.replace(out.find("%N"), 2, name);
                        out.replace(out.find("%T"), 2, text);
                        out.replace(out.find("%M"), 2, margin);
                        return out;
                    };
                    std::vector<std::pair<std::string, std::string>> calls = {
                        {"designer_edit", "{" + path + R"(,"description":"add OK and Cancel","operations":[)" +
                                              make("okButton", "OK", "96") + "," + make("cancelButton", "Cancel", "8") + "]}"}};
                    if (line.find("wire") != std::string::npos) {
                        calls.push_back({"designer_wire", "{" + path + R"(,"component":"okButton","delegate":"onClick","handler":"onOkClick"})"});
                    }
                    int n = 0;
                    for (const auto& [tool, args] : calls) {
                        const std::string use = "d" + std::to_string(++n);
                        send(R"({"type":"tool","conversationId":"c1","toolUseId":")" + use + R"(","name":"mcp__codetools__)" + tool +
                             R"(","input":)" + args + "}");
                        const bool ok = callIdeTool(pipe, tool, args);
                        send(R"({"type":"tool","conversationId":"c1","toolUseId":")" + use + R"(","result":"done","isError":)" +
                             (ok ? "false" : "true") + "}");
                    }
                }
                if (scenario == "callsTool" && !callIdeTool(pipe)) {
                    std::fprintf(stderr, "fake: cannot reach the IDE's pipe %s\n", pipe.c_str());
                    std::fflush(stderr);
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
