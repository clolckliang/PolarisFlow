#pragma once
#include "flow.hpp"
#include <memory>
namespace polaris {
// Owns a reusable workspace. One submission at a time per matcher.
std::unique_ptr<Matcher> make_vulkan();
} // namespace polaris
