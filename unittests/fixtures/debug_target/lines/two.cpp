#include "perfile.h"
#include "shared.h"

int two(int value) {
    return sharedInline(value) + static_cast<int>(sharedTemplate(double(value))) + perFile(value);
}
