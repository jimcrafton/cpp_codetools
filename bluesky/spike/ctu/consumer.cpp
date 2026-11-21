#include "widget.h"

void processConditional(bool ready) {
    Widget* w = makeWidget();
    w->value = 42;
    if (ready) {
        release(w);
    }
}
