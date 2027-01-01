// A program that is typed to, for the tests of a program's terminal. Tests find the line by its MARK_ comment.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/ioctl.h>
#include <unistd.h>

int main() {
    winsize size{};
    ioctl(0, TIOCGWINSZ, &size);
    const char* term = std::getenv("TERM");
    std::printf("terminals %d%d%d, %d x %d, %s\n", isatty(0), isatty(1), isatty(2), size.ws_col, size.ws_row, term == nullptr ? "no TERM" : term);
    std::printf("Your name? ");
    std::fflush(stdout);
    char name[100] = {};
    if (std::fgets(name, sizeof(name), stdin) == nullptr) {
        return 9;
    }
    name[std::strcspn(name, "\n")] = 0;
    std::printf("Hello, %s.\n", name); // MARK_HELLO
    return 5;
}
