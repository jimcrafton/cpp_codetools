// A debugger's input and output (dbg::DapSession's pipe): one that runs on the host, and one that runs here.
#pragma once

#include "remote/process.h"

#include <build/process.h>
#include <dbg/dappipe.h>

#include <cstddef>
#include <memory>
#include <string>

namespace remote {

class AgentPipe : public dbg::DapPipe {
public:
    static constexpr std::size_t kMaxErrorText = 2048;   // of what it said before it ended

    // program: its arguments, folder and environment; the line limits aren't used.
    AgentPipe(std::shared_ptr<Agent> agent, HostProcessOptions program);
    ~AgentPipe() override;
    bool start(Events events, std::string& error) override;
    bool write(const std::string& data) override;
    void close() override;   // doesn't wait for the host

private:
    struct State;
    std::shared_ptr<Agent> agent_;
    HostProcessOptions program_;
    std::shared_ptr<State> state_;
};

class LocalPipe : public dbg::DapPipe {
public:
    explicit LocalPipe(build::ProcessOptions program);   // its input and output are set here
    ~LocalPipe() override;
    bool start(Events events, std::string& error) override;
    bool write(const std::string& data) override;
    void close() override;

private:
    build::ProcessOptions program_;
    std::string errors_;   // the process's thread
    build::Process process_;
};

} // namespace remote
