// Adapted from Alex Chi's Pipeline/Fetch.cpp and Instruction.hpp (MIT).
#include "Instruction.hpp"

namespace step::pipeline {
namespace {

constexpr Instruction nop = 0x00000013;

constexpr Instruction bits(Instruction word, unsigned hi, unsigned lo) {
    return (word >> lo) & ((1u << (hi - lo + 1)) - 1u);
}

constexpr Instruction signExtend(Instruction value, unsigned width) {
    const auto sign = Instruction{1} << (width - 1);
    return (value ^ sign) - sign;
}

constexpr Instruction encodeI(unsigned opcode, unsigned rd, unsigned f3, unsigned rs1, Instruction imm) {
    return opcode | (rd << 7) | (f3 << 12) | (rs1 << 15) | ((imm & 0xfff) << 20);
}

constexpr Instruction encodeR(unsigned rd, unsigned f3, unsigned rs1, unsigned rs2, unsigned f7 = 0) {
    return 0x33 | (rd << 7) | (f3 << 12) | (rs1 << 15) | (rs2 << 20) | (f7 << 25);
}

constexpr Instruction encodeSw(unsigned rs1, unsigned rs2, Instruction offset) {
    return 0x2023 | (rs1 << 15) | (rs2 << 20) | (bits(offset, 4, 0) << 7) | (bits(offset, 11, 5) << 25);
}

constexpr Instruction encodeBranchZero(unsigned f3, unsigned rs1, Instruction offset) {
    return 0x63 | (f3 << 12) | (rs1 << 15) | (bits(offset, 4, 1) << 8) | (bits(offset, 11, 11) << 7) |
           (bits(offset, 10, 5) << 25) | (bits(offset, 12, 12) << 31);
}

constexpr Instruction encodeJal(unsigned rd, Instruction offset) {
    return 0x6f | (rd << 7) | (bits(offset, 19, 12) << 12) | (bits(offset, 11, 11) << 20) |
           (bits(offset, 10, 1) << 21) | (bits(offset, 20, 20) << 31);
}

// Zero is a sentinel: no legal expansion has a zero opcode.
Instruction expandCompressed(Instruction w) {
    const auto f3 = bits(w, 15, 13);
    const auto rd = bits(w, 11, 7);
    const auto rs2 = bits(w, 6, 2);
    const auto rs1Prime = 8 + bits(w, 9, 7);
    const auto rs2Prime = 8 + bits(w, 4, 2);
    const auto bit12 = bits(w, 12, 12);
    const auto ci = signExtend((bit12 << 5) | rs2, 6);

    switch (w & 3u) {
        case 0: // CIW, CL, CS
            switch (f3) {
                case 0: { // C.ADDI4SPN
                    const auto offset = (bits(w, 10, 7) << 6) | (bits(w, 12, 11) << 4) |
                                        (bits(w, 5, 5) << 3) | (bits(w, 6, 6) << 2);
                    return offset == 0 ? 0 : encodeI(0x13, rs2Prime, 0, 2, offset);
                }
                case 2: // C.LW
                case 6: { // C.SW
                    const auto offset = (bits(w, 5, 5) << 6) | (bits(w, 12, 10) << 3) | (bits(w, 6, 6) << 2);
                    return f3 == 2 ? encodeI(0x03, rs2Prime, 2, rs1Prime, offset)
                                   : encodeSw(rs1Prime, rs2Prime, offset);
                }
                default: return 0;
            }
        case 1: // CI, CJ, CB, CA
            switch (f3) {
                case 0: // C.ADDI / C.NOP
                    return rd == 0 || ci == 0 ? nop : encodeI(0x13, rd, 0, rd, ci);
                case 1: // C.JAL (RV32)
                case 5: { // C.J
                    const auto offset = (bit12 << 11) | (bits(w, 8, 8) << 10) | (bits(w, 10, 9) << 8) |
                                        (bits(w, 6, 6) << 7) | (bits(w, 7, 7) << 6) | (bits(w, 2, 2) << 5) |
                                        (bits(w, 11, 11) << 4) | (bits(w, 5, 3) << 1);
                    return encodeJal(f3 == 1 ? 1 : 0, signExtend(offset, 12));
                }
                case 2: // C.LI
                    return rd == 0 ? nop : encodeI(0x13, rd, 0, 0, ci);
                case 3:
                    if (ci == 0) return 0; // Reserved for both C.ADDI16SP and C.LUI.
                    if (rd == 2) { // C.ADDI16SP
                        const auto offset = (bit12 << 9) | (bits(w, 4, 3) << 7) | (bits(w, 5, 5) << 6) |
                                            (bits(w, 2, 2) << 5) | (bits(w, 6, 6) << 4);
                        return encodeI(0x13, 2, 0, 2, signExtend(offset, 10));
                    }
                    return rd == 0 ? nop : (ci << 12) | (rd << 7) | 0x37; // C.LUI
                case 4: {
                    const auto op = bits(w, 11, 10);
                    if (op < 2) { // C.SRLI / C.SRAI
                        if (bit12 != 0) return 0; // RV32 shamt[5]=1 is custom, not a HINT.
                        return rs2 == 0 ? nop : encodeI(0x13, rs1Prime, 5, rs1Prime, rs2 | (op << 10));
                    }
                    if (op == 2) return encodeI(0x13, rs1Prime, 7, rs1Prime, ci); // C.ANDI
                    if (bit12 != 0) return 0; // RV64 C.SUBW / C.ADDW or other extensions.
                    constexpr unsigned funct3[] = {0, 4, 6, 7}; // C.SUB / C.XOR / C.OR / C.AND
                    const auto alu = bits(w, 6, 5);
                    return encodeR(rs1Prime, funct3[alu], rs1Prime, rs2Prime, alu == 0 ? 0x20 : 0);
                }
                case 6: // C.BEQZ
                case 7: { // C.BNEZ
                    const auto offset = (bit12 << 8) | (bits(w, 6, 5) << 6) | (bits(w, 2, 2) << 5) |
                                        (bits(w, 11, 10) << 3) | (bits(w, 4, 3) << 1);
                    return encodeBranchZero(f3 - 6, rs1Prime, signExtend(offset, 9));
                }
                default: return 0;
            }
        case 2: // CI, CR, CSS
            switch (f3) {
                case 0: // C.SLLI
                    if (bit12 != 0) return 0;
                    return rd == 0 || rs2 == 0 ? nop : encodeI(0x13, rd, 1, rd, rs2);
                case 2: { // C.LWSP
                    const auto offset = (bits(w, 3, 2) << 6) | (bit12 << 5) | (bits(w, 6, 4) << 2);
                    return rd == 0 ? 0 : encodeI(0x03, rd, 2, 2, offset);
                }
                case 4:
                    if (rs2 == 0) {
                        if (rd == 0) return bit12 == 0 ? 0 : 0x00100073; // Reserved / C.EBREAK
                        return encodeI(0x67, bit12, 0, rd, 0); // C.JR / C.JALR
                    }
                    return rd == 0 ? nop : encodeR(rd, 0, bit12 == 0 ? 0 : rd, rs2); // C.MV / C.ADD
                case 6: { // C.SWSP
                    const auto offset = (bits(w, 8, 7) << 6) | (bits(w, 12, 9) << 2);
                    return encodeSw(2, rs2, offset);
                }
                default: return 0;
            }
        default: return 0; // Low bits 11 identify a parcel of a longer instruction.
    }
}

}  // namespace

InstructionBase decodeWord(Instruction word, bool allowM) {
    const auto opcode = word & 0x7f;
    const auto f3 = (word >> 12) & 7;
    const auto f7 = word >> 25;
    switch (opcode) {
        case 0x33:
            if (f7 == 0 || (f7 == 0x20 && (f3 == 0 || f3 == 5)) || (allowM && f7 == 1))
                return InstructionR(word);
            break;
        case 0x13:
            if (f3 == 1 && f7 != 0) break;
            if (f3 == 5 && f7 != 0 && f7 != 0x20) break;
            return InstructionI(word);
        case 0x03:
            if (f3 <= 2 || f3 == 4 || f3 == 5) return InstructionI(word);
            break;
        case 0x23:
            if (f3 <= 2) return InstructionS(word);
            break;
        case 0x63:
            if (f3 <= 1 || f3 >= 4) return InstructionB(word);
            break;
        case 0x67:
            if (f3 == 0) return InstructionI(word);
            break;
        case 0x6f: return InstructionJ(word);
        case 0x17:
        case 0x37: return InstructionU(word);
        default: break;
    }
    InstructionBase decoded;
    decoded.inst = word;
    if (opcode == 0x0f && f3 == 0) {
        decoded.opcode = opcode;
        decoded.t = InstructionBase::Fence;
    } else if (word == 0x00000073 || word == 0x00100073) {
        decoded.opcode = opcode;
        decoded.t = InstructionBase::System;
    }
    return decoded;
}

InstructionBase decodeCompressed(std::uint16_t word) {
    const auto expanded = expandCompressed(word);
    return expanded == 0 ? InstructionBase{} : decodeWord(expanded);
}

std::string_view InstructionBase::mnemonic() const {
    static constexpr std::string_view r[] = {"add", "sll", "slt", "sltu", "xor", "srl", "or", "and"};
    static constexpr std::string_view m[] = {"mul", "mulh", "mulhsu", "mulhu", "div", "divu", "rem", "remu"};
    static constexpr std::string_view i[] = {"addi", "slli", "slti", "sltiu", "xori", "srli", "ori", "andi"};
    static constexpr std::string_view l[] = {"lb", "lh", "lw", "", "lbu", "lhu"};
    static constexpr std::string_view s[] = {"sb", "sh", "sw"};
    static constexpr std::string_view b[] = {"beq", "bne", "", "", "blt", "bge", "bltu", "bgeu"};
    switch (opcode) {
        case 0x33:
            if (funct7 == 1) return m[funct3];
            if (funct7 != 0) return funct3 == 0 ? "sub" : "sra";
            return r[funct3];
        case 0x13:
            if (inst == nop) return "nop";
            if (funct3 == 5 && (imm & 0x400u)) return "srai";
            return i[funct3];
        case 0x03: return l[funct3];
        case 0x23: return s[funct3];
        case 0x63: return b[funct3];
        case 0x67: return "jalr";
        case 0x6f: return "jal";
        case 0x17: return "auipc";
        case 0x37: return "lui";
        case 0x0f: return "fence";
        case 0x73: return inst == 0x00000073 ? "ecall" : "ebreak";
        default: return "illegal";
    }
}

}  // namespace step::pipeline
