#include "c_image.hpp"

#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kTextHeader = 52;
constexpr std::size_t kDataHeader = kTextHeader + 32;
constexpr std::size_t kOtherHeader = kDataHeader + 32;
constexpr std::size_t kTextOffset = 160;
constexpr std::size_t kDataOffset = kTextOffset + 12;

constexpr std::string_view kDump =
    "demo.elf:     file format elf32-littleriscv\r\n"
    "\nDisassembly of section .text:\n"
    "00000004 <_step_start>:\n"
    "   4:\tli\ta0,0\t # 10000000 <value>\n"
    "0000000C <_exit>:\n"  // A label at the end of the image is not an instruction.
    "0000000c <_step_exit>:\n"
    "00000000 <helper>:\n"
    "   0:\t j   4 <_step_start> \n";

void check(bool value, std::string_view description) {
    if (!value) {
        std::cerr << "C image test failed: " << description << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void put(Bytes& bytes, std::size_t at, std::uint32_t value, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) {
        bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
    }
}

void loadHeader(Bytes& bytes, std::size_t header, std::uint32_t offset, std::uint32_t address,
                std::uint32_t fileSize, std::uint32_t memorySize, std::uint32_t flags) {
    put(bytes, header, 1);
    put(bytes, header + 4, offset);
    put(bytes, header + 8, address);
    put(bytes, header + 12, address);
    put(bytes, header + 16, fileSize);
    put(bytes, header + 20, memorySize);
    put(bytes, header + 24, flags);
    put(bytes, header + 28, 4);
}

Bytes image() {
    Bytes elf(kDataOffset + 3);
    elf[0] = 0x7f;
    elf[1] = 'E';
    elf[2] = 'L';
    elf[3] = 'F';
    elf[4] = 1;  // ELFCLASS32
    elf[5] = 1;  // ELFDATA2LSB
    elf[6] = 1;  // EV_CURRENT
    put(elf, 16, 2, 2);  // ET_EXEC
    put(elf, 18, 243, 2);  // EM_RISCV
    put(elf, 20, 1);  // version
    put(elf, 24, 4);  // entry
    put(elf, 28, kTextHeader);
    put(elf, 40, kTextHeader, 2);  // e_ehsize
    put(elf, 42, 32, 2);  // e_phentsize
    put(elf, 44, 3, 2);  // e_phnum
    loadHeader(elf, kTextHeader, kTextOffset, 0, 12, 12, 5);
    loadHeader(elf, kDataHeader, kDataOffset, step::kDataBase, 3, 8, 6);
    // Non-loadable program headers are deliberately ignored.
    loadHeader(elf, kOtherHeader, 0xffffffff, 1337, 7, 3, 0xffffffff);
    put(elf, kOtherHeader, 0x70000003);
    put(elf, kTextOffset, 0x0040006f);  // j 4
    put(elf, kTextOffset + 4, 0x00000513);  // li a0,0
    elf[kDataOffset] = 0xab;
    elf[kDataOffset + 1] = 0x80;
    elf[kDataOffset + 2] = 0xcd;
    return elf;
}

void rejects(const Bytes& elf, std::string_view diagnostic, std::string_view dump = kDump) {
    try {
        (void)step::loadCImage(elf, dump);
    } catch (const std::runtime_error& error) {
        check(std::string_view(error.what()).find(diagnostic) != std::string_view::npos, error.what());
        return;
    }
    check(false, diagnostic);
}

void rejectsField(std::size_t at, std::uint32_t value, std::string_view diagnostic,
                  unsigned width = 4) {
    auto elf = image();
    put(elf, at, value, width);
    rejects(elf, diagnostic);
}

void loadsAndMapsImage() {
    const auto program = step::loadCImage(image(), kDump);
    check(program.entry == 4, "entry PC");
    check(program.text == Bytes{0x6f, 0, 0x40, 0, 0x13, 5, 0, 0, 0, 0, 0, 0}, "text bytes");
    check(program.data == Bytes{0xab, 0x80, 0xcd, 0, 0, 0, 0, 0}, "initialized data and zero BSS");
    check(program.sourceMap.size() == 3, "one source location per word");
    check(program.sourceMap.at(0).line == 1 && program.sourceMap.at(0).text == "j 4 <_step_start>",
          "first instruction, alias and branch annotation");
    check(program.sourceMap.at(4).line == 2 && program.sourceMap.at(4).text == "li a0,0",
          "second instruction, normalized and without address comment");
    check(program.sourceMap.at(8).line == 3 && program.sourceMap.at(8).text == ".word 0x00000000",
          "zero padding has a source location");
    check(program.symbols.size() == 4 && program.symbols.at("_step_start") == 4 &&
              program.symbols.at("helper") == 0 && program.symbols.at("_exit") == 12 &&
              program.symbols.at("_step_exit") == 12,
          "labels including exit aliases and uppercase hexadecimal address");
    const auto padding = step::loadCImage(image(), "0: j 4\n4: li a0,0\n8: unimp\na: unimp");
    check(padding.sourceMap.at(8).text == ".word 0x00000000", "split GNU padding rows");
}

void loadsOptionalData() {
    auto elf = image();
    put(elf, kDataHeader, 0);
    check(step::loadCImage(elf, kDump).data.empty(), "absent data segment");
    loadHeader(elf, kDataHeader, 0x94, 0, 0, 0, 6);
    put(elf, kDataHeader + 28, 0x1000);
    check(step::loadCImage(elf, kDump).data.empty(), "empty GNU ld placeholder segment");
    loadHeader(elf, kDataHeader, kDataOffset, step::kDataBase, 0, step::kMaxSegmentSize, 6);
    check(step::loadCImage(elf, kDump).data == Bytes(step::kMaxSegmentSize, 0), "BSS-only at limit");
}

void rejectsBadElf() {
    rejects(Bytes(51), "文件头");
    auto elf = image();
    elf[5] = 2;
    rejects(elf, "小端");
    rejectsField(16, 1, "可执行文件", 2);
    rejectsField(18, 62, "RISC-V", 2);
    rejectsField(28, 0xfffffffc, "程序头表");
    rejectsField(44, 0xffff, "程序头表", 2);
    rejectsField(36, 1, "RVC");
    rejectsField(24, 2, "入口地址");
    rejectsField(24, 12, "入口地址");
    rejectsField(kTextHeader, 0, "缺少代码");
    rejectsField(kTextHeader + 16, 0, "非空");
    rejectsField(kTextHeader + 16, 11, "对齐");
    rejectsField(kTextHeader + 24, 7, "权限");
    rejectsField(kTextHeader + 28, 3, "2 的幂");
    rejectsField(kTextHeader + 4, kTextOffset + 1, "偏移的对齐");
    rejectsField(kDataHeader + 8, step::kDataBase + 4, "地址或权限");
    rejectsField(kDataHeader + 4, 0xfffffffc, "超出文件");
    rejectsField(kDataHeader + 20, 2, "加载段超出");
    rejectsField(kDataHeader + 20, step::kMaxSegmentSize + 1, "1 MiB");
    rejectsField(kDataHeader + 4, kTextOffset, "重叠");
    elf = image();
    loadHeader(elf, kOtherHeader, kTextOffset, 0, 12, 12, 5);
    rejects(elf, "一个非空");
    loadHeader(elf, kOtherHeader, kDataOffset, step::kDataBase, 3, 8, 6);
    rejects(elf, "数据加载段重复");
    put(elf, kOtherHeader, 0);
    put(elf, kTextHeader + 16, 4);
    rejects(elf, "入口地址");  // In text memory, but not in file-backed code.
}

void rejectsBadDisassembly() {
    rejects(image(), "缺少地址 0x4", "0: j 4\n");
    rejects(image(), "重复", "0: j 4\n0: j 4\n4: li a0,0\n");
    rejects(image(), "超出代码段", "c: nop\n");
    rejects(image(), "超出 32 位", "100000000: nop\n");
    rejects(image(), "4 字节对齐", "2: nop\n");
    rejects(image(), "原始机器码列", "0: 0040006f j 4\n");
    auto elf = image();
    put(elf, kTextOffset, 1);  // A compressed word with no EF_RISCV_RVC bit.
    rejects(elf, "不是 32 位指令");
    put(elf, kTextOffset, 0x1f);  // Length encoding is wider than 32 bits.
    rejects(elf, "不是 32 位指令");
}

}  // namespace

int main() {
    loadsAndMapsImage();
    loadsOptionalData();
    rejectsBadElf();
    rejectsBadDisassembly();
}
