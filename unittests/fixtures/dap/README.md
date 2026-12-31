# DAP fixtures

- `target.cpp`: the program that is debugged. Tests find its lines by the `MARK_` comments.
- `asks.cpp`: a program that is typed to, for the tests of a program's terminal (`RemoteDebugTerminal`; not recorded).
- `make_cores.sh`: gdb makes the core dumps of `target` and `many.cpp` (three threads) that the tests open.
- `get_lldb.sh`: gets the two `lldb-dap` for `remote_tests` (unpacked, not installed). gdb is the installed one.
- `recorded/<debugger>-<scenario>.txt`: what went through the pipe while a scenario of `unittests/dapscenarios.h` ran: `=` for each start of the
  debugger, `> ` a request, `< ` a message. `cppdebug_tests` plays them back, so it needs no WSL; `DapSession` must send exactly those requests.

After a change of `target.cpp`, a scenario, or what `DapSession` sends, record them again (PowerShell, in the build folder):

    $env:CODETOOLS_DAP_RECORD = "D:\code\cpp_codetools\unittests\fixtures\dap\recorded"
    unittests\remote_tests.exe --gtest_filter=*RemoteDebug.Scenarios*
    python D:\code\cpp_codetools\unittests\fixtures\dap\clean_recordings.py

Look at the difference before committing it: it is what changed for the real debuggers.
