#include "program.hpp"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using step::AssemblyError;
using step::Program;
using step::assemble;
using step::kDataBase;
using step::kMaxSegmentSize;

void check(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

std::uint32_t word(const Program& program, std::size_t pc) {
    check(pc + 4 <= program.text.size(), "short instruction word");
    std::uint32_t result = 0;
    for (unsigned i = 0; i < 4; ++i) {
        result |= std::uint32_t(program.text[pc + i]) << (8 * i);
    }
    return result;
}

void words(const Program& program, std::initializer_list<std::uint32_t> expected) {
    check(program.text.size() == 4 * expected.size(), "wrong text size");
    std::size_t pc = 0;
    for (auto value : expected) {
        if (word(program, pc) != value) {
            std::cerr << "PC 0x" << std::hex << pc << ": expected 0x" << value
                      << ", got 0x" << word(program, pc) << std::dec << '\n';
            throw std::runtime_error("wrong instruction encoding");
        }
        pc += 4;
    }
}

void fails(std::string_view source, std::uint32_t line, std::string_view message) {
    try {
        (void)assemble(source);
    } catch (const AssemblyError& error) {
        check(error.line == line, std::string("wrong error line for: ") + std::string(source));
        check(std::string_view(error.what()).find(message) != std::string_view::npos,
              std::string("unexpected diagnostic: ") + error.what());
        return;
    }
    throw std::runtime_error(std::string("expected AssemblyError for: ") + std::string(source));
}

void baseArithmetic() {
    words(assemble(R"(add a0, a1, a2
sub a0, a1, a2
sll a0, a1, a2
slt a0, a1, a2
sltu a0, a1, a2
xor a0, a1, a2
srl a0, a1, a2
sra a0, a1, a2
or a0, a1, a2
and a0, a1, a2
addi a0, a1, -2048
slti a0, a1, 2047
sltiu a0, a1, -1
xori a0, a1, 0x7e
ori a0, a1, 1
andi a0, a1, 2
slli a0, a1, 31
srli a0, a1, 30
srai a0, a1, 31
lui a0, 0xfffff
auipc a0, 0x12345
ecall
ebreak
nop
fence
fence rw, io
fence 0, w
)"), {
        0x00c58533, 0x40c58533, 0x00c59533, 0x00c5a533, 0x00c5b533,
        0x00c5c533, 0x00c5d533, 0x40c5d533, 0x00c5e533, 0x00c5f533,
        0x80058513, 0x7ff5a513, 0xfff5b513, 0x07e5c513, 0x0015e513,
        0x0025f513, 0x01f59513, 0x01e5d513, 0x41f5d513,
        0xfffff537, 0x12345517, 0x00000073, 0x00100073, 0x00000013,
        0x0ff0000f, 0x03c0000f, 0x0010000f,
    });
}

void memoryAndControl() {
    words(assemble(R"(start: lb s0, -1(sp)
lh fp, 8 ( sp )
lw x8, (sp)
lbu fp, 3(sp)
lhu s0, 4(sp)
sb s0, -1(sp)
sh s0, -2048(sp)
sw s0, 2047(sp)
beq a0, a1, end
bne a0, a1, start
blt a0, a1, 4
bge a0, a1, -4
bltu a0, a1, 4094
bgeu a0, a1, -4096
end: jal start
jal zero, 1048574
jal t0, -1048576
jalr t0
jalr t0, t1
jalr t0, -4(t1)
jalr t0, t1, -4
jalr -4(t1)
)"), {
        0xfff10403, 0x00811403, 0x00012403, 0x00314403, 0x00415403,
        0xfe810fa3, 0x80811023, 0x7e812fa3,
        0x00b50c63, 0xfcb51ee3, 0x00b54263, 0xfeb55ee3, 0x7eb56fe3,
        0x80b57063, 0xfc9ff0ef, 0x7ffff06f, 0x800002ef,
        0x000280e7, 0x000302e7, 0xffc302e7, 0xffc302e7, 0xffc300e7,
    });
}

void singleWordPseudos() {
    words(assemble(R"(mv a0,a1
not a0,a1
neg a0,a1
seqz a0,a1
snez a0,a1
sltz a0,a1
sgtz a0,a1
beqz a1,8
bnez a1,8
blez a1,8
bgez a1,8
bltz a1,8
bgtz a1,8
bgt a0,a1,8
ble a0,a1,8
bgtu a0,a1,8
bleu a0,a1,8
j 8
jr a1
ret
)"), {
        0x00058513, 0xfff5c513, 0x40b00533, 0x0015b513, 0x00b03533,
        0x0005a533, 0x00b02533, 0x00058463, 0x00059463, 0x00b05463,
        0x0005d463, 0x0005c463, 0x00b04463, 0x00a5c463, 0x00a5d463,
        0x00a5e463, 0x00a5f463, 0x0080006f, 0x00058067, 0x00008067,
    });
}

void expansionAndRelocations() {
    const auto program = assemble("li a0, 2047\n"
                                  "li a0, 2048 # round high up\n"
                                  "li a0, -2049\n"
                                  "li a0, 0xffffffff\n"
                                  "li a0, 0x7fffffff\n"
                                  "li a0, 0x80000000\n"
                                  ".globl _start\n"
                                  "_start: la t0, payload\n"
                                  "call end\n"
                                  "lui t1, %hi(payload)\n"
                                  "lw t1, %lo(payload)(t1)\n"
                                  "end: call _start\n"
                                  ".data\n.space 0x800\npayload: .word _start + 4\n");
    words(program, {
        0x7ff00513, 0x00001537, 0x80050513, 0xfffff537, 0x7ff50513,
        0xfff00513, 0x80000537, 0xfff50513, 0x80000537, 0x00050513,
        0x10000297, 0x7d828293, 0x00000097, 0x010080e7, 0x10001337,
        0x80032303, 0x00000097, 0xfe8080e7,
    });
    check(program.entry == 40, "_start must select the entry point");
    check(program.symbols.at("end") == 64 && program.symbols.at("payload") == kDataBase + 0x800,
          "labels must reflect expanded instructions and segment bases");
    for (const auto pc : {4u, 8u}) {
        const auto& location = program.sourceMap.at(pc);
        check(location.line == 2 && location.text == "li a0, 2048 # round high up",
              "both li words must retain the original source location");
    }
    for (const auto pc : {40u, 44u}) check(program.sourceMap.at(pc).line == 8, "la source line");
    for (const auto pc : {48u, 52u}) check(program.sourceMap.at(pc).line == 9, "call source line");
    check(program.data.size() == 0x804 && program.data[0x800] == 44 &&
          program.data[0x801] == 0 && program.data[0x803] == 0, "absolute symbol data");
}

void layoutAndComments() {
    const auto program = assemble(R"(.data
prefix: .byte 255, -128
.align 2
ints: .half 0x1234, -2
.word 0x12345678
.asciz "#///*x*/", "\"\\\n\t\101\x42"
.string ""
.space 3, 0x5a
.text
.byte 1
/* block comment
still a comment */ .align 3
/* before */ first:/* inline */ alias: nop // end
.data
suffix: .byte 7
.text
.align 4
ret
)");
    check(program.data == std::vector<std::uint8_t>({
        255, 128, 0, 0, 0x34, 0x12, 0xfe, 0xff, 0x78, 0x56, 0x34, 0x12,
        '#', '/', '/', '/', '*', 'x', '*', '/', 0, '"', '\\', '\n', '\t', 'A', 'B', 0,
        0, 0x5a, 0x5a, 0x5a, 7,
    }), "wrong little-endian data, string escaping, or fill");
    check(program.entry == 8 && program.symbols.at("first") == 8 &&
          program.symbols.at("alias") == 8 && program.symbols.at("ints") == kDataBase + 4 &&
          program.symbols.at("suffix") == kDataBase + 32, "segment offsets or fallback entry");
    words(program, {0x00000001, 0x00000013, 0x00000013, 0x00000013, 0x00008067});
    check(program.sourceMap.at(8).line == 13 && program.sourceMap.at(16).line == 18,
          "source lines across block comments and sections");
    check(program.sourceMap.size() == 2, "only explicit instruction words should be source-mapped");
    words(assemble(".word 0x00008067\n"), {0x00008067});
    words(assemble(".data\n_start: .byte 0\n.text\n.word 0\nnop\n"), {0, 0x00000013});
    check(assemble(".data\n_start: .byte 0\n.text\n.word 0\nnop\n").entry == 4,
          "data _start must not override first instruction");
    check(assemble("nop\r\n").sourceMap.at(0).text == "nop", "CRLF source text");
    const auto bounded = assemble("nop\n.data\n.space 1048576\n");
    check(bounded.data.size() == kMaxSegmentSize, "exact segment bound should be accepted");
}

void diagnostics() {
    fails("\n# comment\n", 1, "no executable text");
    fails(".data\n.word 1\n", 1, "no executable text");
    fails(".text\n.data\nnop\n", 3, "text section");
    fails("foo: nop\nfoo: ret\n", 2, "duplicate symbol");
    fails("nop\nj missing\n", 2, "undefined symbol");
    fails("nop\n.data\n.word absent\n", 3, "undefined symbol");
    fails("\nla t0, %wat(foo)\n", 2, "expression");
    fails("add x32, x0, x0\n", 1, "register");
    fails("add x1,,x2\n", 1, "empty operand");
    fails("add x1, x2\n", 1, "expects");
    fails("addi x1,x2,2048\n", 1, "12-bit");
    fails("addi x1,x2,42junk\n", 1, "integer");
    fails("li a0,-2147483649\n", 1, "32-bit");
    fails("li a0,0x100000000\n", 1, "32-bit");
    fails("slli x1,x2,32\n", 1, "shift amount");
    fails("lui x1,0x100000\n", 1, "20-bit");
    fails("lw x1,4(x2\n", 1, "parenthesis");
    fails("lw x1,4(x2)junk\n", 1, "memory operand");
    fails("beq x0,x0,2+4094\n", 1, "branch displacement");
    fails("j 3\n", 1, "even");
    fails("jal ra,1048576\n", 1, "jump displacement");
    fails("call 2147483648\n", 1, "32-bit");
    fails("fence rr, w\n", 1, "fence mask");
    fails("fence.i\n", 1, "unknown instruction");
    fails("nop\n.data\n.byte -129\n", 3, "8-bit");
    fails("nop\n.data\n.half 65536\n", 3, "16-bit");
    fails("nop\n.data\n.space 1048577\n", 3, "segment size");
    fails(".space 1048576\nnop\n", 2, "segment size");
    fails(".space 4\n.align 21\nnop\n", 2, "segment size");
    fails(".align -1\nnop\n", 1, "alignment power");
    fails("nop\n.data\n.align 29\n", 3, "segment size");
    fails(".byte 0\n_start: .byte 0\n.align 2\nnop\n", 2, "_start");
    fails(".byte 1\nnop\n", 2, "4-byte aligned");
    fails("nop\n_start:\n", 2, "_start");
    fails("nop\n.data\n.asciz \"no end\n", 3, "unterminated string");
    fails("nop\n.data\n.string \"bad\\q\"\n", 3, "escape");
    fails("nop\n/* no end\n", 2, "unterminated block comment");
    fails(".not_a_directive\nnop\n", 1, "unknown directive");
}

}  // namespace

int main() {
    try {
        baseArithmetic();
        memoryAndControl();
        singleWordPseudos();
        expansionAndRelocations();
        layoutAndComments();
        diagnostics();
    } catch (const std::exception& error) {
        std::cerr << "assembler tests: " << error.what() << '\n';
        return 1;
    }
    std::cout << "assembler tests passed\n";
}
