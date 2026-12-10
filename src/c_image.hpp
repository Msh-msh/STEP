#pragma once

#include "program.hpp"

namespace step {

// Load a fixed-layout RV32I executable and its GNU objdump disassembly.
// Throws std::runtime_error with a diagnostic if the image is unsupported.
Program loadCImage(const std::vector<std::uint8_t>& elf, std::string_view disassembly);

}  // namespace step
