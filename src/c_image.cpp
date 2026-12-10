#include "c_image.hpp"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <utility>

namespace step {
namespace {

constexpr std::size_t kElfHeaderSize = 52;
constexpr std::size_t kProgramHeaderSize = 32;
constexpr std::uint32_t kLoad = 1;
constexpr std::uint32_t kDynamic = 2;
constexpr std::uint32_t kInterp = 3;
constexpr std::uint32_t kExecute = 1;
constexpr std::uint32_t kWrite = 2;
constexpr std::uint32_t kRead = 4;
constexpr std::uint32_t kRvc = 1;
constexpr std::uint64_t kAddressSpaceSize = std::uint64_t{1} << 32;

[[noreturn]] void badElf(const char* detail) {
    throw std::runtime_error(std::string("无法加载 C 程序 ELF：") + detail);
}

[[noreturn]] void badDisassembly(std::string detail) {
    throw std::runtime_error("无法加载 C 程序反汇编：" + detail +
                             "；请对同一 ELF 运行 objdump -d -z -M numeric");
}

bool within(std::size_t size, std::size_t offset, std::size_t count) {
    return offset <= size && count <= size - offset;
}

// Call only after validating the containing header or segment's bounds.
std::uint16_t le16(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return bytes[offset] | (std::uint16_t(bytes[offset + 1]) << 8);
}

std::uint32_t le32(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return le16(bytes, offset) | (std::uint32_t(le16(bytes, offset + 2)) << 16);
}

struct Segment {
    std::uint32_t offset = 0;
    std::uint32_t address = 0;
    std::uint32_t fileSize = 0;
    std::uint32_t memorySize = 0;
};

bool overlap(std::uint32_t a, std::uint32_t aSize, std::uint32_t b, std::uint32_t bSize) {
    return aSize && bSize && (a <= b ? b - a < aSize : a - b < bSize);
}

unsigned instructionWidth(std::uint16_t firstParcel) {
    if ((firstParcel & 3) != 3) return 2;
    return (firstParcel & 0x1f) != 0x1f ? 4 : 0;
}

bool withinFileCode(const Segment& segment, std::uint32_t pc, unsigned width) {
    return pc >= segment.address && within(segment.fileSize, pc - segment.address, width);
}

void copySegment(std::vector<std::uint8_t>& image, const std::vector<std::uint8_t>& elf,
                 const Segment& segment) {
    image.resize(segment.memorySize);
    if (segment.fileSize) {
        std::copy_n(elf.data() + segment.offset, segment.fileSize, image.data());
    }
}

constexpr std::string_view kWhitespace = " \t\r\n\f\v";
constexpr std::string_view kHexDigits = "0123456789abcdefABCDEF";

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(kWhitespace);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(kWhitespace) - first + 1);
}

bool isHex(std::string_view text) {
    return !text.empty() && text.find_first_not_of(kHexDigits) == text.npos;
}

std::uint32_t parseHex(std::string_view text) {
    std::uint32_t value;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    // Callers check for hexadecimal digits first, so only overflow is possible.
    if (result.ec != std::errc{}) badDisassembly("地址超出 32 位范围");
    return value;
}

std::string hexAddress(std::uint32_t address) {
    char digits[8];
    const auto result = std::to_chars(digits, digits + sizeof(digits), address, 16);
    return "0x" + std::string(digits, result.ptr);
}

std::string instructionText(std::string_view text) {
    std::string result;
    bool space = false;
    bool inSymbol = false;
    for (const char c : text) {
        if (kWhitespace.find(c) != kWhitespace.npos) {
            space = !result.empty();
        } else {
            // GNU's address annotation is a separate trailing comment, not an operand.
            if (c == '#' && space && !inSymbol) break;
            if (space) result.push_back(' ');
            result.push_back(c);
            space = false;
            if (c == '<') inSymbol = true;
            if (c == '>') inSymbol = false;
        }
    }
    return result;
}

void readDisassembly(Program& program, const Segment& segment, std::string_view disassembly) {
    auto& listing = program.disassembly;
    listing.reserve(disassembly.size());
    std::uint32_t line = 0;
    const auto startRow = [&](std::uint32_t address) {
        if (line++ != 0) listing.push_back('\n');
        char digits[8];
        const auto end = std::to_chars(digits, digits + sizeof(digits), address, 16).ptr;
        const auto length = static_cast<std::size_t>(end - digits);
        listing.append(sizeof(digits) - length, '0').append(digits, length);
    };
    const unsigned alignment = program.compressed ? 2 : 4;
    while (!disassembly.empty()) {
        const auto newline = disassembly.find('\n');
        const auto row = trim(disassembly.substr(0, newline));
        disassembly.remove_prefix(newline == disassembly.npos ? disassembly.size() : newline + 1);
        const auto preambleColon = row.rfind(':');
        if (preambleColon != row.npos && trim(row.substr(preambleColon + 1)) == "file format elf32-littleriscv") continue;
        const auto addressEnd = row.find_first_not_of(kHexDigits);
        if (addressEnd == 0 || addressEnd == row.npos) continue;
        const auto addressText = row.substr(0, addressEnd);
        const auto rest = trim(row.substr(addressEnd));
        if (rest.size() > 3 && rest.front() == '<' && rest.substr(rest.size() - 2) == ">:") {
            const auto address = parseHex(addressText);
            program.symbols.try_emplace(std::string(rest.substr(1, rest.size() - 3)), address);
            startRow(address);
            listing.append(" ").append(rest);
            continue;
        }
        if (rest.empty() || rest.front() != ':') continue;

        const auto fields = trim(rest.substr(1));
        const auto pc = parseHex(addressText);
        const auto raw = fields.substr(0, fields.find_first_of(kWhitespace));
        if ((raw.size() != 4 && raw.size() != 8) || !isHex(raw)) {
            badDisassembly("地址 " + hexAddress(pc) + " 缺少有效的原始机器码（4 或 8 位十六进制）");
        }
        const unsigned width = raw.size() == 4 ? 2 : 4;
        if (pc % 2 != 0) badDisassembly("指令地址 " + hexAddress(pc) + " 未按 2 字节对齐");
        if (!withinFileCode(segment, pc, width)) {
            badDisassembly("指令地址 " + hexAddress(pc) + " 超出文件支持的代码段");
        }
        const auto offset = pc - segment.address;
        const auto half = le16(program.text, offset);
        const auto encoded = width == 2 ? half : le32(program.text, offset);
        if (parseHex(raw) != encoded) {
            badDisassembly("地址 " + hexAddress(pc) + " 的机器码与 ELF 不一致");
        }
        auto text = instructionText(fields.substr(raw.size()));
        if (text.empty() || text.front() == '#') {
            badDisassembly("地址 " + hexAddress(pc) + " 缺少指令文本");
        }
        const auto appendInstruction = [&] {
            startRow(pc);
            listing.append(":  ").append(raw).append(8 - raw.size() + 2, ' ').append(text);
        };

        // Old GNU objdump can show an RV32I zero padding word as two 16-bit rows.
        // Keep their display, but do not treat them as executable instructions.
        if (!program.compressed && width == 2 && encoded == 0 &&
            (text == "unimp" || text == ".short 0x0000" || text == ".2byte 0x0000")) {
            const auto wordPc = pc & ~std::uint32_t{3};
            if (withinFileCode(segment, wordPc, 4) && le32(program.text, wordPc - segment.address) == 0) {
                appendInstruction();
                continue;
            }
        }
        if (width != instructionWidth(half) || width < alignment) {
            badDisassembly("地址 " + hexAddress(pc) + " 的指令宽度与 ELF 编码或 RVC 标志不符");
        }
        if (pc % alignment != 0) badDisassembly("指令地址 " + hexAddress(pc) + " 未按 4 字节对齐");

        const auto next = program.sourceMap.lower_bound(pc);
        if (next != program.sourceMap.end()) {
            if (next->first == pc) badDisassembly("指令地址 " + hexAddress(pc) + " 重复");
            if (next->first - pc < width) badDisassembly("地址 " + hexAddress(pc) + " 的指令范围重叠");
        }
        if (program.compressed && next != program.sourceMap.begin()) {
            const auto previousPc = std::prev(next)->first;
            if (pc - previousPc == 2 && instructionWidth(le16(program.text, previousPc - segment.address)) == 4) {
                badDisassembly("地址 " + hexAddress(pc) + " 的指令范围重叠");
            }
        }
        appendInstruction();
        program.sourceMap.emplace_hint(next, pc, SourceLocation{line, std::move(text)});
    }

    // PT_LOAD can contain bytes that objdump -d never lists, such as ELF headers and rodata.
    if (program.sourceMap.find(program.entry) == program.sourceMap.end()) {
        badDisassembly("缺少入口地址 " + hexAddress(program.entry) + " 的指令");
    }
}

}  // namespace

Program loadCImage(const std::vector<std::uint8_t>& elf, std::string_view disassembly) {
    if (elf.size() < kElfHeaderSize || elf[0] != 0x7f || elf[1] != 'E' ||
        elf[2] != 'L' || elf[3] != 'F') {
        badElf("文件头无效，请检查链接器输出");
    }
    if (elf[4] != 1 || elf[5] != 1 || elf[6] != 1 || le16(elf, 16) != 2 ||
        le16(elf, 18) != 243 || le32(elf, 20) != 1 || le16(elf, 40) != kElfHeaderSize) {
        badElf("需要小端 RISC-V ELF32 可执行文件，请检查链接器目标和输出类型");
    }
    const auto elfFlags = le32(elf, 36);
    if (elfFlags & ~kRvc) {
        badElf("不支持此 ELF 的 RISC-V 标志（仅接受 RVC，不支持浮点 ABI 等标志），请使用 -mabi=ilp32");
    }

    std::size_t header = le32(elf, 28);
    const auto count = le16(elf, 44);
    if (header < kElfHeaderSize || header % 4 != 0 || count == 0 || count == 0xffff ||
        le16(elf, 42) != kProgramHeaderSize ||
        !within(elf.size(), header, std::size_t(count) * kProgramHeaderSize)) {
        badElf("程序头表无效或超出文件，请重新链接");
    }

    Segment text;
    Segment data;
    bool haveData = false;
    for (unsigned i = 0; i < count; ++i, header += kProgramHeaderSize) {
        const auto type = le32(elf, header);
        if (type == kDynamic || type == kInterp) badElf("需要静态链接的 ELF，请使用 -static");
        if (type != kLoad) continue;
        const Segment segment{le32(elf, header + 4), le32(elf, header + 8),
                              le32(elf, header + 16), le32(elf, header + 20)};
        const auto flags = le32(elf, header + 24);
        const auto align = le32(elf, header + 28);
        if (segment.fileSize > segment.memorySize || segment.memorySize > kMaxSegmentSize ||
            (segment.fileSize && !within(elf.size(), segment.offset, segment.fileSize))) {
            badElf("加载段超出文件或 1 MiB 容量，请检查链接脚本并缩小程序");
        }
        if (align && (align & (align - 1)) != 0) {
            badElf("加载段对齐值不是 2 的幂，请检查链接脚本");
        }
        if (segment.memorySize == 0 && (flags == 0 || flags == kRead || flags == (kRead | kWrite))) {
            // An empty GNU ld PHDR may have placeholder address and offset values.
            if (haveData) badElf("数据加载段重复，请检查链接脚本的 PHDRS");
            haveData = true;
            continue;
        }
        if (align > 1 && segment.address % align != segment.offset % align) {
            badElf("加载段地址与文件偏移的对齐不一致，请检查链接脚本");
        }
        if (std::uint64_t(segment.address) + segment.memorySize > kAddressSpaceSize) {
            badElf("加载段超出 32 位地址空间，请检查链接脚本");
        }
        if (flags == (kRead | kExecute)) {
            if (text.memorySize || !segment.fileSize) {
                badElf("需要一个非空的代码加载段，请检查链接脚本的 PHDRS");
            }
            text = segment;
        } else if (flags == (kRead | kWrite)) {
            if (haveData) badElf("数据加载段重复，请检查链接脚本的 PHDRS");
            haveData = true;
            data = segment;
        } else {
            badElf("加载段权限不受支持：请使用只读可执行的代码段和读写数据段");
        }
    }
    if (!text.memorySize) badElf("缺少代码加载段，请检查链接脚本");
    if (overlap(text.offset, text.fileSize, data.offset, data.fileSize)) {
        badElf("代码段与数据段在文件中重叠，请检查链接脚本");
    }
    if (overlap(text.address, text.memorySize, data.address, data.memorySize)) {
        badElf("代码段与数据段在内存中重叠，请检查链接脚本");
    }

    Program program;
    program.compiled = true;
    program.compressed = (elfFlags & kRvc) != 0;
    program.textBase = text.address;
    if (data.memorySize) program.dataBase = data.address;
    program.entry = le32(elf, 24);
    const unsigned alignment = program.compressed ? 2 : 4;
    const auto entryWidth = withinFileCode(text, program.entry, 2)
        ? instructionWidth(le16(elf, std::size_t(text.offset) + (program.entry - text.address))) : 0;
    if (program.entry % alignment != 0 || entryWidth < alignment ||
        !withinFileCode(text, program.entry, entryWidth)) {
        badElf("入口地址必须指向代码段文件内容中完整且对齐的指令，请检查链接脚本的 ENTRY 和 -march");
    }
    copySegment(program.text, elf, text);
    copySegment(program.data, elf, data);
    readDisassembly(program, text, disassembly);
    return program;
}

}  // namespace step
