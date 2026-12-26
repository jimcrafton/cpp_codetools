#include "PtySession.h"

#include <newui/utils.h>

#include <windows.h>

#include <stdexcept>
#include <system_error>
#include <utility>

namespace codetools
{
    namespace
    {
        std::string lastError(const std::string& what, DWORD code = ::GetLastError())
        {
            return what + ": " + std::system_category().message(static_cast<int>(code));
        }

        // CreateProcess wants the block sorted without regard to case, which the map already is.
        std::wstring environmentBlock(const build::Environment& env)
        {
            std::wstring block;
            for (const auto& [name, value] : env)
            {
                block += newui::utf8ToWide(name + "=" + value);
                block += L'\0';
            }
            block += L'\0';
            return block;
        }

        bool toCoord(TerminalSize size, COORD& coord)
        {
            constexpr std::size_t kMax = 32767;   // COORD is two SHORTs
            if (size.columns == 0 || size.rows == 0 || size.columns > kMax || size.rows > kMax)
            {
                return false;
            }
            coord.X = static_cast<SHORT>(size.columns);
            coord.Y = static_cast<SHORT>(size.rows);
            return true;
        }

        // The start attributes of a process: its pseudoconsole and its job.
        class StartAttributes
        {
        public:
            StartAttributes(HPCON console, HANDLE job) : job_(job)
            {
                SIZE_T bytes = 0;
                ::InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
                buffer_.resize(bytes);
                initialized_ = ::InitializeProcThreadAttributeList(list(), 2, 0, &bytes) != FALSE;
                valid_ = initialized_ &&
                         ::UpdateProcThreadAttribute(list(), 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, console, sizeof(console), nullptr, nullptr) &&
                         ::UpdateProcThreadAttribute(list(), 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_, sizeof(job_), nullptr, nullptr);
            }
            ~StartAttributes()
            {
                if (initialized_)
                {
                    ::DeleteProcThreadAttributeList(list());
                }
            }
            StartAttributes(const StartAttributes&) = delete;
            StartAttributes& operator=(const StartAttributes&) = delete;

            bool valid() const { return valid_; }
            LPPROC_THREAD_ATTRIBUTE_LIST list() { return reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer_.data()); }

        private:
            std::vector<unsigned char> buffer_;
            HANDLE job_ = nullptr;   // the list keeps its address
            bool initialized_ = false;
            bool valid_ = false;
        };
    }

    void PtySession::HandleCloser::operator()(void* handle) const
    {
        ::CloseHandle(handle);
    }

    void PtySession::PseudoConsoleCloser::operator()(void* console) const
    {
        ::ClosePseudoConsole(console);
    }

    PtySession::~PtySession()
    {
        close();
    }

    bool PtySession::start(const PtyOptions& options, BytesHandler onBytes, ExitHandler onExit, std::string& error)
    {
        if (running())
        {
            error = "the terminal is running already";
            return false;
        }
        close();   // joins a previous run's worker
        COORD size{};
        if (options.args.empty() || !toCoord(options.size, size))
        {
            error = options.args.empty() ? "no program to run" : "not a terminal size";
            return false;
        }

        HANDLE readEnd = nullptr;
        HANDLE writeEnd = nullptr;
        if (!::CreatePipe(&readEnd, &writeEnd, nullptr, 0))
        {
            error = lastError("CreatePipe");
            return false;
        }
        Handle consoleInput(readEnd);
        Handle input(writeEnd);
        if (!::CreatePipe(&readEnd, &writeEnd, nullptr, 0))
        {
            error = lastError("CreatePipe");
            return false;
        }
        Handle output(readEnd);
        Handle consoleOutput(writeEnd);

        HPCON rawConsole = nullptr;
        const HRESULT created = ::CreatePseudoConsole(size, consoleInput.get(), consoleOutput.get(), 0, &rawConsole);
        if (FAILED(created))
        {
            error = lastError("CreatePseudoConsole", static_cast<DWORD>(created));
            return false;
        }
        PseudoConsole console(rawConsole);
        // The console has its own copies. Ours must go: they would keep the output from ending, and closing the console
        // on a failure below from returning.
        consoleInput.reset();
        consoleOutput.reset();

        Handle job(::CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        {
            error = lastError("job object");
            output.reset();   // nobody reads it: closing the console must not wait for that
            return false;
        }
        StartAttributes attributes(console.get(), job.get());
        if (!attributes.valid())
        {
            error = lastError("process attributes");
            output.reset();
            return false;
        }

        // Git Bash, among others, starts programs with Ctrl+C ignored, and a child inherits that: the shell would never stop anything.
        ::SetConsoleCtrlHandler(nullptr, FALSE);

        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        // No std handles, said explicitly: when ours are redirected the child would get those instead of the console's.
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.lpAttributeList = attributes.list();
        std::wstring commandLine = newui::utf8ToWide(options.rawCommandLine.empty() ? build::commandLine(options.args) : options.rawCommandLine);
        std::wstring environment = options.env ? environmentBlock(*options.env) : std::wstring();
        const std::wstring cwd = options.cwd.wstring();
        PROCESS_INFORMATION pi{};
        // In the job from its first instruction (the attribute), so nothing it starts can be outside it.
        if (!::CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                              options.env ? environment.data() : nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi))
        {
            error = lastError("cannot start " + options.args[0]);
            output.reset();
            return false;
        }
        Handle thread(pi.hThread);
        process_.reset(pi.hProcess);
        output_ = std::move(output);
        {
            std::lock_guard<std::mutex> lock(inputMutex_);
            input_ = std::move(input);
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            console_ = std::move(console);
            job_ = std::move(job);
            running_ = true;
        }
        reader_ = std::thread([pipe = output_.get(), handler = std::move(onBytes)]() { readOutput(pipe, handler); });
        worker_ = std::thread([this, handler = std::move(onExit)]() { waitForExit(handler); });
        return true;
    }

    void PtySession::readOutput(void* pipe, const BytesHandler& onBytes)
    {
        std::vector<char> buffer(kReadBytes);
        DWORD got = 0;
        while (::ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) && got > 0)
        {
            DWORD waiting = 0;
            const bool more = ::PeekNamedPipe(pipe, nullptr, 0, nullptr, &waiting, nullptr) && waiting > 0;
            if (onBytes)
            {
                onBytes(std::string_view(buffer.data(), got), !more);
            }
        }
    }

    // The one way a run ends, whether the program exited or close() ended it.
    void PtySession::waitForExit(const ExitHandler& onExit)
    {
        ::WaitForSingleObject(process_.get(), INFINITE);
        DWORD code = 0;
        ::GetExitCodeProcess(process_.get(), &code);
        PseudoConsole console;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            job_.reset();   // KILL_ON_JOB_CLOSE: what the program left running goes too
            console = std::move(console_);
        }
        console.reset();   // the reader is still reading, which this needs; the output ends with it
        reader_.join();
        {
            std::lock_guard<std::mutex> lock(inputMutex_);
            input_.reset();
        }
        output_.reset();
        process_.reset();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            running_ = false;
        }
        if (onExit)
        {
            onExit(static_cast<int>(code));
        }
    }

    bool PtySession::write(std::string_view bytes)
    {
        std::lock_guard<std::mutex> lock(inputMutex_);
        std::size_t sent = 0;
        while (input_ && sent < bytes.size())
        {
            DWORD wrote = 0;
            if (!::WriteFile(input_.get(), bytes.data() + sent, static_cast<DWORD>(bytes.size() - sent), &wrote, nullptr))
            {
                return false;
            }
            sent += wrote;
        }
        return input_ != nullptr;
    }

    bool PtySession::resize(TerminalSize size, std::string& error)
    {
        COORD coord{};
        if (!toCoord(size, coord))
        {
            error = "not a terminal size";
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (!console_)
        {
            error = "the terminal is not running";
            return false;
        }
        const HRESULT resized = ::ResizePseudoConsole(console_.get(), coord);
        if (FAILED(resized))
        {
            error = lastError("ResizePseudoConsole", static_cast<DWORD>(resized));
            return false;
        }
        return true;
    }

    void PtySession::close()
    {
        if (worker_.get_id() == std::this_thread::get_id())
        {
            throw std::runtime_error("PtySession::close: called from a handler");
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (job_)
            {
                ::TerminateJobObject(job_.get(), static_cast<UINT>(build::Process::kKilledExitCode));
            }
        }
        if (worker_.joinable())
        {
            worker_.join();
        }
    }

    bool PtySession::running() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return running_;
    }
}
