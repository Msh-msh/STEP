#include "c_image.hpp"

#include <algorithm>
#include <charconv>
#include <utility>

namespace step {
namespace {

constexpr std::size_t kElfHeaderSize = 52;
constexpr std::size_t kProgramHeaderSize = 32;
constexpr std::uint32_t kLoad = 1;
constexpr std::uint32_t kExecute = 1;
constexpr std::uint32_t kWrite = 2;
constexpr std::uint32_t kRead = 4;

[[noreturn]] void badElf(const char* detail) {
    throw std::runtime_error(std::string("无法加载 C 程序 ELF：") + detail);
}

[[noreturn]] void badDisassembly(std::string detail) {
    throw std::runtime_error("无法加载 C 程序反汇编：" + detail +
                             "；请对同一 ELF 运行 objdump -d -z --no-show-raw-insn");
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
    std::uint32_t fileSize = 0;
    std::uint32_t memorySize = 0;
};

bool overlap(const Segment& a, const Segment& b) {
    if (!a.fileSize || !b.fileSize) return false;
    return a.offset <= b.offset ? b.offset - a.offset < a.fileSize
                                : a.offset - b.offset < b.fileSize;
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

std::uint32_t parseAddress(std::string_view text) {
    std::uint32_t address;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), address, 16);
    if (result.ec != std::errc{}) badDisassembly("地址超出 32 位范围");
    return address;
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

void readDisassembly(Program& program, std::string_view disassembly) {
    while (!disassembly.empty()) {
        const auto newline = disassembly.find('\n');
        const auto row = trim(disassembly.substr(0, newline));
        disassembly.remove_prefix(newline == disassembly.npos ? disassembly.size() : newline + 1);

        const auto addressEnd = row.find_first_not_of(kHexDigits);
        if (addressEnd == 0 || addressEnd == row.npos) continue;
        const auto addressText = row.substr(0, addressEnd);
        const auto rest = trim(row.substr(addressEnd));
        if (rest.size() > 3 && rest.front() == '<' && rest.substr(rest.size() - 2) == ">:") {
            program.symbols.try_emplace(std::string(rest.substr(1, rest.size() - 3)),
                                        parseAddress(addressText));
            continue;
        }
        if (rest.empty() || rest.front() != ':') continue;

        const auto pc = parseAddress(addressText);
        if (pc >= program.text.size()) {
            badDisassembly("指令地址 " + hexAddress(pc) + " 超出代码段");
        }
        auto text = instructionText(rest.substr(1));
        const std::string_view mnemonic = std::string_view(text).substr(0, text.find(' '));
        if (text.empty() || ((mnemonic.size() == 4 || mnemonic.size() == 8) && isHex(mnemonic))) {
            badDisassembly("地址 " + hexAddress(pc) + " 缺少指令文本或含有原始机器码列");
        }

        // Objdump may render a zero padding word as two 16-bit unimp rows.
        // Never accept split rows for a nonzero word.
        if ((text == "unimp" || text == ".short 0x0000" || text == ".2byte 0x0000") &&
            pc % 2 == 0 && le32(program.text, pc & ~std::uint32_t{3}) == 0) {
            continue;
        }
        if (pc % 4 != 0) badDisassembly("指令地址 " + hexAddress(pc) + " 未按 4 字节对齐");
        if (!program.sourceMap.try_emplace(pc, SourceLocation{pc / 4 + 1, std::move(text)}).second) {
            badDisassembly("指令地址 " + hexAddress(pc) + " 重复");
        }
    }

    auto row = program.sourceMap.begin();
    for (std::uint32_t pc = 0; pc < program.text.size(); pc += 4) {
        const auto word = le32(program.text, pc);
        if (word != 0 && ((word & 3) != 3 || (word & 0x1f) == 0x1f)) {
            badDisassembly("地址 " + hexAddress(pc) + " 不是 32 位指令，请以 -march=rv32i 重新编译");
        }
        if (row != program.sourceMap.end() && row->first == pc) {
            ++row;
        } else if (word == 0) {
            program.sourceMap.emplace_hint(row, pc, SourceLocation{pc / 4 + 1, ".word 0x00000000"});
        } else {
            badDisassembly("缺少地址 " + hexAddress(pc) + " 的指令");
        }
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
    if (le32(elf, 36) != 0) {
        badElf("不支持此 ELF 的 RISC-V 标志（如 RVC 或浮点 ABI），请使用 -march=rv32i -mabi=ilp32");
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
        if (le32(elf, header) != kLoad) continue;
        const auto address = le32(elf, header + 8);
        const Segment segment{le32(elf, header + 4), le32(elf, header + 16), le32(elf, header + 20)};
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
        if (align > 1 && address % align != segment.offset % align) {
            badElf("加载段地址与文件偏移的对齐不一致，请检查链接脚本");
        }
        if (address == 0 && flags == (kRead | kExecute)) {
            if (text.memorySize || !segment.fileSize || segment.fileSize % 4 || segment.memorySize % 4) {
                badElf("需要一个非空且按 4 字节对齐的代码加载段，请检查链接脚本并使用 -march=rv32i");
            }
            text = segment;
        } else if (address == kDataBase && flags == (kRead | kWrite)) {
            if (haveData) badElf("数据加载段重复，请检查链接脚本的 PHDRS");
            haveData = true;
            data = segment;
        } else {
            badElf("加载段地址或权限不受支持：请将只读可执行代码置于 0x0，读写数据置于 0x10000000");
        }
    }
    if (!text.memorySize) badElf("缺少代码加载段，请检查链接脚本");
    if (overlap(text, data)) badElf("代码段与数据段在文件中重叠，请检查链接脚本");

    Program program;
    program.entry = le32(elf, 24);
    if (program.entry % 4 != 0 || !within(text.fileSize, program.entry, 4)) {
        badElf("入口地址必须指向代码段中完整且按 4 字节对齐的指令，请检查链接脚本的 ENTRY");
    }
    copySegment(program.text, elf, text);
    copySegment(program.data, elf, data);
    readDisassembly(program, disassembly);
    return program;
}

}  // namespace step
