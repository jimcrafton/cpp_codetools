// Stands in for Visual Studio's collector and for codetools_profile in ide_tests. PROFILE_STUB_DIR is a folder: each call adds its command
// to calls.txt there, and an empty file there changes what the command does: "<command>.fail", "<command>.slow" (1 s), "<command>.hang".
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <windows.h>

int main(int count, char** values) {
    const char* dir = std::getenv("PROFILE_STUB_DIR");
    if (dir == nullptr || count < 3) {
        return 9;
    }
    const std::filesystem::path folder = dir;
    const std::string command = values[1];
    std::string line = command;
    std::string out;
    for (int i = 2; i < count; ++i) {
        const std::string value = values[i];
        line += "|" + value;
        if (value.rfind("/output:", 0) == 0) {
            out = value.substr(8);
        } else if (value == "--out" && i + 1 < count) {
            out = values[i + 1];
        }
    }
    std::ofstream(folder / "calls.txt", std::ios::app) << line << "\n";
    const auto told = [&](const char* what) { return std::filesystem::exists(folder / (command + what)); };
    if (told(".hang")) {
        ::Sleep(60000);
    }
    if (told(".slow")) {
        ::Sleep(1000);
    }
    std::puts("Microsoft (R) VS Standard Collector");
    if (told(".fail")) {
        std::printf("\n%s went wrong\n", command.c_str());
        return command == "convert" || command == "report" ? 1 : 0;   // the collector says 0 whatever happens
    }
    if (command == "start" || command == "update" || command == "stop") {
        std::string id = values[2];
        for (char& c : id) {
            c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
        }
        std::printf("Session %s: {%s}\n  Running\n", values[2], id.c_str());
    } else if (command == "report") {
        std::puts("the table");
    }
    if (!out.empty()) {
        std::ofstream(out) << command;
    }
    return 0;
}
