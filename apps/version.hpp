// Shared diagnostic output for the command line tools (M8).
#pragma once

#include <iostream>

#ifndef PF_VERSION
#define PF_VERSION "0.3.0"
#endif

namespace polaris {
inline void printVersion(const char *tool) {
    std::cout << tool << ' ' << PF_VERSION << '\n';
#ifdef PF_VULKAN
    std::cout << "vulkan: on\n";
#else
    std::cout << "vulkan: off\n";
#endif
#ifdef PF_FRC
    std::cout << "frc: on\n";
#else
    std::cout << "frc: off\n";
#endif
}
} // namespace polaris
