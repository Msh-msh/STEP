#include "pipeline/Instruction.hpp"
#include "pipeline/Module/ALU.h"

#include <cstdlib>
#include <iostream>
#include <string_view>

using namespace step::pipeline;

namespace {

void check(bool condition, std::string_view message, Instruction word) {
    if (!condition) {
        std::cerr << message << " (0x" << std::hex << word << ")\n";
        std::exit(1);
    }
}

void compressed() {
    constexpr struct {
        std::uint16_t word;
        Instruction expanded;
    } cases[] = {
        {0x1564, 0x2ac10493}, // c.addi4spn x9, sp, 684
        {0x58ec, 0x0744a583}, // c.lw x11, 116(x9)
        {0xd8ec, 0x06b4aa23}, // c.sw x11, 116(x9)
        {0x1281, 0xfe028293}, // c.addi x5, -32
        {0x25ad, 0x66a000ef}, // c.jal +1642
        {0x52fd, 0xfff00293}, // c.li x5, -1
        {0x7101, 0xe0010113}, // c.addi16sp sp, -512
        {0x616d, 0x0f010113}, // c.addi16sp sp, 240
        {0x7281, 0xfffe02b7}, // c.lui x5, 0xfffe0
        {0x817d, 0x01f55513}, // c.srli x10, 31
        {0x857d, 0x41f55513}, // c.srai x10, 31
        {0x9901, 0xfe057513}, // c.andi x10, -32
        {0x8d0d, 0x40b50533}, // c.sub x10, x11
        {0x8d2d, 0x00b54533}, // c.xor x10, x11
        {0x8d4d, 0x00b56533}, // c.or x10, x11
        {0x8d6d, 0x00b57533}, // c.and x10, x11
        {0xb001, 0x801ff06f}, // c.j -2048
        {0xd001, 0xf00400e3}, // c.beqz x8, -256
        {0xecb5, 0x06049e63}, // c.bnez x9, +124
        {0x02fe, 0x01f29293}, // c.slli x5, 31
        {0x529a, 0x0a412283}, // c.lwsp x5, 164(sp)
        {0x8282, 0x00028067}, // c.jr x5
        {0x829a, 0x006002b3}, // c.mv x5, x6
        {0x9002, 0x00100073}, // c.ebreak
        {0x9282, 0x000280e7}, // c.jalr x5
        {0x929a, 0x006282b3}, // c.add x5, x6
        {0xd69e, 0x06712623}, // c.swsp x7, 108(sp)
    };
    for (const auto& c : cases) {
        const auto decoded = decodeCompressed(c.word);
        const auto expected = decodeWord(c.expanded);
        check(decoded.t != InstructionBase::Invalid && decoded.inst == c.expanded &&
                  decoded.t == expected.t && decoded.opcode == expected.opcode &&
                  decoded.rd == expected.rd && decoded.rs1 == expected.rs1 && decoded.rs2 == expected.rs2 &&
                  decoded.funct3 == expected.funct3 && decoded.funct7 == expected.funct7 &&
                  decoded.imm == expected.imm && decoded.mnemonic() == expected.mnemonic(),
              "incorrect RV32C expansion", c.word);
    }

    constexpr std::uint16_t hints[] = {
        0x0001, 0x007d, 0x0281, 0x4005, 0x6005, // C.NOP, C.ADDI, C.LI, C.LUI
        0x8101, 0x8501, 0x0282, 0x007e,          // C.SRLI, C.SRAI, C.SLLI
        0x8006, 0x901e,                          // C.MV, C.ADD to x0
    };
    for (const auto word : hints) {
        const auto decoded = decodeCompressed(word);
        check(decoded.t == InstructionBase::I && decoded.inst == 0x00000013 && decoded.mnemonic() == "nop",
              "RV32C HINT is not a NOP", word);
    }

    constexpr std::uint16_t illegal[] = {
        0x0000, 0x0004, 0x6101, 0x6281, 0x6001, 0x4002, 0x8002, // Zero immediates / reserved x0
        0x9001, 0x9401, 0x1002, 0x1282, 0x9c01, 0x9c21, 0x9c41, // RV32 shifts and RV64 CA encodings
        0x2000, 0x6000, 0xa000, 0xe000, 0x2002, 0x6002, 0xa002, 0xe002, // FP / other XLEN
        0xffff, // Not a 16-bit instruction
    };
    for (const auto word : illegal) {
        check(decodeCompressed(word).t == InstructionBase::Invalid, "accepted illegal RV32C encoding", word);
    }
}

void multiplyDivide() {
    constexpr std::string_view mnemonics[] = {"mul", "mulh", "mulhsu", "mulhu", "div", "divu", "rem", "remu"};
    constexpr struct {
        Immediate lhs, rhs;
        Immediate result[8];
    } operands[] = {
        {0x80000000, 0xffffffff, {0x80000000, 0, 0x80000000, 0x7fffffff, 0x80000000, 0, 0, 0x80000000}},
        {0xfffffff9, 3, {0xffffffeb, 0xffffffff, 0xffffffff, 2, 0xfffffffe, 0x55555553, 0xffffffff, 0}},
        {0x87654321, 0, {0, 0, 0, 0, 0xffffffff, 0xffffffff, 0x87654321, 0x87654321}},
    };

    ALU alu;
    for (unsigned funct3 = 0; funct3 < 8; ++funct3) {
        const Instruction word = 0x02628233 | (funct3 << 12); // x4, x5, x6; funct7=1
        const auto decoded = decodeWord(word, true);
        check(decoded.t == InstructionBase::R && decoded.mnemonic() == mnemonics[funct3] &&
                  decoded.inst == word && decoded.rd == 4 && decoded.rs1 == 5 && decoded.rs2 == 6,
              "incorrect RV32M decode", word);
        check(decodeWord(word).t == InstructionBase::Invalid, "RV32I accepted RV32M", word);
        check(decodeWord(word | (1u << 26), true).t == InstructionBase::Invalid,
              "RV32IM accepted an unsupported funct7", word);
        for (const auto& o : operands) {
            check(alu.get_r(decoded.opcode, decoded.funct3, o.lhs, o.rhs, decoded.funct7) == o.result[funct3],
                  "incorrect RV32M result", word);
        }
    }
    constexpr Instruction sub = 0x40628233;
    check(decodeWord(sub).mnemonic() == "sub" && decodeWord(sub, true).mnemonic() == "sub",
          "RV32M opt-in changed RV32I SUB", sub);
}

} // namespace

int main() {
    compressed();
    multiplyDivide();
}
