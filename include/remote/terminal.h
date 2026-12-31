// A terminal on the host with one program in it (docs/remote-host-plan.md, RH-4): started by us (start()), or for a debugger (dbg::ProgramTerminal).
// The other side is whoever shows it: ide/remote/HostTerminalSource.h.
#pragma once

#include "remote/process.h"

#include <dbg/programterminal.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace remote {

class HostTerminal : public dbg::ProgramTerminal {
public:
    struct Size {
        std::size_t columns = 80;
        std::size_t rows = 24;
    };
    // On a thread of its own. The first may block: then the program waits. drained: nothing more was there.
    using BytesHandler = std::function<void(std::string_view bytes, bool drained)>;
    using ExitHandler = std::function<void(int exitCode)>;   // the last call; build::Process::kKilledExitCode: it was ended, or never started

    explicit HostTerminal(std::shared_ptr<Agent> agent);
    ~HostTerminal() override;   // close()

    // Whoever shows it. Once, and before anything runs. The handlers may outlive no call of close().
    void show(Size size, BytesHandler onBytes, ExitHandler onExit);
    void type(std::string_view text);   // any bytes; doesn't wait for the host
    void resize(Size size);
    // Ends the program. No handler runs or comes after it; doesn't wait for the host. Not from a handler.
    void close();
    bool running() const;   // a program was started, or is about to be, and its end hasn't come

    // The program, without a debugger; the line limits aren't used. False, with `error`: not connected, or not the first.
    bool start(const HostProcessOptions& program, std::string& error);
    // With a debugger.
    std::uint32_t run(const Program& program, const std::function<bool()>& stopped, std::string& error) override;
    std::string open(const std::function<bool()>& stopped, std::string& error) override;
    void ended(std::optional<int> exitCode) override;

private:
    struct State;
    static constexpr std::size_t kTypedPiece = 4096;
    static constexpr std::chrono::seconds kStart{15};   // for the host to start it

    bool begin(const std::string& type, std::string fields, std::string& error);
    bool waitForStart(const std::function<bool()>& stopped, std::string& error);

    std::shared_ptr<Agent> agent_;
    std::shared_ptr<State> state_;
    std::thread shower_;
};

} // namespace remote
