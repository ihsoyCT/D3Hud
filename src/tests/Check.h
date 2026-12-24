// CHECK for the test programs: a condition that does not hold is printed with its place and counted; main() returns
// non-zero when there were any.
#pragma once

#include <cstdio>
#include <print>

inline int g_failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::print(stderr, "FAIL {}:{}  {}\n", __FILE__, __LINE__, #cond);      \
            g_failures++;                                                        \
        }                                                                        \
    } while (0)
