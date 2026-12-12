#pragma once
#include "flow.hpp"
#include <memory>
#include <string>
namespace polaris {
// Synchronous test backend. The shader must be built from shaders/sad.comp.
std::unique_ptr<Matcher> make_vulkan(const std::string &shader_path);
} // namespace polaris
