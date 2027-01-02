#include "dbg/switchsession.h"

#include <stdexcept>
#include <utility>

namespace dbg {

namespace {

constexpr const char* kBusy = "a target is already being debugged";

void add(IDebugSession& to, const BreakpointInfo& from) {
    BreakpointSpec spec;
    spec.file = from.requested.file;
    spec.line = from.requested.line;
    spec.condition = from.condition;
    spec.hitCount = from.hitCount;
    std::uint32_t id = 0;
    if (to.addBreakpoint(spec, &id).ok && !from.enabled) {
        to.setBreakpointEnabled(id, false);
    }
}

} // namespace

SwitchSession::SwitchSession(std::unique_ptr<IDebugSession> home) : home_(std::move(home)) {
    if (home_ == nullptr) {
        throw std::runtime_error("SwitchSession::SwitchSession: no session");
    }
    current_.session = home_;
}

SwitchSession::~SwitchSession() = default;

SwitchSession::Current SwitchSession::current() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_;
}

std::size_t SwitchSession::heldBack() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return heldBack_;
}

bool SwitchSession::isHome() const {
    return current().session == home_;
}

Snapshot SwitchSession::shown(const Current& from, Snapshot snapshot) {
    snapshot.version += from.version;
    snapshot.stops += from.stops;
    return snapshot;
}

bool SwitchSession::change(std::shared_ptr<IDebugSession> to) {
    const Current from = current();
    const Snapshot last = from.session->snapshot();
    if (last.state != SessionState::Idle && last.state != SessionState::Exited) {
        return false;
    }
    if (from.session == to) {
        return true;
    }
    for (const BreakpointInfo& breakpoint : to->snapshot().breakpoints) {
        if (breakpoint.kind == BreakpointKind::Source) {
            to->removeBreakpoint(breakpoint.id);
        }
    }
    std::vector<BreakpointInfo> all;
    for (const BreakpointInfo& breakpoint : last.breakpoints) {
        if (breakpoint.kind == BreakpointKind::Source) {
            all.push_back(breakpoint);
        }
    }
    all.insert(all.end(), held_.begin(), held_.end());
    held_.clear();
    to->setExceptionPolicy(policy_);
    // The condition may be from Claude, who may not run commands there.
    const bool hold = to->expressionsRunCode();
    for (const BreakpointInfo& breakpoint : all) {
        if (hold && !breakpoint.condition.empty()) {
            held_.push_back(breakpoint);
        } else {
            add(*to, breakpoint);
        }
    }
    const Snapshot first = to->snapshot();
    const Snapshot before = shown(from, last);
    Current next;
    next.session = std::move(to);
    // Unsigned: home's own numbers may be the higher ones, and the sum is right all the same.
    next.version = before.version + 1 - first.version;
    next.stops = before.stops - first.stops;
    std::lock_guard<std::mutex> lock(mutex_);
    current_ = std::move(next);   // `from` lets go of the old one after the lock
    heldBack_ = held_.size();
    return true;
}

Result SwitchSession::launchOn(std::unique_ptr<IDebugSession> other, const LaunchOptions& options) {
    if (other == nullptr) {
        throw std::runtime_error("SwitchSession::launchOn: no session");
    }
    const std::shared_ptr<IDebugSession> session = std::move(other);
    std::lock_guard<std::mutex> lock(changing_);
    return change(session) ? session->launch(options) : Result::fail(kBusy);
}

template <typename Call>
Result SwitchSession::atHome(Call call) {
    std::lock_guard<std::mutex> lock(changing_);
    return change(home_) ? call(*home_) : Result::fail(kBusy);
}

Result SwitchSession::launch(const LaunchOptions& options) {
    if (!options.host.empty()) {
        return Result::fail("the program is on " + options.host + ", not on this computer");
    }
    return atHome([&](IDebugSession& home) { return home.launch(options); });
}

Result SwitchSession::attach(std::uint32_t pid, const paths::SymbolPath& symbolPath) {
    return atHome([&](IDebugSession& home) { return home.attach(pid, symbolPath); });
}

Result SwitchSession::openDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath) {
    return atHome([&](IDebugSession& home) { return home.openDump(dump, symbolPath); });
}

void SwitchSession::terminate() {
    current().session->terminate();
}

Result SwitchSession::detach() {
    return current().session->detach();
}

Result SwitchSession::breakNow() {
    return current().session->breakNow();
}

void SwitchSession::setExceptionPolicy(const ExceptionPolicy& policy) {
    std::lock_guard<std::mutex> lock(changing_);
    policy_ = policy;
    current().session->setExceptionPolicy(policy);
}

Result SwitchSession::resume() {
    return current().session->resume();
}

Result SwitchSession::stepOver() {
    return current().session->stepOver();
}

Result SwitchSession::stepInto() {
    return current().session->stepInto();
}

Result SwitchSession::stepOut() {
    return current().session->stepOut();
}

Result SwitchSession::addBreakpoint(const BreakpointSpec& spec, std::uint32_t* id) {
    std::lock_guard<std::mutex> lock(changing_);
    return current().session->addBreakpoint(spec, id);
}

Result SwitchSession::addDataBreakpoint(const DataBreakpointSpec& spec, std::uint32_t* id) {
    return current().session->addDataBreakpoint(spec, id);
}

Result SwitchSession::removeBreakpoint(std::uint32_t id) {
    std::lock_guard<std::mutex> lock(changing_);
    return current().session->removeBreakpoint(id);
}

Result SwitchSession::setBreakpointEnabled(std::uint32_t id, bool enabled) {
    std::lock_guard<std::mutex> lock(changing_);
    return current().session->setBreakpointEnabled(id, enabled);
}

Snapshot SwitchSession::snapshot() const {
    const Current now = current();
    return shown(now, now.session->snapshot());
}

Snapshot SwitchSession::waitForStop(std::chrono::milliseconds timeout) {
    const Current now = current();
    return shown(now, now.session->waitForStop(timeout));
}

std::string SwitchSession::console() const {
    return current().session->console();
}

Result SwitchSession::selectThread(std::uint32_t engineId) {
    return current().session->selectThread(engineId);
}

Result SwitchSession::selectFrame(std::uint32_t index) {
    return current().session->selectFrame(index);
}

Result SwitchSession::locals(std::vector<Variable>& out) {
    return current().session->locals(out);
}

Result SwitchSession::children(const std::string& expression, std::vector<Variable>& out, std::size_t maxChildren) {
    return current().session->children(expression, out, maxChildren);
}

EvalResult SwitchSession::evaluate(const std::string& expression) {
    return current().session->evaluate(expression);
}

bool SwitchSession::expressionsRunCode() const {
    return current().session->expressionsRunCode();
}

Result SwitchSession::readMemory(std::uint64_t address, std::size_t length, std::vector<std::uint8_t>& out) {
    return current().session->readMemory(address, length, out);
}

Result SwitchSession::registers(std::vector<RegisterValue>& out) {
    return current().session->registers(out);
}

Result SwitchSession::modules(std::vector<ModuleInfo>& out) {
    return current().session->modules(out);
}

Result SwitchSession::threads(std::vector<ThreadInfo>& out) {
    return current().session->threads(out);
}

Result SwitchSession::disassemble(std::uint64_t address, std::uint32_t count, std::vector<std::string>& out) {
    return current().session->disassemble(address, count, out);
}

std::string SwitchSession::execute(const std::string& command) {
    return current().session->execute(command);
}

} // namespace dbg
