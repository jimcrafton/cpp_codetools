// Loaded on demand by the debug fixture (mode "dll"): tests deferred breakpoint binding.
extern "C" __declspec(dllexport) int dll_work(int x) {
    int doubled = x * 2; // MARK_DLL
    return doubled;
}
