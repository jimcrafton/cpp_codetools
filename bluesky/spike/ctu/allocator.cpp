#include "widget.h"

Widget* makeWidget() {
    return new Widget();
}

void release(Widget* w) {
    delete w;
}
