// A static function in a header: every .cpp that includes it has its own copy.
#pragma once

static __declspec(noinline) int perFile(int value) {
    int tripled = value * 3; // MARK_PER_FILE
    return tripled;
}
