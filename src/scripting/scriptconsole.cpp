#include <scripting/scriptconsole.h>

#include "pythonruntime.h"
#include "scriptmoduleinternal.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace py = pybind11;

namespace scripting
{
    namespace
    {
        constexpr std::chrono::milliseconds kWatchInterval{25};

        // sys.stdout and sys.stderr of a run: kept in C++ so the main thread can show what a script on another thread printed so
        // far, without the GIL.
        class OutputSink
        {
        public:
            void write(const std::string& text)
            {
                std::lock_guard<std::mutex> lock(mutex_);
                text_ += text;
                if (text_.size() > 2 * ScriptConsole::kMaxOutput)
                {
                    trim();
                }
            }

            std::string text()
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (text_.size() > ScriptConsole::kMaxOutput)
                {
                    trim();
                }
                return cut_ ? "...\n" + text_ : text_;
            }

            void clear()
            {
                std::lock_guard<std::mutex> lock(mutex_);
                text_.clear();
                cut_ = false;
            }

        private:
            // Drops the start, up to a line's end or at least a whole UTF-8 character.
            void trim()
            {
                std::size_t from = text_.size() - ScriptConsole::kMaxOutput;
                const std::size_t line = text_.find('\n', from);
                if (line != std::string::npos && line + 1 < text_.size())
                {
                    from = line + 1;
                }
                while (from < text_.size() && (static_cast<unsigned char>(text_[from]) & 0xC0u) == 0x80u)
                {
                    ++from;
                }
                text_.erase(0, from);
                cut_ = true;
            }

            std::mutex mutex_;
            std::string text_;
            bool cut_ = false;
        };

        // sys.exit() and sys.exit(0) are a normal end.
        bool endsNormally(const py::error_already_set& e)
        {
            if (!e.matches(PyExc_SystemExit))
            {
                return false;
            }
            const py::object code = py::getattr(e.value(), "code", py::none());
            return code.is_none() || (py::isinstance<py::int_>(code) && code.equal(py::int_(0)));
        }
    }

    struct ScriptConsole::Impl
    {
        explicit Impl(const std::filesystem::path& home) : runtime(home)
        {
            registerCodetoolsModule();
            scope = runtime.newScope();
            py::module_ module = py::module_::import("codetools");
            scope["codetools"] = module;
            cancelledType = module.attr("Cancelled");
            py::class_<OutputSink>(module, "_Output")
                .def("write", [](OutputSink& output, const std::string& text) {
                    output.write(text);
                    return py::len(py::str(text));
                })
                .def("flush", [](OutputSink&) {})
                .def("isatty", [](OutputSink&) { return false; });
            sink = new OutputSink();
            sinkObject = py::cast(sink, py::return_value_policy::take_ownership);
            // There is nobody to type an answer: input() raises instead of waiting forever.
            py::module_::import("sys").attr("stdin") = py::none();
        }

        // Setup and teardown of a run; both on the main thread with the GIL.
        void begin(const ScriptContext& context)
        {
            py::module_ sys = py::module_::import("sys");
            oldOut = sys.attr("stdout");
            oldErr = sys.attr("stderr");
            sink->clear();
            sys.attr("stdout") = sinkObject;
            sys.attr("stderr") = sinkObject;
            cancelRequested = false;
            timedOut = false;
            running = true;
            resetScriptProgress();
            file = context.file;
            fromMcp = context.fromMcp;
            py::list arguments;
            for (const std::string& argument : context.arguments)
            {
                arguments.append(argument);
            }
            py::object modules = py::none();
            if (context.fromMcp)
            {
                py::dict texts;
                for (const ScriptFile& module : context.modules)
                {
                    texts[py::str(module.path)] = py::bytes(module.text);
                }
                modules = texts;
            }
            py::module_::import("codetools").attr("_begin_run")(file, arguments, modules);
            if (file.empty())
            {
                scope["args"] = arguments;
                return;
            }
            fileScope = runtime.newScope();
            fileScope["codetools"] = scope["codetools"];
            fileScope["args"] = arguments;
            fileScope["__file__"] = file;
        }

        void end(ScriptResult& ended)
        {
            ended.output = sink->text();
            py::module_ sys = py::module_::import("sys");
            sys.attr("stdout") = oldOut;
            sys.attr("stderr") = oldErr;
            oldOut = py::object();
            oldErr = py::object();
            py::module_::import("codetools").attr("_end_run")();
            if (!file.empty())
            {
                fileScope = py::dict();   // its handlers keep what they use
                file.clear();
            }
            event.reset();
            detail::setRun(0, false);
            running = false;
        }

        // Compiles and evaluates `source`; the GIL is held, on whichever thread runs the script.
        void execute(const std::string& source, ScriptResult& outcome)
        {
            const unsigned long scriptThread = PyThread_get_thread_ident();
            std::atomic<bool> stopWatcher{false};
            std::thread watcher([this, scriptThread, &stopWatcher] { watch(scriptThread, stopWatcher); });

            try
            {
                evaluate(source);
            }
            catch (const py::error_already_set& e)
            {
                outcome.ok = endsNormally(e);
                if (e.matches(cancelledType))
                {
                    outcome.cancelled = true;
                    outcome.timedOut = timedOut.load() && !cancelRequested.load();
                    outcome.error = outcome.timedOut ? "Script stopped: it ran longer than " + std::to_string(timeoutSeconds.load()) + " seconds\n"
                                                     : "Script cancelled\n";
                }
                else if (!outcome.ok)
                {
                    outcome.error = e.what();
                }
            }
            catch (const std::exception& e)
            {
                outcome.ok = false;
                outcome.error = e.what();
            }

            // The watcher may be waiting for the GIL, so give it up while joining. An exception it raised after the script ended
            // is withdrawn, or it would fire in whatever Python code runs next.
            stopWatcher = true;
            {
                py::gil_scoped_release release;
                watcher.join();
            }
            PyThreadState_SetAsyncExc(scriptThread, nullptr);
        }

        // What the run is: an event's handlers, a file, or the console's code (whose value is shown).
        void evaluate(const std::string& source)
        {
            py::module_::import("codetools").attr("_thread_id") = PyThread_get_thread_ident();
            detail::setRun(PyThread_get_thread_ident(), fromMcp);
            if (event)
            {
                py::module_::import("codetools").attr("_fire")(event->name, detail::eventValue(*event));
                return;
            }
            const py::object builtins = py::module_::import("builtins");
            if (!file.empty())
            {
                // Bytes: the file's own encoding line and byte order mark count.
                builtins.attr("eval")(builtins.attr("compile")(py::bytes(source), file, "exec"), fileScope);
                return;
            }
            bool isExpression = true;
            py::object compiled;
            try
            {
                compiled = builtins.attr("compile")(source, "<console>", "eval");
            }
            catch (const py::error_already_set& e)
            {
                if (!e.matches(PyExc_SyntaxError))
                {
                    throw;
                }
                isExpression = false;
            }
            if (!isExpression)
            {
                compiled = builtins.attr("compile")(source, "<console>", "exec");
            }
            const py::object value = builtins.attr("eval")(compiled, scope);
            if (isExpression && !value.is_none())
            {
                py::print(builtins.attr("repr")(value));
            }
        }

        // Raises codetools.Cancelled in the script's thread until the run ends. A thread that does not hold the GIL cannot touch
        // the interpreter, so this takes it; the script's thread gives it up every few milliseconds while it runs Python code.
        void watch(unsigned long scriptThread, const std::atomic<bool>& stop)
        {
            const auto started = std::chrono::steady_clock::now();
            const std::chrono::seconds limit(timeoutSeconds.load());
            while (!stop.load())
            {
                std::this_thread::sleep_for(kWatchInterval);
                const bool late = limit.count() > 0 && std::chrono::steady_clock::now() - started >= limit;
                if ((!late && !cancelRequested.load()) || stop.load())
                {
                    continue;
                }
                if (late)
                {
                    timedOut = true;
                }
                py::gil_scoped_acquire gil;
                if (!stop.load())
                {
                    PyThreadState_SetAsyncExc(scriptThread, cancelledType.ptr());
                }
            }
        }

        // Main thread: the worker is over; its thread goes and this thread has the GIL again.
        void reapWorker()
        {
            worker.join();
            mainRelease.reset();
            end(result);
            background = false;
        }

        // First, so the Python objects below go before the interpreter.
        PythonRuntime runtime;
        py::dict scope;
        py::object cancelledType;
        py::object sinkObject;
        OutputSink* sink = nullptr;   // sinkObject's
        py::object oldOut;
        py::object oldErr;

        std::atomic<bool> running{false};
        std::atomic<bool> cancelRequested{false};
        std::atomic<bool> timedOut{false};
        std::atomic<long long> timeoutSeconds{0};

        // The background run. Everything but the last three is the main thread's.
        ScriptConsoleHost* host = nullptr;
        bool background = false;
        std::uint64_t runId = 0;
        std::thread worker;
        std::unique_ptr<py::gil_scoped_release> mainRelease;
        std::string code;
        std::string file;                    // of a file's run
        bool fromMcp = false;                // run_script's
        py::dict fileScope;
        std::optional<ScriptEvent> event;    // of its handlers' run
        ScriptResult result;   // the worker's until workerDone
        std::mutex mutex;      // workerDone
        std::condition_variable changed;
        bool workerDone = false;
    };

    ScriptConsole::ScriptConsole(const std::filesystem::path& pythonHome) : impl_(std::make_shared<Impl>(pythonHome)) {}

    ScriptConsole::~ScriptConsole()
    {
        if (!abort())
        {
            // The script is inside a call that does not return. Its thread uses all of this, so it stays until the process ends.
            impl_->worker.detach();
            new std::shared_ptr<Impl>(impl_);
        }
        clearScriptMainThreadHost(impl_->host);
    }

    void ScriptConsole::setHost(ScriptConsoleHost* host)
    {
        if (impl_->running.load())
        {
            throw std::runtime_error("ScriptConsole::setHost: a script is running");
        }
        impl_->host = host;
        setScriptMainThreadHost(host);
    }

    ScriptResult ScriptConsole::run(const std::string& code, const ScriptContext& context)
    {
        ScriptResult result;
        if (impl_->running.load())
        {
            result.ok = false;
            result.error = "A script is already running\n";
            return result;
        }
        impl_->begin(context);
        detail::scriptStarting(context.file.empty() ? code : std::filesystem::u8path(context.file).filename().u8string());
        impl_->execute(code, result);
        impl_->end(result);
        return result;
    }

    bool ScriptConsole::runInBackground(const std::string& code, const ScriptContext& context)
    {
        return startWorker(code, context, std::nullopt);
    }

    bool ScriptConsole::handleInBackground(const ScriptEvent& event)
    {
        return startWorker({}, {}, event);
    }

    bool ScriptConsole::startWorker(const std::string& code, const ScriptContext& context, const std::optional<ScriptEvent>& event)
    {
        if (impl_->running.load() || impl_->host == nullptr)
        {
            return false;
        }
        impl_->begin(context);
        impl_->event = event;
        detail::scriptStarting(event ? "on " + event->name
                               : context.file.empty() ? code : std::filesystem::u8path(context.file).filename().u8string());
        impl_->background = true;
        impl_->code = code;
        impl_->result = ScriptResult();
        impl_->workerDone = false;
        // The worker needs the GIL, which this thread holds for as long as the interpreter lives, so it is given up until the
        // run is reaped.
        impl_->mainRelease = std::make_unique<py::gil_scoped_release>();
        const std::uint64_t id = ++impl_->runId;
        const std::weak_ptr<Impl> weak = impl_;
        // The thread is joined, or `impl` left alone, before the console goes.
        impl_->worker = std::thread([impl = impl_.get(), weak, id]() {
            {
                py::gil_scoped_acquire gil;
                impl->execute(impl->code, impl->result);
            }
            {
                std::lock_guard<std::mutex> lock(impl->mutex);
                impl->workerDone = true;
                impl->changed.notify_all();
            }
            postToScriptMainThread([weak, id]() {
                const std::shared_ptr<Impl> console = weak.lock();
                if (console == nullptr || !console->background || console->runId != id)
                {
                    return;   // abort() reaped this run already
                }
                console->reapWorker();
                const ScriptResult ended = console->result;   // the host may start the next run
                console->host->scriptFinished(ended);
            });
        });
        return true;
    }

    bool ScriptConsole::running() const
    {
        return impl_->running.load();
    }

    std::string ScriptConsole::outputSoFar() const
    {
        return impl_->sink->text();
    }

    ScriptProgress ScriptConsole::progress() const
    {
        return scriptProgress();
    }

    bool ScriptConsole::abort(std::chrono::milliseconds limit)
    {
        if (!impl_->background)
        {
            return true;
        }
        impl_->cancelRequested = true;
        setScriptDispatchAborting(true);
        {
            std::unique_lock<std::mutex> lock(impl_->mutex);
            if (!impl_->changed.wait_for(lock, limit, [this]() { return impl_->workerDone; }))
            {
                return false;
            }
        }
        impl_->reapWorker();
        setScriptDispatchAborting(false);
        return true;
    }

    void ScriptConsole::cancel()
    {
        if (impl_->running.load())
        {
            impl_->cancelRequested = true;
        }
    }

    void ScriptConsole::setTimeout(std::chrono::seconds limit)
    {
        impl_->timeoutSeconds = limit.count() > 0 ? limit.count() : 0;
    }

    std::optional<SyntaxProblem> ScriptConsole::checkSyntax(const std::string& code)
    {
        if (impl_->running.load())
        {
            return std::nullopt;
        }
        try
        {
            py::module_::import("builtins").attr("compile")(code, "<script>", "exec");
            return std::nullopt;
        }
        catch (const py::error_already_set& e)
        {
            if (!e.matches(PyExc_SyntaxError))
            {
                return std::nullopt;   // something else (a null character): not a syntax problem to point at
            }
            const py::object error = e.value();
            // Python gives None, 0 or -1 for a place it does not know.
            const auto place = [&error](const char* name, std::size_t atLeast) {
                const py::object value = py::getattr(error, name, py::none());
                const long long number = value.is_none() ? 0 : value.cast<long long>();
                return number > static_cast<long long>(atLeast) ? static_cast<std::size_t>(number) : atLeast;
            };
            SyntaxProblem problem;
            problem.line = place("lineno", 1);
            problem.column = place("offset", 1);
            problem.endLine = place("end_lineno", problem.line);
            problem.endColumn = place("end_offset", problem.endLine == problem.line ? problem.column : 1);
            const py::object message = py::getattr(error, "msg", py::none());
            problem.message = message.is_none() ? std::string("invalid syntax") : py::str(message).cast<std::string>();
            return problem;
        }
    }

    std::string ScriptConsole::version() const
    {
        return impl_->runtime.version();
    }
}
