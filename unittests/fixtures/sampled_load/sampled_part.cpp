#include "sampled_spin.h"

extern "C" __declspec(dllexport) __declspec(noinline) void dllPart() {
    spin(15);
}
