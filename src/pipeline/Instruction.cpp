// Adapted from Alex Chi's Pipeline/Fetch.cpp and Instruction.hpp (MIT).
#include "Instruction.hpp"

namespace step::pipeline {

InstructionBase decodeWord(Instruction word) {
    const auto opcode = word & 0x7f;
    const auto f3 = (word >> 12) & 7;
    const auto f7 = word >> 25;
    switch (opcode) {
        case 0x33:
            if (f7 == 0 || (f7 == 0x20 && (f3 == 0 || f3 == 5))) return InstructionR(word);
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

std::string_view InstructionBase::mnemonic() const {
    static constexpr std::string_view r[] = {"add", "sll", "slt", "sltu", "xor", "srl", "or", "and"};
    static constexpr std::string_view i[] = {"addi", "slli", "slti", "sltiu", "xori", "srli", "ori", "andi"};
    static constexpr std::string_view l[] = {"lb", "lh", "lw", "", "lbu", "lhu"};
    static constexpr std::string_view s[] = {"sb", "sh", "sw"};
    static constexpr std::string_view b[] = {"beq", "bne", "", "", "blt", "bge", "bltu", "bgeu"};
    switch (opcode) {
        case 0x33:
            if (funct7 != 0) return funct3 == 0 ? "sub" : "sra";
            return r[funct3];
        case 0x13:
            if (inst == 0x00000013) return "nop";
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
