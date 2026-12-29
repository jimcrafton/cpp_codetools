// Included by one.cpp and two.cpp: one source line, code in several places.
#pragma once

inline __declspec(noinline) int sharedInline(int value) {
    int doubled = value * 2; // MARK_INLINE
    return doubled;
}

template <class T>
__declspec(noinline) T sharedTemplate(T value) {
    T twice = value + value; // MARK_TEMPLATE
    return twice;
}
