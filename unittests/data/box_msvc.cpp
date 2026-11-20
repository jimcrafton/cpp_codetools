namespace demo {
template <typename T> struct Box {
    T value;
    Box() : value() {}
    explicit Box(T v) : value(v) {}
    ~Box() {}
    T get() const { return value; }
    void set(T v) { value = v; }
    virtual int tag() const { return 1; }
};
template <typename T> T twice(T v) { return v + v; }
}
int main(int argc, char**) {
    demo::Box<int> a(argc);
    a.set(a.get());
    demo::Box<double> unused;
    return demo::twice(a.get()) + a.tag();
}
