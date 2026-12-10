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
constexpr std::uint32_t kTextBase = 0x10000;
constexpr std::uint32_t kDataBase = 0x12000;
constexpr std::size_t kCodeOffset = 0xa0;
constexpr std::size_t kRodataOffset = 0xb0;
constexpr std::size_t kTextFileSize = kRodataOffset + 3;
constexpr std::size_t kDataOffset = 0xb4;

constexpr std::string_view kDump =
    "\r\nC:\\build dir\\out\\demo.elf:     file format elf32-littleriscv\r\n"
    "\r\n\r\nDisassembly of section .text:\r\n\r\n"
    "000100a0 <register_fini>:\r\n"
    "   100a0:\t0001                \tnop\r\n"
    "\r\n000100A2 <_start>:\r\n"
    "   100a2:\t00600513           \tli\tx10,6 # 12000 <value>\r\n"
    "   100a6:\t8082                \tret\r\n"
    "   100ac:\t00000013           \tnop\r\n"
    "000100B0 <_exit>:\r\n"
    "000100b0 <_step_exit>:";

constexpr std::string_view kDisplay =
    "\ndemo.elf:     file format elf32-littleriscv\n"
    "\n\nDisassembly of section .text:\n\n"
    "000100a0 <register_fini>:\n"
    "   100a0:\t0001                \tnop\n"
    "\n000100A2 <_start>:\n"
    "   100a2:\t00600513           \tli\tx10,6 # 12000 <value>\n"
    "   100a6:\t8082                \tret\n"
    "   100ac:\t00000013           \tnop\n"
    "000100B0 <_exit>:\n"
    "000100b0 <_step_exit>:";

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
    put(elf, 24, kTextBase + kCodeOffset + 2);  // 32-bit instruction on a halfword boundary
    put(elf, 28, kTextHeader);
    put(elf, 36, 1);  // EF_RISCV_RVC, soft-float ABI
    put(elf, 40, kTextHeader, 2);  // e_ehsize
    put(elf, 42, 32, 2);  // e_phentsize
    put(elf, 44, 3, 2);  // e_phnum
    // GNU ld can include ELF headers and rodata in the same PT_LOAD as .text.
    loadHeader(elf, kTextHeader, 0, kTextBase, kTextFileSize, kDataOffset + 4, 5);
    loadHeader(elf, kDataHeader, kDataOffset, kDataBase, 3, 8, 6);
    // Non-loadable program headers are deliberately ignored.
    loadHeader(elf, kOtherHeader, 0xffffffff, 1337, 7, 3, 0xffffffff);
    put(elf, kOtherHeader, 0x70000003);
    put(elf, kCodeOffset, 0x0001, 2);  // nop (compressed)
    put(elf, kCodeOffset + 2, 0x00600513);  // li x10,6
    put(elf, kCodeOffset + 6, 0x8082, 2);  // ret (compressed)
    put(elf, kCodeOffset + 12, 0x00000013);  // nop (uncompressed)
    put(elf, kRodataOffset, 0xff0080, 3);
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
    const auto elf = image();
    const auto program = step::loadCImage(elf, kDump);
    check(program.compiled && program.compressed, "compiled image with RVC");
    check(program.textBase == kTextBase && program.dataBase == kDataBase, "relocated load bases");
    check(program.entry == 0x100a2, "entry PC");
    auto expectedText = Bytes(elf.begin(), elf.begin() + kTextFileSize);
    expectedText.resize(kDataOffset + 4);
    check(program.text == expectedText, "RX file bytes including headers and rodata, then zeros");
    check(program.data == Bytes{0xab, 0x80, 0xcd, 0, 0, 0, 0, 0}, "initialized data and zero BSS");
    check(program.disassembly == kDisplay, "original GNU headings and columns without CRLF or host path");
    check(program.sourceMap.size() == 4, "only displayed instruction rows have source locations");
    check(program.sourceMap.at(0x100a0).line == 8 && program.sourceMap.at(0x100a0).text == "nop",
          "compressed instruction points to the row below its function heading");
    check(program.sourceMap.at(0x100a2).line == 11 && program.sourceMap.at(0x100a2).text == "li x10,6",
          "instruction below intervening heading, normalized without address comment");
    check(program.sourceMap.at(0x100a6).line == 12 && program.sourceMap.at(0x100a6).text == "ret" &&
              program.sourceMap.at(0x100ac).line == 13,
          "mixed instruction lengths and a gap do not change displayed row indexes");
    check(program.symbols.size() == 4 && program.symbols.at("_start") == 0x100a2 &&
              program.symbols.at("register_fini") == 0x100a0 && program.symbols.at("_exit") == 0x100b0 &&
              program.symbols.at("_step_exit") == 0x100b0,
          "labels including aliases and uppercase hexadecimal address");

    auto compressedEntry = elf;
    put(compressedEntry, 24, 0x100a0);
    check(step::loadCImage(compressedEntry, kDump).entry == 0x100a0, "compressed entry");
}

void loadsUncompressedWithGnuPadding() {
    auto elf = image();
    put(elf, 36, 0);
    put(elf, 24, 0x100ac);
    const auto program = step::loadCImage(elf,
        "/private/build/demo.elf:     file format elf32-littleriscv\n"
        "   100a8:\t0000                \tunimp\n"
        "   100aa:\t0000                \t.short 0x0000\n"
        "   100ac:\t00000013           \tnop");
    check(program.compiled && !program.compressed, "RV32I ELF without RVC flag");
    check(program.disassembly.find("/private/") == std::string::npos, "POSIX path removed");
    check(program.sourceMap.size() == 1 && program.sourceMap.at(0x100ac).line == 4,
          "old GNU split zero padding is displayed but is not a breakpoint in RV32I");
}

void loadsOptionalData() {
    auto elf = image();
    put(elf, kDataHeader, 0);
    check(step::loadCImage(elf, kDump).data.empty(), "absent data segment");
    loadHeader(elf, kDataHeader, 0x94, 0, 0, 0, 6);
    put(elf, kDataHeader + 28, 0x1000);
    check(step::loadCImage(elf, kDump).data.empty(), "empty GNU ld placeholder segment");
    loadHeader(elf, kDataHeader, kDataOffset, kDataBase, 0, step::kMaxSegmentSize, 6);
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
    rejectsField(36, 3, "浮点 ABI");
    rejectsField(36, 8, "RISC-V 标志");
    rejectsField(24, 0x100a1, "入口地址");
    rejectsField(24, 0x100b4, "入口地址");  // RX BSS, not file-backed.
    rejectsField(24, 0x0fffe, "入口地址");
    rejectsField(24, 0x12000, "入口地址");  // RW segment, not executable.
    rejectsField(36, 0, "入口地址");  // Halfword-aligned entry without RVC.
    rejectsField(kCodeOffset + 2, 0x1f, "入口地址");  // Length encoding wider than 32 bits.
    rejectsField(kTextHeader, 0, "缺少代码");
    rejectsField(kTextHeader + 16, 0, "非空");
    rejectsField(kTextHeader + 16, kCodeOffset + 4, "入口地址");  // Truncated 32-bit entry.
    rejectsField(kTextHeader + 24, 7, "权限");
    rejectsField(kTextHeader + 28, 3, "2 的幂");
    rejectsField(kTextHeader + 4, 1, "偏移的对齐");
    rejectsField(kDataHeader + 8, kTextBase + 4, "在内存中重叠");
    rejectsField(kDataHeader + 8, 0xfffffffc, "32 位地址空间");
    rejectsField(kDataHeader + 4, 0xfffffffc, "超出文件");
    rejectsField(kDataHeader + 20, 2, "加载段超出");
    rejectsField(kDataHeader + 20, step::kMaxSegmentSize + 1, "1 MiB");
    rejectsField(kDataHeader + 4, 0, "在文件中重叠");
    rejectsField(kOtherHeader, 2, "静态链接");  // PT_DYNAMIC
    rejectsField(kOtherHeader, 3, "静态链接");  // PT_INTERP
    elf = image();
    loadHeader(elf, kOtherHeader, 0, kTextBase, kTextFileSize, kTextFileSize, 5);
    rejects(elf, "一个非空");
    loadHeader(elf, kOtherHeader, kDataOffset, kDataBase, 3, 8, 6);
    rejects(elf, "数据加载段重复");
}

void rejectsBadDisassembly() {
    rejects(image(), "缺少入口地址 0x100a2", "100a0: 0001 nop\n");
    rejects(image(), "重复", "100a2: 00600513 li x10,6\n100a2: 00600513 li x10,6\n");
    rejects(image(), "超出文件支持的代码段", "12000: 0001 nop\n");
    rejects(image(), "超出文件支持的代码段", "100b4: 0001 nop\n");
    rejects(image(), "超出文件支持的代码段", "100b2: 00ff unimp\n");
    rejects(image(), "超出 32 位", "100000000: 0001 nop\n");
    rejects(image(), "2 字节对齐", "100a1: 0001 nop\n");
    rejects(image(), "原始机器码", "100a2: li x10,6\n");
    rejects(image(), "原始机器码", "100a2: 0060051 li x10,6\n");
    rejects(image(), "缺少指令文本", "100a2: 00600513\n");
    rejects(image(), "机器码与 ELF 不一致", "100a2: 00600593 li x11,6\n");
    rejects(image(), "宽度", "100a2: 0513 li x10,6\n");
    rejects(image(), "宽度", "100a0: 05130001 nop\n");
    rejects(image(), "指令范围重叠", "100a4: 0060 addi x8,x2,12\n100a2: 00600513 li x10,6\n");

    auto elf = image();
    put(elf, 36, 0);
    put(elf, 24, 0x100ac);
    rejects(elf, "宽度", "100a0: 0001 nop\n100ac: 00000013 nop\n");
    rejects(elf, "4 字节对齐", "100a2: 00600513 li x10,6\n100ac: 00000013 nop\n");
    put(elf, kCodeOffset + 8, 1);
    rejects(elf, "宽度", "100aa: 0000 unimp\n100ac: 00000013 nop\n");
}

}  // namespace

int main() {
    loadsAndMapsImage();
    loadsUncompressedWithGnuPadding();
    loadsOptionalData();
    rejectsBadElf();
    rejectsBadDisassembly();
}
