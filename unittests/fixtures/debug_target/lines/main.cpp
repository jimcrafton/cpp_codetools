// Breakpoint placement: lines with several addresses, same-named files, lines without code.
#include <cstdio>

int one(int value);
int two(int value);
int sameA(int value);
int sameB(int value);

int loop(int count) {
    int total = 0;
    for (int i = 0; i < count; ++i) { // MARK_FOR
        total += i;
    }

    // a comment, and MARK_BLANK is a line without code

    total += 1; // MARK_NEXT_CODE
    return total;
}

// MARK_BETWEEN: outside every function

int main() {
    int total = 0;
    total += one(1); // MARK_ONE
    total += two(2); // MARK_TWO
    total += sameA(3);
    total += sameB(4);
    total += loop(3);
    std::printf("total %d\n", total);
    return total == 0 ? 1 : 0;
}
