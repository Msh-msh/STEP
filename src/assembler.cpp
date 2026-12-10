#include "program.hpp"

#include <array>
#include <charconv>
#include <limits>
#include <optional>
#include <utility>

namespace step {
namespace {

using View = std::string_view;
using Word = std::uint32_t;
using Integer = std::int64_t;
using Bytes = std::vector<std::uint8_t>;

constexpr Word kNop = 0x00000013;
constexpr Integer kMinWord = -0x80000000LL;
constexpr Integer kMaxWord = 0xffffffffLL;

[[noreturn]] void fail(Word line, const std::string& message) {
    throw AssemblyError(line, message);
}

View trim(View text) {
    constexpr View whitespace = " \t\r\v\f";
    const auto first = text.find_first_not_of(whitespace);
    return first == View::npos ? View{} : text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

bool letter(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool digit(char c) {
    return c >= '0' && c <= '9';
}

bool symbolStart(char c) {
    return letter(c) || c == '_' || c == '.' || c == '$';
}

bool symbolTail(char c) {
    return symbolStart(c) || digit(c);
}

View symbolPrefix(View text) {
    if (text.empty() || !symbolStart(text.front())) return {};
    std::size_t end = 1;
    while (end < text.size() && symbolTail(text[end])) ++end;
    return text.substr(0, end);
}

// Keep line breaks and token separation intact, including around block comments.
std::string maskComments(View source) {
    std::string code(source);
    Word line = 1;
    Word blockLine = 0;
    bool quoted = false;
    for (std::size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        const char next = i + 1 < code.size() ? code[i + 1] : '\0';
        if (c == '\n') {
            if (quoted) fail(line, "unterminated string literal");
            ++line;
        } else if (blockLine != 0) {
            code[i] = ' ';
            if (c == '*' && next == '/') {
                code[++i] = ' ';
                blockLine = 0;
            }
        } else if (quoted) {
            if (c == '\\' && i + 1 < code.size() && next != '\n') ++i;
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == '/' && next == '*') {
            blockLine = line;
            code[i] = code[i + 1] = ' ';
            ++i;
        } else if (c == '#' || (c == '/' && next == '/')) {
            do {
                code[i++] = ' ';
            } while (i < code.size() && code[i] != '\n');
            --i;
        }
    }
    if (quoted) fail(line, "unterminated string literal");
    if (blockLine != 0) fail(blockLine, "unterminated block comment");
    return code;
}

using Operands = std::vector<View>;

Operands splitOperands(View text, Word line) {
    Operands operands;
    if (text.empty()) return operands;
    std::size_t start = 0;
    std::size_t depth = 0;
    bool quoted = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\') ++i;  // maskComments already checked that the string closes.
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')') {
            if (depth == 0) fail(line, "unmatched parenthesis");
            --depth;
        } else if (c == ',' && depth == 0) {
            const View operand = trim(text.substr(start, i - start));
            if (operand.empty()) fail(line, "empty operand");
            operands.push_back(operand);
            start = i + 1;
        }
    }
    if (depth != 0) fail(line, "unmatched parenthesis");
    const View last = trim(text.substr(start));
    if (last.empty()) fail(line, "empty operand");
    operands.push_back(last);
    return operands;
}

enum class Relocation { None, High, Low };
struct Expression {
    View symbol;
    Integer addend = 0;
    Relocation relocation = Relocation::None;
};

Integer readInteger(View digits, bool negative, Word line) {
    int radix = 10;
    if (digits.substr(0, 2) == "0x" || digits.substr(0, 2) == "0X") {
        radix = 16;
        digits.remove_prefix(2);
    }
    if (digits.empty()) fail(line, "expected an integer");
    std::uint64_t value = 0;
    const auto end = digits.data() + digits.size();
    const auto result = std::from_chars(digits.data(), end, value, radix);
    if (result.ec == std::errc::result_out_of_range) fail(line, "integer out of range");
    if (result.ptr != end || result.ec != std::errc{}) {
        fail(line, "invalid integer '" + std::string(digits) + "'");
    }
    constexpr auto max = static_cast<std::uint64_t>(std::numeric_limits<Integer>::max());
    if (value > max + negative) fail(line, "integer out of range");
    if (!negative) return static_cast<Integer>(value);
    if (value == max + 1) return std::numeric_limits<Integer>::min();
    return -static_cast<Integer>(value);
}

Integer add(Integer a, Integer b, Word line) {
    if ((b > 0 && a > std::numeric_limits<Integer>::max() - b) ||
        (b < 0 && a < std::numeric_limits<Integer>::min() - b)) {
        fail(line, "integer expression out of range");
    }
    return a + b;
}

Expression parseExpression(View text, Word line) {
    Expression expression;
    if (!text.empty() && text.front() == '%') {
        const auto open = text.find('(');
        const View name = trim(text.substr(0, open));
        if (open == View::npos || text.back() != ')' || (name != "%hi" && name != "%lo")) {
            fail(line, "invalid relocation expression '" + std::string(text) + "'");
        }
        expression.relocation = name == "%hi" ? Relocation::High : Relocation::Low;
        text = trim(text.substr(open + 1, text.size() - open - 2));
    }
    if (text.empty()) fail(line, "expected an expression");
    do {
        const bool negative = text.front() == '-';
        if (negative || text.front() == '+') text = trim(text.substr(1));
        const auto separator = text.find_first_of("+-");
        const View term = trim(text.substr(0, separator));
        if (!term.empty() && digit(term.front())) {
            expression.addend = add(expression.addend, readInteger(term, negative, line), line);
        } else if (!term.empty() && symbolPrefix(term) == term && !negative && expression.symbol.empty()) {
            expression.symbol = term;
        } else {
            fail(line, "invalid expression near '" + std::string(term) + "'");
        }
        if (separator == View::npos) break;
        text.remove_prefix(separator);
    } while (!text.empty());
    return expression;
}

Integer inRange(Integer value, Integer min, Integer max, Word line, View field) {
    if (value < min || value > max) fail(line, std::string(field) + " out of range");
    return value;
}

Integer signedWord(Integer value, Word line) {
    inRange(value, kMinWord, kMaxWord, line, "32-bit immediate");
    return value > 0x7fffffffLL ? value - 0x100000000LL : value;
}

struct SplitImmediate {
    Word high;
    Integer low;
};

SplitImmediate splitImmediate(Integer value) {
    // Taking the signed low 12 bits accounts for ADDI/JALR sign extension.
    Integer low = static_cast<Word>(value) & 0xfff;
    if (low >= 0x800) low -= 0x1000;
    return {static_cast<Word>((value - low) / 0x1000) & 0xfffff, low};
}

Integer relocate(Integer value, Relocation relocation, Word line) {
    if (relocation == Relocation::None) return value;
    const auto parts = splitImmediate(signedWord(value, line));
    return relocation == Relocation::High ? Integer(parts.high) : parts.low;
}

Integer constant(View operand, Word line) {
    const auto expression = parseExpression(operand, line);
    if (!expression.symbol.empty()) fail(line, "expected a constant expression");
    return relocate(expression.addend, expression.relocation, line);
}

Word reg(View name, Word line) {
    constexpr std::array<View, 32> abi = {
        "zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
        "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6",
    };
    if (name.size() >= 2 && name.front() == 'x') {
        Word number = 0;
        const auto end = name.data() + name.size();
        const auto result = std::from_chars(name.data() + 1, end, number);
        if (result.ec == std::errc{} && result.ptr == end && number < abi.size()) return number;
    }
    if (name == "fp") return 8;
    for (Word i = 0; i < abi.size(); ++i) {
        if (name == abi[i]) return i;
    }
    fail(line, "invalid register '" + std::string(name) + "'");
}

Word fenceMask(View text, Word line) {
    if (text == "0") return 0;
    constexpr View letters = "wroi";  // I/O/R/W from most to least significant bit.
    Word mask = 0;
    for (char c : text) {
        const auto pos = letters.find(c);
        if (pos == View::npos) fail(line, "invalid fence mask '" + std::string(text) + "'");
        const Word bit = 1u << pos;
        if (mask & bit) fail(line, "duplicate letter in fence mask");
        mask |= bit;
    }
    return mask;
}

int hexDigit(char c) {
    if (digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::size_t stringBytes(View text, Word line, Bytes* output = nullptr) {
    std::size_t size = 0;
    auto append = [&](int byte) {
        if (++size > kMaxSegmentSize) fail(line, "segment size limit exceeded");
        if (output) output->push_back(static_cast<std::uint8_t>(byte));
    };
    // Adjacent literals concatenate; each comma-separated argument gets its own NUL.
    do {
        if (text.empty() || text.front() != '"') fail(line, "expected a quoted string");
        std::size_t i = 1;
        for (; i < text.size() && text[i] != '"'; ++i) {
            int byte = static_cast<unsigned char>(text[i]);
            if (byte == '\\') {
                if (++i == text.size()) fail(line, "unterminated string escape");
                switch (text[i]) {
                case 'a': byte = '\a'; break;
                case 'b': byte = '\b'; break;
                case 'f': byte = '\f'; break;
                case 'n': byte = '\n'; break;
                case 'r': byte = '\r'; break;
                case 't': byte = '\t'; break;
                case 'v': byte = '\v'; break;
                case '\\': case '"': case '\'': byte = text[i]; break;
                case 'x': case 'X': {
                    byte = 0;
                    const auto start = i;
                    while (i + 1 < text.size() && hexDigit(text[i + 1]) >= 0) {
                        byte = 16 * byte + hexDigit(text[++i]);
                        if (byte > 255) fail(line, "hexadecimal string escape out of range");
                    }
                    if (i == start) fail(line, "expected hexadecimal digits in string escape");
                    break;
                }
                default:
                    if (text[i] < '0' || text[i] > '7') fail(line, "invalid string escape");
                    byte = text[i] - '0';
                    for (int count = 1; count < 3 && i + 1 < text.size() &&
                         text[i + 1] >= '0' && text[i + 1] <= '7'; ++count) {
                        byte = 8 * byte + (text[++i] - '0');
                    }
                    if (byte > 255) fail(line, "octal string escape out of range");
                    break;
                }
            }
            append(byte);
        }
        if (i == text.size()) fail(line, "unterminated string literal");
        text = trim(text.substr(i + 1));
    } while (!text.empty());
    append(0);
    return size;
}

void emit(Bytes& bytes, Word bits, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(bits));
        bits >>= 8;
    }
}

Word rType(Word rd, Word rs1, Word rs2, Word fn) {
    return ((fn >> 3) << 25) | (rs2 << 20) | (rs1 << 15) | ((fn & 7) << 12) | (rd << 7) | 0x33;
}

Word iType(Word opcode, Word rd, Word rs1, Word fn, Integer imm) {
    return ((static_cast<Word>(imm) & 0xfff) << 20) | (rs1 << 15) | (fn << 12) | (rd << 7) | opcode;
}

Word sType(Word rs1, Word rs2, Word fn, Integer imm) {
    const Word bits = static_cast<Word>(imm) & 0xfff;
    return ((bits >> 5) << 25) | (rs2 << 20) | (rs1 << 15) | (fn << 12) | ((bits & 31) << 7) | 0x23;
}

Word bType(Word rs1, Word rs2, Word fn, Integer imm, Word line) {
    inRange(imm, -4096, 4094, line, "branch displacement");
    if (imm % 2 != 0) fail(line, "branch displacement must be even");
    const Word bits = static_cast<Word>(imm);
    return ((bits & 0x1000) << 19) | ((bits & 0x7e0) << 20) | (rs2 << 20) | (rs1 << 15) |
           (fn << 12) | ((bits & 0x1e) << 7) | ((bits & 0x800) >> 4) | 0x63;
}

Word uType(Word opcode, Word rd, Word imm) {
    return (imm << 12) | (rd << 7) | opcode;
}

Word jType(Word rd, Integer imm, Word line) {
    inRange(imm, -1048576, 1048574, line, "jump displacement");
    if (imm % 2 != 0) fail(line, "jump displacement must be even");
    const Word bits = static_cast<Word>(imm);
    return ((bits & 0x100000) << 11) | ((bits & 0x7fe) << 20) | ((bits & 0x800) << 9) |
           (bits & 0xff000) | (rd << 7) | 0x6f;
}

enum class Kind {
    R, I, Shift, Load, Store, Branch, Upper, Fixed, Fence, Jal, Jalr,
    UnaryI, UnaryR, ZeroBranch, SwapBranch, J, Jr, Li, La, Call,
    Values, Strings, Space, Align,
};

struct Operation {
    View name;
    Kind kind;
    Word code = 0;  // funct3, packed function/operand fields, opcode, or data width.
};

constexpr Operation kInstructions[] = {
    {"add", Kind::R, 0}, {"sub", Kind::R, 0x100}, {"sll", Kind::R, 1}, {"slt", Kind::R, 2},
    {"sltu", Kind::R, 3}, {"xor", Kind::R, 4}, {"srl", Kind::R, 5}, {"sra", Kind::R, 0x105},
    {"or", Kind::R, 6}, {"and", Kind::R, 7}, {"addi", Kind::I, 0}, {"slti", Kind::I, 2},
    {"sltiu", Kind::I, 3}, {"xori", Kind::I, 4}, {"ori", Kind::I, 6}, {"andi", Kind::I, 7},
    {"slli", Kind::Shift, 1}, {"srli", Kind::Shift, 5}, {"srai", Kind::Shift, 0x405},
    {"lb", Kind::Load, 0}, {"lh", Kind::Load, 1}, {"lw", Kind::Load, 2}, {"lbu", Kind::Load, 4},
    {"lhu", Kind::Load, 5}, {"sb", Kind::Store, 0}, {"sh", Kind::Store, 1}, {"sw", Kind::Store, 2},
    {"beq", Kind::Branch, 0}, {"bne", Kind::Branch, 1}, {"blt", Kind::Branch, 4}, {"bge", Kind::Branch, 5},
    {"bltu", Kind::Branch, 6}, {"bgeu", Kind::Branch, 7}, {"lui", Kind::Upper, 0x37}, {"auipc", Kind::Upper, 0x17},
    {"ecall", Kind::Fixed, 0x73}, {"ebreak", Kind::Fixed, 0x100073}, {"nop", Kind::Fixed, kNop},
    {"fence", Kind::Fence}, {"jal", Kind::Jal}, {"jalr", Kind::Jalr},
    // Unary I-type: imm[11:0] above funct3. Unary R-type/zero-branch: bit 0 swaps source registers.
    {"mv", Kind::UnaryI, 0}, {"not", Kind::UnaryI, (0xfff << 3) | 4}, {"seqz", Kind::UnaryI, (1 << 3) | 3},
    {"neg", Kind::UnaryR, (0x100 << 1) | 1}, {"snez", Kind::UnaryR, (3 << 1) | 1},
    {"sltz", Kind::UnaryR, 2 << 1}, {"sgtz", Kind::UnaryR, (2 << 1) | 1},
    {"beqz", Kind::ZeroBranch, 0}, {"bnez", Kind::ZeroBranch, 1 << 1}, {"blez", Kind::ZeroBranch, (5 << 1) | 1},
    {"bgez", Kind::ZeroBranch, 5 << 1}, {"bltz", Kind::ZeroBranch, 4 << 1}, {"bgtz", Kind::ZeroBranch, (4 << 1) | 1},
    {"bgt", Kind::SwapBranch, 4}, {"ble", Kind::SwapBranch, 5}, {"bgtu", Kind::SwapBranch, 6}, {"bleu", Kind::SwapBranch, 7},
    {"j", Kind::J}, {"jr", Kind::Jr}, {"ret", Kind::Fixed, 0x8067},
    {"li", Kind::Li}, {"la", Kind::La}, {"call", Kind::Call},
};

constexpr Operation kDirectives[] = {
    {".byte", Kind::Values, 1}, {".half", Kind::Values, 2}, {".word", Kind::Values, 4},
    {".asciz", Kind::Strings}, {".string", Kind::Strings}, {".space", Kind::Space}, {".align", Kind::Align},
};

struct Statement {
    const Operation& op;
    Operands args;
    Word line;
    View source;
    bool inText;
    Word offset;
    Word size = 0;
};

void expect(const Statement& s, std::size_t min, std::size_t max) {
    if (s.args.size() < min || s.args.size() > max) {
        const auto count = (min == max ? std::to_string(min) : std::to_string(min) + " to " + std::to_string(max));
        fail(s.line, std::string(s.op.name) + " expects " + count + " operand(s)");
    }
}

void expect(const Statement& s, std::size_t count) {
    expect(s, count, count);
}

class Assembler {
public:
    explicit Assembler(View source) : source_(source), code_(maskComments(source)) {}

    Program assemble() {
        layout();
        program_.text.reserve(textSize_);
        program_.data.reserve(dataSize_);
        for (const auto& statement : statements_) encode(statement);
        chooseEntry();
        return std::move(program_);
    }

private:
    View source_;
    std::string code_;
    Program program_;
    std::vector<Statement> statements_;
    bool inText_ = true;
    Word textSize_ = 0;
    Word dataSize_ = 0;
    std::optional<Word> firstInstruction_;
    std::optional<Word> startLine_;
    bool hasRawText_ = false;

    void layout() {
        const View code(code_);
        Word line = 1;
        for (std::size_t start = 0; start < code.size(); ++line) {
            auto end = code.find('\n', start);
            if (end == View::npos) end = code.size();
            View original = source_.substr(start, end - start);
            if (!original.empty() && original.back() == '\r') original.remove_suffix(1);
            layoutLine(trim(code.substr(start, end - start)), line, original);
            if (end == code.size()) break;
            start = end + 1;
        }
    }

    void layoutLine(View code, Word line, View original) {
        Word& offset = inText_ ? textSize_ : dataSize_;
        while (!code.empty()) {
            const auto colon = trim(code.substr(symbolPrefix(code).size()));
            if (colon.empty() || colon.front() != ':') break;
            const View name = symbolPrefix(code);
            if (name.empty() || name == ".") fail(line, "invalid label name");
            if (!program_.symbols.emplace(std::string(name), offset + (inText_ ? 0 : kDataBase)).second) {
                fail(line, "duplicate symbol '" + std::string(name) + "'");
            }
            if (inText_ && name == "_start") startLine_ = line;
            code = trim(colon.substr(1));
        }
        if (code.empty()) return;
        const auto end = code.find_first_of(" \t\r\v\f");
        const View name = code.substr(0, end);
        const View tail = end == View::npos ? View{} : trim(code.substr(end));
        if (name == ".text" || name == ".data") {
            if (!tail.empty()) fail(line, std::string(name) + " takes no operands");
            inText_ = name == ".text";
            return;
        }
        if (name == ".globl" || name == ".global") {
            const auto args = splitOperands(tail, line);
            if (args.empty()) fail(line, std::string(name) + " expects a symbol");
            for (View symbol : args) {
                if (symbolPrefix(symbol) != symbol || symbol == ".") fail(line, "invalid global symbol '" + std::string(symbol) + "'");
            }
            return;
        }
        const bool directive = name.front() == '.';
        const Operation* op = nullptr;
        if (directive) {
            for (const auto& candidate : kDirectives) if (candidate.name == name) { op = &candidate; break; }
        } else {
            for (const auto& candidate : kInstructions) if (candidate.name == name) { op = &candidate; break; }
        }
        if (!op) fail(line, std::string(directive ? "unknown directive '" : "unknown instruction '") + std::string(name) + "'");
        Statement s{*op, splitOperands(tail, line), line, original, inText_, offset};
        switch (op->kind) {
        case Kind::Values:
            if (s.args.empty()) fail(line, std::string(name) + " expects at least one operand");
            if (s.args.size() > (kMaxSegmentSize - offset) / op->code) fail(line, "segment size limit exceeded");
            s.size = static_cast<Word>(s.args.size()) * op->code;
            hasRawText_ |= inText_;
            break;
        case Kind::Strings:
            if (s.args.empty()) fail(line, std::string(name) + " expects at least one string");
            for (auto arg : s.args) {
                const auto count = stringBytes(arg, line);
                if (count > kMaxSegmentSize - offset - s.size) fail(line, "segment size limit exceeded");
                s.size += static_cast<Word>(count);
            }
            hasRawText_ |= inText_;
            break;
        case Kind::Space:
            expect(s, 1, 2);
            s.size = static_cast<Word>(inRange(constant(s.args[0], line), 0, kMaxSegmentSize, line, "segment size for .space"));
            break;
        case Kind::Align: {
            expect(s, 1);
            const auto power = inRange(constant(s.args[0], line), 0, 31, line, "alignment power");
            const Word mask = (1u << power) - 1;
            const Word address = offset + (inText_ ? 0 : kDataBase);
            s.size = (0u - address) & mask;
            break;
        }
        default:
            if (!inText_) fail(line, "instructions must be in the text section");
            if (offset % 4 != 0) fail(line, "instruction address must be 4-byte aligned");
            if (!firstInstruction_) firstInstruction_ = offset;
            s.size = 4;
            if (op->kind == Kind::Li) {
                expect(s, 2);
                const auto imm = parseExpression(s.args[1], line);
                if (!imm.symbol.empty()) {
                    s.size = 8;  // Symbol values must not change layout during pass two.
                } else {
                    const Integer value = signedWord(relocate(imm.addend, imm.relocation, line), line);
                    if (value < -2048 || value > 2047) s.size = 8;
                }
            } else if (op->kind == Kind::La || op->kind == Kind::Call) {
                s.size = 8;
            }
        }
        if (s.size > kMaxSegmentSize - offset) fail(line, "segment size limit exceeded");
        offset += s.size;
        statements_.push_back(std::move(s));
    }

    void chooseEntry() {
        if (startLine_) {
            const Word address = program_.symbols.at("_start");
            if (address % 4 != 0 || address + 4 > textSize_) {
                fail(*startLine_, "_start must address a complete, 4-byte aligned text word");
            }
            program_.entry = address;
        } else if (firstInstruction_) {
            program_.entry = *firstInstruction_;
        } else if (!hasRawText_ || textSize_ < 4 || textSize_ % 4 != 0) {
            fail(1, "no executable text (expected an instruction or word-sized raw text)");
        }
    }

    Integer value(View operand, Word line, std::optional<Word> pc = std::nullopt) const {
        const auto expression = parseExpression(operand, line);
        Integer result = expression.addend;
        if (pc && expression.relocation != Relocation::None) fail(line, "unexpected relocation in PC-relative expression");
        if (!expression.symbol.empty()) {
            const auto found = program_.symbols.find(std::string(expression.symbol));
            if (found == program_.symbols.end()) fail(line, "undefined symbol '" + std::string(expression.symbol) + "'");
            // Subtract before adding so overflow is checked on the final result.
            result = add(result, Integer(found->second) - pc.value_or(0), line);
        }
        return relocate(result, expression.relocation, line);
    }

    Integer imm12(View operand, Word line) const {
        return inRange(value(operand, line), -2048, 2047, line, "signed 12-bit immediate");
    }

    std::pair<Word, Integer> memory(View operand, Word line) const {
        const auto open = operand.rfind('(');
        if (open == View::npos || operand.back() != ')') fail(line, "expected memory operand offset(register)");
        const auto base = reg(trim(operand.substr(open + 1, operand.size() - open - 2)), line);
        const auto displacement = trim(operand.substr(0, open));
        return {base, displacement.empty() ? 0 : imm12(displacement, line)};
    }

    void map(Word pc, const Statement& s) {
        program_.sourceMap.try_emplace(pc, SourceLocation{s.line, std::string(s.source)});
    }

    void encode(const Statement& s) {
        Bytes& bytes = s.inText ? program_.text : program_.data;
        if (s.op.kind == Kind::Align) {
            Word remaining = s.size;
            if (s.inText) {
                while (remaining && bytes.size() % 4 != 0) {
                    bytes.push_back(0);
                    --remaining;
                }
                while (remaining >= 4) {
                    emit(bytes, kNop);
                    remaining -= 4;
                }
            }
            bytes.insert(bytes.end(), remaining, 0);
        } else if (s.op.kind == Kind::Space) {
            const Integer fill = s.args.size() == 1 ? 0 : constant(s.args[1], s.line);
            bytes.insert(bytes.end(), s.size, static_cast<std::uint8_t>(inRange(fill, -128, 255, s.line, "8-bit fill")));
        } else if (s.op.kind == Kind::Values || s.op.kind == Kind::Strings) {
            if (s.op.kind == Kind::Strings) {
                for (auto arg : s.args) stringBytes(arg, s.line, &bytes);
            } else {
                const Word width = s.op.code;
                const Integer min = -(Integer{1} << (8 * width - 1));
                const Integer max = (Integer{1} << (8 * width)) - 1;
                const View description = width == 1 ? "8-bit data value" : width == 2 ? "16-bit data value" : "32-bit data value";
                for (auto arg : s.args) {
                    emit(bytes, static_cast<Word>(inRange(value(arg, s.line), min, max, s.line, description)), width);
                }
            }
        } else {
            const auto words = encodeInstruction(s);
            for (Word i = 0; i < s.size / 4; ++i) {
                map(s.offset + 4 * i, s);
                emit(bytes, words[i]);
            }
        }
    }

    std::array<Word, 2> encodeInstruction(const Statement& s) const {
        const auto& a = s.args;
        const Word line = s.line;
        const Word fn = s.op.code;
        auto r = [&](std::size_t i) { return reg(a[i], line); };
        auto imm = [&](std::size_t i) { return imm12(a[i], line); };
        auto relative = [&](std::size_t i) { return value(a[i], line, s.offset); };
        switch (s.op.kind) {
        case Kind::R:
            expect(s, 3);
            return {rType(r(0), r(1), r(2), fn)};
        case Kind::I:
            expect(s, 3);
            return {iType(0x13, r(0), r(1), fn, imm(2))};
        case Kind::Shift: {
            expect(s, 3);
            const Integer shift = inRange(constant(a[2], line), 0, 31, line, "shift amount");
            return {iType(0x13, r(0), r(1), fn & 7, (fn & 0x400) | shift)};
        }
        case Kind::Load: case Kind::Store: {
            expect(s, 2);
            const auto [base, offset] = memory(a[1], line);
            if (s.op.kind == Kind::Load) return {iType(0x03, r(0), base, fn, offset)};
            return {sType(base, r(0), fn, offset)};
        }
        case Kind::Branch: case Kind::SwapBranch:
            expect(s, 3);
            if (s.op.kind == Kind::Branch) return {bType(r(0), r(1), fn, relative(2), line)};
            return {bType(r(1), r(0), fn, relative(2), line)};
        case Kind::Upper: {
            expect(s, 2);
            const auto bits = inRange(value(a[1], line), -524288, 1048575, line, "20-bit immediate");
            return {uType(fn, r(0), static_cast<Word>(bits))};
        }
        case Kind::Fixed:
            expect(s, 0);
            return {fn};
        case Kind::Fence:
            if (a.empty()) return {0x0ff0000f};
            expect(s, 2);
            return {iType(0x0f, 0, 0, 0, (fenceMask(a[0], line) << 4) | fenceMask(a[1], line))};
        case Kind::Jal:
            expect(s, 1, 2);
            return {a.size() == 1 ? jType(1, relative(0), line) : jType(r(0), relative(1), line)};
        case Kind::Jalr: {
            expect(s, 1, 3);
            if (a.size() == 3) return {iType(0x67, r(0), r(1), 0, imm(2))};
            const auto target = a.back();
            const auto rd = a.size() == 1 ? 1 : r(0);
            if (target.find('(') == View::npos) return {iType(0x67, rd, reg(target, line), 0, 0)};
            const auto [base, offset] = memory(target, line);
            return {iType(0x67, rd, base, 0, offset)};
        }
        case Kind::UnaryI:
            expect(s, 2);
            return {iType(0x13, r(0), r(1), fn & 7, fn >> 3)};
        case Kind::UnaryR:
            expect(s, 2);
            return {fn & 1 ? rType(r(0), 0, r(1), fn >> 1) : rType(r(0), r(1), 0, fn >> 1)};
        case Kind::ZeroBranch:
            expect(s, 2);
            return {fn & 1 ? bType(0, r(0), fn >> 1, relative(1), line) : bType(r(0), 0, fn >> 1, relative(1), line)};
        case Kind::J:
            expect(s, 1);
            return {jType(0, relative(0), line)};
        case Kind::Jr:
            expect(s, 1);
            return {iType(0x67, 0, r(0), 0, 0)};
        case Kind::Li: {
            const Word rd = r(0);
            const Integer number = signedWord(value(a[1], line), line);
            if (s.size == 4) return {iType(0x13, rd, 0, 0, number)};
            const auto [high, low] = splitImmediate(number);
            return {uType(0x37, rd, high), iType(0x13, rd, rd, 0, low)};
        }
        case Kind::La: case Kind::Call: {
            const bool call = s.op.kind == Kind::Call;
            expect(s, call ? 1 : 2);
            const Word rd = call ? 1 : r(0);
            const Integer displacement = call ? relative(0) : add(value(a[1], line), -Integer(s.offset), line);
            inRange(displacement, kMinWord, 0x7fffffffLL, line, "signed 32-bit PC-relative displacement");
            if (call && displacement % 2 != 0) fail(line, "call displacement must be even");
            const auto [high, low] = splitImmediate(displacement);
            return {uType(0x17, rd, high), iType(call ? 0x67 : 0x13, rd, rd, 0, low)};
        }
        default:
            throw std::logic_error("assembler directive dispatched as an instruction");
        }
    }
};

}  // namespace

Program assemble(std::string_view source) {
    return Assembler(source).assemble();
}

}  // namespace step
