//
// Created by Alex Chi on 2019-07-01.
//

#include "ALU.h"

namespace step::pipeline {
namespace {

bool signedLess(Immediate a, Immediate b) {
    return (a ^ 0x80000000u) < (b ^ 0x80000000u);
}

Immediate arithmeticRight(Immediate value, unsigned shift) {
    shift &= 31u;
    return (value >> shift) | ((value & 0x80000000u) ? ~(0xffffffffu >> shift) : 0u);
}

}  // namespace

Immediate ALU::get_i(unsigned opcode, unsigned funct3, Immediate op1, Immediate imm) {
    if (opcode == 0b11) return op1 + imm; // Load address
    if (opcode == 0b1100111) {
        // JALR
        return (op1 + imm) & ~1u;
    }
    if (opcode == OP_IMM) {
        switch (funct3) {
            case 0b000: // ADDI
                return imm + op1;
            case 0b010: // SLTI
                return signedLess(op1, imm);
            case 0b011: // SLTIU
                if (op1 < imm) return 1;
                else return 0;
            case 0b100: // XORI
                return op1 ^ imm;
            case 0b110: // ORI
                return op1 | imm;
            case 0b111: // ANDI
                return op1 & imm;
            case 0b001: // SLLI
                return op1 << (imm & (unsigned) 0x1f);
            case 0b101:
                if (imm & (1u << 10)) // SRAI
                    return arithmeticRight(op1, imm);
                else // SRLI
                    return op1 >> (imm & (unsigned) 0x1f);
            default:
                throw InvalidOperation();
        }
    }

    throw InvalidOperation();
}

Immediate ALU::get_s(unsigned opcode, unsigned funct3, Immediate op1, Immediate imm) {
    if (opcode == 0b100011) {
        switch (funct3) {
            case 0b000: // SB
            case 0b001: // SH
            case 0b010: // SW
                return op1 + imm;
            default:
                throw InvalidOperation();
        }
    }

    throw InvalidOperation();
}

bool ALU::get_b(unsigned opcode, unsigned funct3, Immediate op1, Immediate op2) {
    if (opcode == 0b1100011) {
        switch (funct3) {
            case 0b000: return op1 == op2; // BEQ
            case 0b001: return op1 != op2; // BNE
            case 0b100: return signedLess(op1, op2); // BLT
            case 0b101: return !signedLess(op1, op2); // BGE
            case 0b110: return op1 < op2; // BLTU
            case 0b111: return op1 >= op2; // BGEU
        }
    }
    throw InvalidOperation();
}

Immediate ALU::get_r(unsigned opcode, unsigned funct3, Immediate op1, Immediate op2, unsigned funct7) {
    if (opcode == OP) {
        switch (funct3) {
            case 0b000:
                if (funct7 == 0b0000000) return op1 + op2; // ADD
                if (funct7 == 0b0100000) return op1 - op2; // SUB
                break;
            case 0b001: // SLL
                return op1 << (op2 & (unsigned) 0x1f);
            case 0b010: // SLT
                return signedLess(op1, op2);
            case 0b011: // SLTU
                if (op1 < op2) return 1;
                else return 0;
            case 0b100: // XOR
                return op1 ^ op2;
            case 0b101:
                if (funct7 == 0b0000000) // SRL
                    return op1 >> (op2 & (unsigned) 0x1f);
                if (funct7 == 0b0100000) // SRA
                    return arithmeticRight(op1, op2);
                break;
            case 0b110: // OR
                return op1 | op2;
            case 0b111: // AND
                return op1 & op2;
            default:
                throw InvalidOperation();
        }
    }

    throw InvalidOperation();
}

}  // namespace step::pipeline