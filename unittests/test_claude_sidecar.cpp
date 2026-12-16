// claudepanel::SidecarHost against the scripted fake sidecar (fake_sidecar.cpp): the line protocol, the billing
// state kept on the IDE's side (plan §5a), and every host error condition in the plan's table.
#include <claudepanel/sidecar_host.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace claudepanel;
using namespace std::chrono_literals;

namespace {

class Events {
public:
    SidecarHost::EventHandler handler() {
        return [this](const SidecarEvent& e) {
            std::lock_guard<std::mutex> lock(mutex_);
            events_.push_back(e);
            changed_.notify_all();
        };
    }

    // The first event of this type at or after `from` (an index into all events so far); fails the test on timeout.
    SidecarEvent waitFor(const std::string& type, std::chrono::milliseconds timeout = 10s) {
        std::unique_lock<std::mutex> lock(mutex_);
        SidecarEvent found;
        const bool ok = changed_.wait_for(lock, timeout, [&] {
            for (const SidecarEvent& e : events_) {
                if (e.type == type) {
                    found = e;
                    return true;
                }
            }
            return false;
        });
        EXPECT_TRUE(ok) << "no " << type << " event; got: " << summary();
        return found;
    }

    int count(const std::string& type) const {
        std::lock_guard<std::mutex> lock(mutex_);
        int n = 0;
        for (const SidecarEvent& e : events_) {
            n += e.type == type ? 1 : 0;
        }
        return n;
    }

    std::vector<std::string> sentTypes() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string> types;
        for (const SidecarEvent& e : events_) {
            if (e.type == "host.sent") {
                const size_t at = e.line.find("\"type\":\"") + 8;
                types.push_back(e.line.substr(at, e.line.find('"', at) - at));
            }
        }
        return types;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        events_.clear();
    }

private:
    std::string summary() const {
        std::string s;
        for (const SidecarEvent& e : events_) {
            s += e.type + " ";
        }
        return s;
    }

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<SidecarEvent> events_;
};

SidecarConfig fake(const std::string& scenario) {
    SidecarConfig config;
    config.script = FAKE_SIDECAR_EXE;
    config.args = {scenario};
    config.readyTimeout = 10s;
    config.shutdownGrace = 2s;
    return config;
}

// Starts the fake and waits for ready.
void startReady(SidecarHost& host, Events& events, const std::string& scenario) {
    std::string error;
    ASSERT_TRUE(host.start(fake(scenario), error)) << error;
    events.waitFor("ready");
    ASSERT_TRUE(host.ready());
}

double num(const SidecarEvent& e, const char* key) {
    return mcp::jget(e.message->doc(), key).get<double>();
}

struct ScopedVariable {
    ScopedVariable(const char* n, const char* v) : name(n) { ::SetEnvironmentVariableA(n, v); }
    ~ScopedVariable() { ::SetEnvironmentVariableA(name, nullptr); }
    const char* name;
};

} // namespace

// ---- environment (plan §5a rule 1) ----

TEST(SidecarEnvironment, EveryCredentialVariableIsRemoved) {
    build::Environment base;
    base["PATH"] = "C:\\x";
    for (const char* name : {"ANTHROPIC_API_KEY", "anthropic_auth_token", "CLAUDE_CODE_OAUTH_TOKEN", "ANTHROPIC_BASE_URL",
                             "GOOGLE_APPLICATION_CREDENTIALS", "CLAUDE_CODE_USE_BEDROCK", "CLAUDE_CODE_USE_VERTEX",
                             "CLAUDE_CODE_USE_FOUNDRY", "AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY", "ANTHROPIC_VERTEX_PROJECT_ID",
                             "ANTHROPIC_AWS_WORKSPACE_ID", "CODETOOLS_PANEL_API_KEY_CHOSEN", "PYTHONPATH", "PYTHONHOME"}) {
        base[name] = "1";
    }
    EXPECT_EQ(credentialVariables(base).size(), 12u);
    const build::Environment env = sidecarEnvironment(base, "");
    EXPECT_TRUE(credentialVariables(env).empty());
    EXPECT_EQ(env.count("CODETOOLS_PANEL_API_KEY_CHOSEN"), 0u);
    EXPECT_EQ(env.count("PYTHONPATH"), 0u);
    EXPECT_EQ(env.at("PATH"), "C:\\x");
}

TEST(SidecarEnvironment, OnlyThePanelsOwnKeyComesBackWithTheMarker) {
    build::Environment base;
    base["ANTHROPIC_API_KEY"] = "stray";
    base["AWS_PROFILE"] = "x";
    const build::Environment env = sidecarEnvironment(base, "chosen-key");
    EXPECT_EQ(env.at("ANTHROPIC_API_KEY"), "chosen-key");
    EXPECT_EQ(env.at("CODETOOLS_PANEL_API_KEY_CHOSEN"), "1");
    EXPECT_EQ(credentialVariables(env), std::vector<std::string>{"ANTHROPIC_API_KEY"});
}

TEST(SidecarHost, TheSidecarProcessSeesNoCredentialVariables) {
    ScopedVariable key("ANTHROPIC_API_KEY", "sk-stray-test");
    ScopedVariable bedrock("CLAUDE_CODE_USE_BEDROCK", "1");
    ScopedVariable marker("CODETOOLS_PANEL_API_KEY_CHOSEN", "1");
    ScopedVariable pythonPath("PYTHONPATH", "C:\\evil");
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "env");
    const SidecarEvent env = events.waitFor("env");
    EXPECT_NE(env.line.find("\"credentials\":[]"), std::string::npos) << env.line;
    EXPECT_NE(env.line.find("\"marker\":\"\""), std::string::npos) << env.line;
    EXPECT_NE(env.line.find("\"pythonPath\":\"\""), std::string::npos) << env.line;
}

TEST(SidecarHost, WithThePanelsKeyTheSidecarGetsThatKeyAndTheMarker) {
    ScopedVariable key("ANTHROPIC_API_KEY", "sk-stray-test");
    Events events;
    SidecarHost host(events.handler());
    SidecarConfig config = fake("env");
    config.apiKey = "panel-key";
    std::string error;
    ASSERT_TRUE(host.start(config, error)) << error;
    const SidecarEvent env = events.waitFor("env");
    EXPECT_NE(env.line.find("\"apiKey\":\"panel-key\""), std::string::npos) << env.line;
    EXPECT_NE(env.line.find("\"marker\":\"1\""), std::string::npos) << env.line;
}

// ---- starting ----

TEST(SidecarHost, AMissingPythonOrScriptFailsWithThePath) {
    Events events;
    SidecarHost host(events.handler());
    SidecarConfig config = fake("normal");
    config.python = "C:\\nowhere\\python.exe";
    std::string error;
    EXPECT_FALSE(host.start(config, error));
    EXPECT_NE(error.find("C:\\nowhere\\python.exe"), std::string::npos) << error;
    config.python.clear();
    config.script = "C:\\nowhere\\claude_panel.py";
    EXPECT_FALSE(host.start(config, error));
    EXPECT_NE(error.find("claude_panel.py"), std::string::npos) << error;
    EXPECT_FALSE(host.running());
}

TEST(SidecarHost, NoReadyInTimeKillsIt) {
    Events events;
    SidecarHost host(events.handler());
    SidecarConfig config = fake("noReady");
    config.readyTimeout = 500ms;
    std::string error;
    ASSERT_TRUE(host.start(config, error)) << error;
    events.waitFor("host.readyTimeout");
    const SidecarEvent exited = events.waitFor("host.exited");
    EXPECT_FALSE(host.running());
    EXPECT_EQ(host.prompt("c1", "hi"), Refusal::NotRunning);
}

TEST(SidecarHost, AnExitBeforeReadyIsReportedWithItsStderr) {
    Events events;
    SidecarHost host(events.handler());
    std::string error;
    ASSERT_TRUE(host.start(fake("exitEarly"), error)) << error;
    const SidecarEvent exited = events.waitFor("host.exited");
    EXPECT_EQ(num(exited, "code"), 2);
    EXPECT_FALSE(mcp::jget(exited.message->doc(), "expected").get_bool());
    EXPECT_NE(exited.line.find("cannot start"), std::string::npos) << exited.line;
}

TEST(SidecarHost, StartingTwiceIsRefused) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "normal");
    std::string error;
    EXPECT_FALSE(host.start(fake("normal"), error));
    EXPECT_NE(error.find("already running"), std::string::npos);
}

// ---- a turn ----

TEST(SidecarHost, ANormalTurnRoundTripsAndEverySentLineIsLogged) {
    Events events;
    SidecarHost host(events.handler());
    EXPECT_EQ(host.prompt("c1", "early"), Refusal::NotRunning);
    startReady(host, events, "normal");
    ASSERT_EQ(host.send(Message("start").str("conversationId", "c1").str("bridge", "b").str("pipe", "p")), Refusal::None);
    events.waitFor("started");
    ASSERT_EQ(host.prompt("c1", "say \"hi\"\nplease"), Refusal::None);
    EXPECT_TRUE(host.turnRunning());
    events.waitFor("turnFinished");
    EXPECT_FALSE(host.turnRunning());
    EXPECT_EQ(events.count("delta"), 2);
    EXPECT_EQ(events.count("turnEnd"), 1);
    EXPECT_EQ(events.sentTypes(), (std::vector<std::string>{"start", "prompt"}));
    ASSERT_EQ(host.send(Message("contextRequest")), Refusal::None);
    const SidecarEvent context = events.waitFor("context");
    EXPECT_EQ(mcp::jget(mcp::jget(context.message->doc(), "usage"), "totalTokens").get<double>(), 1234);
    host.shutdown();
    const SidecarEvent exited = events.waitFor("host.exited");
    EXPECT_TRUE(mcp::jget(exited.message->doc(), "expected").get_bool());
    EXPECT_EQ(events.sentTypes().back(), "shutdown");
}

TEST(SidecarHost, PromptsAndLimitClearsCannotBypassTheirCalls) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "normal");
    EXPECT_EQ(host.send(Message("prompt").str("text", "sneaky")), Refusal::NotThroughSend);
    EXPECT_EQ(host.send(Message("limitCleared")), Refusal::NotThroughSend);
    EXPECT_TRUE(events.sentTypes().empty());
}

TEST(SidecarHost, ASecondPromptDuringATurnIsRefusedAndInterruptEndsIt) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "slowTurn");
    ASSERT_EQ(host.prompt("c1", "one"), Refusal::None);
    events.waitFor("delta");
    EXPECT_EQ(host.prompt("c1", "two"), Refusal::TurnRunning);
    ASSERT_EQ(host.send(Message("interrupt").str("conversationId", "c1")), Refusal::None);
    events.waitFor("turnFinished");
    EXPECT_FALSE(host.turnRunning());
    EXPECT_EQ(events.sentTypes(), (std::vector<std::string>{"prompt", "interrupt"}));
}

// ---- billing (plan §5a) ----

TEST(SidecarHost, AWarningOnlyReports) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "warn");
    ASSERT_EQ(host.prompt("c1", "go"), Refusal::None);
    events.waitFor("turnFinished");
    EXPECT_EQ(events.count("rateLimit"), 1);
    EXPECT_FALSE(host.limitReached());
    EXPECT_EQ(host.prompt("c1", "again"), Refusal::None);
}

TEST(SidecarHost, ALimitRefusesPromptsHereUntilCleared) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "limit");
    ASSERT_EQ(host.prompt("c1", "go"), Refusal::None);
    events.waitFor("limitReached");
    events.waitFor("turnFinished");
    EXPECT_TRUE(host.limitReached());
    EXPECT_EQ(host.prompt("c1", "again"), Refusal::LimitReached);
    EXPECT_EQ(events.sentTypes(), std::vector<std::string>{"prompt"});   // nothing more was written
    ASSERT_EQ(host.clearLimit(), Refusal::None);
    EXPECT_FALSE(host.limitReached());
    EXPECT_EQ(events.sentTypes().back(), "limitCleared");
    EXPECT_EQ(host.prompt("c1", "after the reset"), Refusal::None);
}

TEST(SidecarHost, ALimitOutlivesASidecarRestart) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "limit");
    ASSERT_EQ(host.prompt("c1", "go"), Refusal::None);
    events.waitFor("turnFinished");
    host.shutdown();
    events.clear();
    startReady(host, events, "normal");
    EXPECT_EQ(host.prompt("c1", "again"), Refusal::LimitReached);
}

TEST(SidecarHost, PaidUsageRefusesEverythingForTheHostsLife) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "paid");
    ASSERT_EQ(host.prompt("c1", "go"), Refusal::None);
    events.waitFor("paidUsageDetected");
    events.waitFor("turnFinished");
    EXPECT_TRUE(host.paidUsageDetected());
    EXPECT_EQ(host.prompt("c1", "again"), Refusal::PaidUsageDetected);
    EXPECT_EQ(host.clearLimit(), Refusal::PaidUsageDetected);
    host.shutdown();
    events.clear();
    startReady(host, events, "normal");   // a fresh sidecar does not clear it
    EXPECT_EQ(host.prompt("c1", "still"), Refusal::PaidUsageDetected);
    EXPECT_TRUE(events.sentTypes().empty());
}

TEST(SidecarHost, PayAsYouGoMerelyAvailableIsReportedNotStopped) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "overageOn");
    ASSERT_EQ(host.prompt("c1", "go"), Refusal::None);
    const SidecarEvent limit = events.waitFor("rateLimit");
    EXPECT_NE(limit.line.find("\"overageStatus\":\"allowed\""), std::string::npos);
    events.waitFor("turnFinished");
    EXPECT_FALSE(host.paidUsageDetected());
    EXPECT_FALSE(host.limitReached());
}

TEST(SidecarHost, ARefusedPaidOfferActsAsALimit) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "offer");
    ASSERT_EQ(host.prompt("c1", "go"), Refusal::None);
    events.waitFor("paidOfferRefused");
    events.waitFor("turnFinished");
    EXPECT_TRUE(host.limitReached());
    EXPECT_FALSE(host.paidUsageDetected());
    EXPECT_EQ(host.prompt("c1", "again"), Refusal::LimitReached);
}

// ---- failures ----

TEST(SidecarHost, ACrashMidTurnEndsTheTurnAndKeepsItsStderr) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "crashOnPrompt");
    ASSERT_EQ(host.prompt("c1", "go"), Refusal::None);
    const SidecarEvent exited = events.waitFor("host.exited");
    EXPECT_EQ(num(exited, "code"), 5);
    EXPECT_FALSE(mcp::jget(exited.message->doc(), "expected").get_bool());
    EXPECT_NE(exited.line.find("dying mid-turn"), std::string::npos) << exited.line;
    EXPECT_FALSE(host.turnRunning());
    EXPECT_FALSE(host.running());
    EXPECT_EQ(host.prompt("c1", "again"), Refusal::NotRunning);
    EXPECT_EQ(host.send(Message("interrupt")), Refusal::NotRunning);
}

TEST(SidecarHost, ACrashLoopStopsRestartsUntilAllowed) {
    Events events;
    SidecarHost host(events.handler());
    std::string error;
    for (int i = 0; i < SidecarHost::kCrashLoopExits; ++i) {
        ASSERT_TRUE(host.start(fake("exitEarly"), error)) << error;
        events.waitFor("host.exited");
        while (host.running()) {
            std::this_thread::sleep_for(10ms);
        }
        events.clear();
    }
    EXPECT_FALSE(host.restartAllowed());
    EXPECT_FALSE(host.start(fake("normal"), error));
    EXPECT_NE(error.find("not restarted until you ask"), std::string::npos) << error;
    host.allowRestart();
    EXPECT_TRUE(host.start(fake("normal"), error)) << error;
}

TEST(SidecarHost, LinesThatAreNotMessagesAreCountedAndTheSessionGoesOn) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "garbage");
    events.waitFor("afterGarbage");
    EXPECT_EQ(host.protocolErrors(), 4);
    EXPECT_EQ(events.count("host.protocolError"), 4);
    ASSERT_EQ(host.prompt("c1", "go"), Refusal::None);
    events.waitFor("turnFinished");
}

TEST(SidecarHost, AnOverlongLineIsDroppedNotBuffered) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "huge");
    events.waitFor("afterHuge", 30s);
    EXPECT_EQ(host.protocolErrors(), 1);
    const SidecarEvent dropped = events.waitFor("host.protocolError");
    EXPECT_NE(dropped.line.find("bytes was dropped"), std::string::npos) << dropped.line;
}

TEST(SidecarHost, ShutdownEndsASidecarThatIgnoresIt) {
    Events events;
    SidecarHost host(events.handler());
    startReady(host, events, "ignoreShutdown");
    const auto t0 = std::chrono::steady_clock::now();
    host.shutdown();
    EXPECT_LT(std::chrono::steady_clock::now() - t0, 10s);
    EXPECT_FALSE(host.running());
    const SidecarEvent exited = events.waitFor("host.exited");
    EXPECT_TRUE(mcp::jget(exited.message->doc(), "expected").get_bool());
    EXPECT_TRUE(host.restartAllowed());   // a shutdown is not a crash
}

TEST(SidecarHost, DestroyingTheHostEndsTheSidecar) {
    Events events;
    {
        SidecarHost host(events.handler());
        startReady(host, events, "slowTurn");
        ASSERT_EQ(host.prompt("c1", "go"), Refusal::None);
    }
    events.waitFor("host.exited");
}
