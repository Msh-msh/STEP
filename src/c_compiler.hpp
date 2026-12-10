#pragma once

#include "program.hpp"

#include <cstddef>
#include <filesystem>

namespace step {

inline constexpr std::size_t kCSourceLimit = 128 * 1024;

class CCompileError : public std::runtime_error {
public:
    CCompileError(const std::string& message, bool unavailable = false,
                  std::string diagnostics = {}, std::optional<std::uint32_t> line = {});

    const bool unavailable;
    const std::string diagnostics;
    const std::optional<std::uint32_t> line;
};

Program compileC(std::string_view source, const std::filesystem::path& runtime);

}  // namespace step
