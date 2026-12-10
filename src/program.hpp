#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace step {

inline constexpr std::uint32_t kDataBase = 0x10000000;
inline constexpr std::uint32_t kStackTop = 0x7ffffff0;
inline constexpr std::uint32_t kMaxSegmentSize = 1u << 20;

struct SourceLocation {
    std::uint32_t line;  // one-based
    std::string text;
};

struct Program {
    std::vector<std::uint8_t> text;  // little-endian executable segment
    std::vector<std::uint8_t> data;  // initialized data followed by zero-filled BSS
    std::map<std::uint32_t, SourceLocation> sourceMap;
    std::map<std::string, std::uint32_t> symbols;
    std::uint32_t entry = 0;
    std::uint32_t textBase = 0;
    std::uint32_t dataBase = kDataBase;
    bool compiled = false;
    bool compressed = false;
    std::string disassembly;
};

class AssemblyError : public std::runtime_error {
public:
    AssemblyError(std::uint32_t line, const std::string& message)
        : std::runtime_error(message), line(line) {}

    const std::uint32_t line;
};

Program assemble(std::string_view source);

}  // namespace step
