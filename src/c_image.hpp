#pragma once

#include "program.hpp"

namespace step {

// Load a static little-endian RV32 ELF and its GNU objdump -d -z -M numeric output.
// Throws std::runtime_error with a diagnostic if the image is unsupported.
Program loadCImage(const std::vector<std::uint8_t>& elf, std::string_view disassembly);

}  // namespace step
