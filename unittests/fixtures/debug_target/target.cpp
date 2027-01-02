// Debuggee for cppdebug_tests. Tests find lines by the MARK_ comments, so edit freely.
// Modes (argv[1]): none = compute() and exit 0; spin; grow (1 MB each 20 ms, 150 times, and says so); loop; crash; throw; dll; reload (loads the DLL twice); env (exit 0 if DEBUG_FIXTURE_ENV is "set here").
#include <windows.h>

#include <string>
#include <vector>

struct Player {
    int hp;
    std::string name;
};

int compute(int a, int b) {
    int sum = a + b; // MARK_SUM
    int doubled = sum * 2; // MARK_AFTER
    Player p{42, "hero"};
    std::vector<int> v{1, 2, 3};
    std::string s = "hello";
    return doubled + (int)(p.name.size() + v.size() + s.size()) - 12; // MARK_LOCALS
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "spin") {
        for (;;) {
            ::Sleep(10); // MARK_SPIN
        }
    }
    if (mode == "grow") {
        std::vector<std::vector<char>> held;
        for (int i = 0; i < 150; ++i) {
            held.emplace_back(1u << 20, 1);
            if (i % 50 == 0) {
                ::OutputDebugStringA(("grown to " + std::to_string(held.size()) + " MB\n").c_str());
            }
            ::Sleep(20); // MARK_GROW
        }
        return 0;
    }
    if (mode == "loop") {
        int total = 0;
        for (int i = 0; i < 10; ++i) {
            total += i; // MARK_LOOP
        }
        return total == 45 ? 0 : 1;
    }
    if (mode == "crash") {
        volatile int* p = nullptr;
        *p = 1; // MARK_CRASH
    }
    if (mode == "throw") {
        try {
            throw 7; // MARK_THROW
        } catch (int) {
        }
        return 0;
    }
    if (mode == "dll") {
        char path[MAX_PATH] = {};
        ::GetModuleFileNameA(nullptr, path, MAX_PATH);
        std::string dir(path);
        dir.erase(dir.find_last_of('\\') + 1);
        HMODULE lib = ::LoadLibraryA((dir + "cppdebug_fixture_dll.dll").c_str());
        auto work = lib ? (int (*)(int))::GetProcAddress(lib, "dll_work") : nullptr;
        return work && work(3) == 6 ? 0 : 1;
    }
    if (mode == "reload") {
        char path[MAX_PATH] = {};
        ::GetModuleFileNameA(nullptr, path, MAX_PATH);
        std::string dir(path);
        dir.erase(dir.find_last_of('\\') + 1);
        int sum = 0;
        for (int i = 1; i <= 2; ++i) {
            HMODULE lib = ::LoadLibraryA((dir + "cppdebug_fixture_dll.dll").c_str());
            sum += ((int (*)(int))::GetProcAddress(lib, "dll_work"))(i);
            ::FreeLibrary(lib); // MARK_FREE
        }
        return sum == 6 ? 0 : 1;
    }
    if (mode == "env") {
        char value[64] = {};
        ::GetEnvironmentVariableA("DEBUG_FIXTURE_ENV", value, sizeof(value));
        return std::string(value) == "set here" ? 0 : 1;
    }
    int r = compute(3, 4); // MARK_CALL
    return r == 14 ? 0 : 1; // MARK_END
}
