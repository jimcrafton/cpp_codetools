#include "perfile.h"
#include "shared.h"

int one(int value) {
    return sharedInline(value) + sharedTemplate(value) + perFile(value);
}
