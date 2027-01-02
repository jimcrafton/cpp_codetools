#include "build/session.h"
#include "build/fileusers.h"

#include "build/bobproject.h"
#include "build/cmakebackend.h"

#include <algorithm>
#include <cstdio>
#include <optional>

namespace build {

namespace {

std::string seconds(double s) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f s", s);
    return buffer;
}

std::string plural(std::size_t n, const char* word) {
    return std::to_string(n) + " " + word + (n == 1 ? "" : "s");
}

} // namespace

BuildSession::BuildSession(std::filesystem::path devEnvCache) : devEnv_(std::make_shared<DevEnvironmentSource>(std::move(devEnvCache))) {}

BuildSession::~BuildSession() {
    cancel();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void BuildSession::setFolder(const std::filesystem::path& folder) {
    std::shared_ptr<Backend> current;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (folder == folder_) {
            current = backend_;
        }
    }
    if (current && !current->host().empty()) {
        current->reload();
        setFolder(folder, current);
        return;
    }
    std::shared_ptr<Backend> found = detectBackend(folder, devEnv_);
    if (current && found && current->kind() == found->kind()) {
        current->reload();   // same folder, same kind: keep its targets and read its project files again
        found = current;
    }
    const bool bobWithoutProject = !found && bob::hasSourcesWithoutProject(folder);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        bobWithoutProject_ = bobWithoutProject;
    }
    setFolder(folder, std::move(found));
}

void BuildSession::setFolder(const std::filesystem::path& folder, std::shared_ptr<Backend> backend) {
    std::string selected;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool sameFolder = folder == folder_;
        folder_ = folder;
        if (backend_ != backend) {
            version_ += backend_ ? backend_->version() + 1 : 1;   // version() stays increasing across backends
            backend_ = backend;
        }
        const std::vector<Choice> choices = backend_ ? backend_->choices() : std::vector<Choice>{};
        if (std::none_of(choices.begin(), choices.end(), [this](const Choice& c) { return c.id == selected_; })) {
            selected_ = choices.empty() ? "" : choices.front().id;
        }
        if (!sameFolder && !status_.running) {
            status_ = Status{};
            diagnostics_.clear();
        }
        selected = selected_;
        bump();
    }
    if (backend) {
        backend->watch(selected);
        backend->refreshTargets();
    }
}

bool BuildSession::bobSourcesWithoutProject() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return bobWithoutProject_ && !backend_;
}

std::filesystem::path BuildSession::folder() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return folder_;
}

std::shared_ptr<Backend> BuildSession::backend() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_;
}

std::shared_ptr<CMakeBackend> BuildSession::cmakeBackend() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!backend_ || backend_->kind() != CMakeBackend::kKind) {
        return nullptr;
    }
    return std::static_pointer_cast<CMakeBackend>(backend_);
}

std::vector<Choice> BuildSession::choices() const {
    const std::shared_ptr<Backend> b = backend();
    return b ? b->choices() : std::vector<Choice>{};
}

std::string BuildSession::selected() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return selected_;
}

bool BuildSession::select(const std::string& id) {
    std::shared_ptr<Backend> b;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::vector<Choice> choices = backend_ ? backend_->choices() : std::vector<Choice>{};
        if (std::none_of(choices.begin(), choices.end(), [&](const Choice& c) { return c.id == id; })) {
            return false;
        }
        if (selected_ == id) {
            return true;
        }
        selected_ = id;
        b = backend_;
        bump();
    }
    b->watch(id);
    b->refreshTargets();
    return true;
}

std::filesystem::path BuildSession::binaryDir() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_ ? backend_->buildDir(selected_) : std::filesystem::path();
}

std::vector<TargetInfo> BuildSession::targets() const {
    const std::shared_ptr<Backend> b = backend();
    return b ? b->targets() : std::vector<TargetInfo>{};
}

std::string BuildSession::selectedTarget() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return selectedTarget_;
}

bool BuildSession::selectTarget(const std::string& name) {
    const std::vector<TargetInfo> targets = this->targets();
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string wanted = name == "all" ? "" : name;
    if (!wanted.empty() && !targets.empty() &&
        std::none_of(targets.begin(), targets.end(), [&](const TargetInfo& t) { return t.name == wanted; })) {
        return false;
    }
    if (selectedTarget_ != wanted) {
        selectedTarget_ = wanted;
        bump();
    }
    return true;
}

std::filesystem::path BuildSession::outputOf(const std::string& target) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_ ? backend_->outputOf(selected_, target) : std::filesystem::path();
}

std::shared_ptr<const cmakemodel::Model> BuildSession::model() const {
    const std::shared_ptr<CMakeBackend> cmake = cmakeBackend();
    return cmake ? cmake->model() : nullptr;
}

void BuildSession::refreshTargets() {
    if (const std::shared_ptr<Backend> b = backend()) {
        b->refreshTargets();
    }
}

std::uint64_t BuildSession::version() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return version_.load() + (backend_ ? backend_->version() : 0);
}

bool BuildSession::start(Action action, const std::string& target, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.running) {
        error = std::string(actionName(status_.action)) + " is already running";
        return false;
    }
    std::optional<Choice> choice;
    if (backend_) {
        for (const Choice& c : backend_->choices()) {
            if (c.id == selected_) {
                choice = c;
            }
        }
    }
    if (!choice) {
        if (folder_.empty()) {
            error = "no folder is open";
        } else if (backend_ && !backend_->problem().empty()) {
            error = backend_->problem();
        } else if (bobWithoutProject_) {
            error = "the folder has .bob files but no bob.json5 (Create bob.json5 in the Build panel writes one)";
        } else {
            error = "the folder has nothing to build (no CMakeLists.txt, CMakePresets.json or bob.json5)";
        }
        return false;
    }
    if (worker_.joinable()) {
        worker_.join();   // the last run's thread, already past its last lock
    }
    const std::string resolvedTarget = target == "all" ? "" : (target.empty() ? selectedTarget_ : target);
    status_.running = true;
    status_.action = action;
    status_.choice = choice->id;
    status_.host = backend_->host();
    status_.target = resolvedTarget;
    status_.errors = 0;
    status_.warnings = 0;
    status_.summary = std::string(actionName(action)) + " " + choice->displayName + "...";
    status_.firstLine = firstLine_ + output_.size();
    diagnostics_.clear();
    cancelRequested_ = false;
    running_ = backend_;
    bump();
    worker_ = std::thread(&BuildSession::run, this, action, backend_, *choice, resolvedTarget);
    return true;
}

void BuildSession::cancel() {
    std::shared_ptr<Runner> runner;
    std::shared_ptr<Backend> backend;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!status_.running) {
            return;
        }
        cancelRequested_ = true;
        runner = runner_;
        backend = running_;
    }
    if (backend) {
        backend->cancel();
    }
    if (runner) {
        runner->kill();
    }
}

bool BuildSession::waitIdle(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idle_.wait_for(lock, timeout, [this]() { return !status_.running; });
}

Status BuildSession::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

std::vector<std::string> BuildSession::output(std::size_t from, std::size_t& next) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> lines;
    const std::size_t begin = from > firstLine_ ? from : firstLine_;
    for (std::size_t i = begin; i < firstLine_ + output_.size(); ++i) {
        lines.push_back(output_[i - firstLine_]);
    }
    next = firstLine_ + output_.size();
    return lines;
}

std::vector<Diagnostic> BuildSession::diagnostics() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return diagnostics_;
}

void BuildSession::line(const std::string& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    output_.push_back(text);
    while (output_.size() > kMaxOutputLines) {
        output_.pop_front();
        ++firstLine_;
    }
    bump();
}

void BuildSession::report(Severity severity, const std::string& message) {
    line(std::string(severityName(severity)) + ": " + message);
    Diagnostic d;
    d.severity = severity;
    d.message = message;
    d.tool = "ide";
    std::lock_guard<std::mutex> lock(mutex_);
    ++(severity == Severity::Error ? status_.errors : status_.warnings);
    diagnostics_.push_back(std::move(d));
    bump();
}

bool BuildSession::step(const Backend& backend, const std::vector<std::string>& args, OutputParser& parser, const Environment& env,
                        int& exitCode) {
    const std::shared_ptr<Runner> runner = backend.runner();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancelRequested_) {
            return false;
        }
        runner_ = runner;
    }
    line("> " + commandLine(args));
    std::vector<std::filesystem::path> folders;   // where a tool's relative file names may be; none for a build on a host
    if (backend.host().empty()) {
        folders = {backend.buildDir(status().choice), backend.folder()};
    }
    const auto addDiagnostics = [this, &folders](std::vector<Diagnostic> found) {
        if (found.empty()) {
            return;
        }
        for (Diagnostic& d : found) {
            const std::string why = folders.empty() ? std::string() : whyNotWritten(d, folders);   // now, while it is in use
            if (!why.empty()) {
                d.message += ". " + why;
                line(why);
            }
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (Diagnostic& d : found) {
            if (d.severity == Severity::Error) {
                ++status_.errors;
            } else if (d.severity == Severity::Warning) {
                ++status_.warnings;
            }
            diagnostics_.push_back(std::move(d));
        }
        bump();
    };
    ProcessOptions options;
    options.args = args;
    options.cwd = backend.folder();
    options.env = env;
    std::string error;
    std::string problem;
    exitCode = -1;
    if (!runner->start(options, [&](const std::string& text) {
            if (const std::optional<std::string> shown = parser.shown(text)) {
                line(*shown);
            }
            addDiagnostics(parser.feed(text));
        }, [&](int code, const std::string& why) { exitCode = code; problem = why; }, error)) {
        fail(error);
        return false;
    }
    // Cancel may have come between the check above and the start: kill what just started.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancelRequested_) {
            runner->kill();
        }
    }
    runner->wait();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        runner_.reset();
    }
    addDiagnostics(parser.finish());
    if (!problem.empty()) {
        fail(problem);
        return false;
    }
    return exitCode == 0;
}

void BuildSession::run(Action action, std::shared_ptr<Backend> backend, Choice choice, std::string target) {
    const auto started = std::chrono::steady_clock::now();
    line("== " + std::string(actionName(action)) + " " + choice.displayName + (backend->host().empty() ? "" : " on " + backend->host()) + " ==");
    int exitCode = 0;
    Environment env;
    std::string error;
    const auto cancelled = [this]() {
        std::lock_guard<std::mutex> lock(mutex_);
        return cancelRequested_;
    };
    bool ok = backend->prepare(choice.id, env, [this](const std::string& text) { line(text); }, error);
    if (!ok && !cancelled()) {
        fail(error);
    }
    ok = ok && !cancelled();
    if (ok && (action == Action::Configure || backend->needsConfigure(choice.id))) {
        const std::vector<std::string> configure = backend->configureCommand(choice.id);
        if (configure.empty()) {
            line("Nothing to configure.");
        } else {
            ok = step(*backend, configure, *backend->parser(choice.id), env, exitCode);
        }
    }
    if (ok && action != Action::Configure) {
        std::vector<BuildStep> steps;
        ok = backend->buildSteps(choice.id, action, target, steps, error);
        if (!ok) {
            fail(error);
        } else if (steps.empty()) {
            line("Everything is up to date.");
        }
        for (std::size_t i = 0; ok && i < steps.size(); ++i) {
            if (!steps[i].note.empty()) {
                line(steps[i].note);
            }
            if (!steps[i].warning.empty()) {
                report(Severity::Warning, steps[i].warning);
            }
            if (steps[i].work) {
                error.clear();
                ok = steps[i].work([this](const std::string& text) { line(text); }, error);
                if (!ok) {
                    fail(error);
                }
            } else if (steps[i].ready && !steps[i].ready(steps[i].command, error)) {
                ok = false;
                fail(error);
            } else if (!steps[i].command.empty()) {
                const std::unique_ptr<OutputParser> parser = steps[i].parser ? steps[i].parser() : backend->parser(choice.id);
                ok = step(*backend, steps[i].command, *parser, env, exitCode);
            }
            std::lock_guard<std::mutex> lock(mutex_);
            ok = ok && !cancelRequested_;
        }
    }
    backend->readTargetsNow(choice.id);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::string summary;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_.reset();
        status_.hasRun = true;
        status_.succeeded = ok;
        status_.cancelled = cancelRequested_;
        status_.exitCode = exitCode;
        status_.seconds = took;
        const std::string what = actionName(action);
        if (status_.cancelled) {
            summary = what + " cancelled";
        } else if (ok) {
            summary = what + " succeeded (" + seconds(took) + ")" + (status_.warnings > 0 ? ", " + plural(status_.warnings, "warning") : "");
        } else {
            summary = what + " failed" + (status_.errors > 0 ? ": " + plural(status_.errors, "error") : "") + " (" + seconds(took) + ")";
        }
        status_.summary = summary;
    }
    line("== " + summary + " ==");
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.running = false;
        bump();
    }
    idle_.notify_all();
}

} // namespace build
