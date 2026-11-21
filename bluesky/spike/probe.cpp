struct PaddedThing {
    char a;
    int b;
    char c;
    double d;
};

int branchyLoop(int n) {
    int total = 0;
    for (int i = 0; i < n; ++i) {
        if (i % 2 == 0) {
            total += i;
        } else {
            total -= i;
        }
    }
    return total;
}
