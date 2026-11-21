struct Widget {
    int value;
};

Widget* makeWidget() {
    return new Widget();
}

void processConditional(bool ready) {
    Widget* w = makeWidget();
    w->value = 42;
    if (ready) {
        delete w;
    }
}

void doubleFreeExample() {
    Widget* w = new Widget();
    delete w;
    delete w;
}
