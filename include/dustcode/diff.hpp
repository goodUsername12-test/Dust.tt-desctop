#pragma once

#include <string>
#include <string_view>

namespace dustcode {

// Generate a standard unified diff with `context_lines` lines of context.
// If `ansi_color` is true, adds ANSI color codes for terminal display.
std::string generate_unified_diff(std::string_view path,
                                  std::string_view old_text,
                                  std::string_view new_text,
                                  int context_lines = 3,
                                  bool ansi_color = false);

}  // namespace dustcode
