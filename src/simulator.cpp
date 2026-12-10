// Five-stage tick adapted from Alex Chi's Session.cpp and Pipeline/* (MIT).
#include "simulator.hpp"

#include "pipeline/Module/ALU.h"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <utility>

namespace step {
namespace {

constexpr std::uint64_t kAddressSpace = std::uint64_t{1} << 32;
constexpr std::uint32_t kHeapCeiling = kStackTop - kMaxSegmentSize;
constexpr std::size_t kOutputLimit = 16u * 1024;

std::string hex(std::uint32_t value) {
    std::ostringstream out;
    out << "0x" << std::uppercase << std::hex << std::setfill('0') << std::setw(8) << value;
    return out.str();
}

bool writesTo(const pipeline::InstructionBase& inst, unsigned reg) {
    return reg != 0 && inst.writes() && inst.rd == reg;
}

std::uint32_t signExtend(std::uint32_t value, unsigned width) {
    const auto sign = 1u << (width * 8 - 1);
    return (value ^ sign) - sign;
}

}  // namespace

void Simulator::loadProgram(Program program) {
    labels_.clear();
    // Keep the first label per address for branch diagnostics; the assembler's
    // reverse symbol lookup is no longer needed after machine code is emitted.
    while (!program.symbols.empty()) {
        auto symbol = program.symbols.extract(program.symbols.begin());
        labels_.try_emplace(symbol.mapped(), std::move(symbol.key()));
    }
    program_ = std::move(program);
    loaded_ = true;
    breakpoints_.clear();
    reset();
}

void Simulator::reset() {
    pc_ = program_.entry;
    nextId_ = 1;
    fetchStopped_ = false;
    latches_ = {};
    memory_.clear();
    memory_.load(program_.textBase, program_.text);
    memory_.load(program_.dataBase, program_.data);
    heapBase_ = heapBreak_ = 0;
    if (program_.compiled) {
        const auto textEnd = std::uint64_t{program_.textBase} + program_.text.size();
        const auto dataEnd = program_.data.empty() ? 0 : std::uint64_t{program_.dataBase} + program_.data.size();
        const auto end = (std::max(textEnd, dataEnd) + 15) & ~std::uint64_t{15};
        if (end < kHeapCeiling) heapBase_ = heapBreak_ = static_cast<std::uint32_t>(end);
    }
    regs_.fill(0);
    if (loaded_) regs_[2] = kStackTop;
    bht_.fill(1); // Weakly not taken.
    lastWrite_.reset();
    pausedAt_.reset();
    retired_ = stalls_ = flushes_ = branches_ = correct_ = 0;
    frames_.clear();
    events_.clear();
    signals_ = {};
    reason_ = loaded_ ? Reason::Ready : Reason::Empty;
    detail_.clear();
    output_.clear();
    outputTruncated_ = false;
    exitCode_.reset();
}

void Simulator::configure(Config config) {
    if (config.forwarding == config_.forwarding && config.predictor == config_.predictor) return;
    config_ = config;
    reset();
}

void Simulator::setBreakpoints(const std::vector<std::uint32_t>& lines) {
    std::set<std::uint32_t> pending(lines.begin(), lines.end());
    breakpoints_.clear();
    for (const auto& [pc, location] : program_.sourceMap) {
        if (pending.empty()) break;
        if (pending.erase(location.line)) breakpoints_.insert(pc);
    }
    if (pausedAt_ && !breakpoints_.count(*pausedAt_)) pausedAt_.reset();
}

bool Simulator::terminal() const {
    return reason_ == Reason::Halted || reason_ == Reason::Fault || reason_ == Reason::CycleLimit;
}

bool Simulator::inText(std::uint32_t pc, unsigned width) const {
    return pc >= program_.textBase && std::uint64_t{pc - program_.textBase} + width <= program_.text.size();
}

bool Simulator::hasFetch() const {
    return loaded_ && !fetchStopped_ && (program_.compiled ||
           pc_ != std::uint64_t{program_.textBase} + program_.text.size());
}

bool Simulator::predictsTaken(std::uint32_t pc) const {
    if (config_.predictor == Predictor::Taken) return true;
    return config_.predictor == Predictor::Bht && bht_[(pc / instructionAlignment()) % bht_.size()] >= 2;
}

void Simulator::reportBranch(const Packet& packet) {
    ++branches_;
    if (packet.predictedTaken == packet.taken) ++correct_;
    if (config_.predictor != Predictor::Bht) return;
    auto& counter = bht_[(packet.pc / instructionAlignment()) % bht_.size()];
    if (packet.taken && counter < 3) ++counter;
    if (!packet.taken && counter > 0) --counter;
}

// IF: fetch the encoded parcels and compute the speculative successor.
Simulator::Packet Simulator::fetch() const {
    Packet out;
    if (!hasFetch()) return out;
    out.id = nextId_;
    out.pc = pc_;
    const auto alignment = instructionAlignment();
    if (pc_ % alignment != 0 || !inText(pc_, alignment)) {
        out.stop = Stop::FetchAddress;
        return out;
    }
    const auto first = memory_.read(pc_, 2);
    const bool shortInstruction = program_.compressed && (first & 3u) != 3u;
    if (!shortInstruction && !inText(pc_, 4)) {
        out.stop = Stop::FetchAddress;
        return out;
    }
    out.width = shortInstruction ? 2 : 4;
    // With IALIGN=16, a 32-bit instruction may straddle two memory pages.
    out.word = shortInstruction ? first : first | (memory_.read(pc_ + 2, 2) << 16);
    out.inst = shortInstruction ? pipeline::decodeCompressed(static_cast<std::uint16_t>(first))
                                : pipeline::decodeWord(out.word, program_.compiled);
    out.predictedPC = pc_ + out.width;
    if (out.inst.t == pipeline::InstructionBase::Invalid) out.stop = Stop::Illegal;
    if (out.inst.branch()) out.predictedTaken = predictsTaken(pc_);
    if (out.inst.t == pipeline::InstructionBase::J || out.predictedTaken)
        out.predictedPC = pc_ + out.inst.imm;
    return out;
}

// ID: write-first register-file timing lets WB satisfy a same-cycle ID read.
Simulator::Packet Simulator::decode(const Packet& incoming) const {
    Packet out = incoming;
    if (out.inst.has_op1()) out.opA = regs_[out.inst.rs1];
    if (out.inst.has_op2()) out.opB = regs_[out.inst.rs2];
    return out;
}

const Simulator::Packet* Simulator::detectHazard(unsigned reg) const {
    const auto& curr = latches_.read();
    if (curr.idEx && writesTo(curr.idEx.inst, reg) && (!config_.forwarding || curr.idEx.inst.load()))
        return &curr.idEx;
    if (!config_.forwarding && curr.exMem && writesTo(curr.exMem.inst, reg)) return &curr.exMem;
    return nullptr;
}

Simulator::Forward Simulator::forwardOperand(unsigned reg, std::uint32_t& value,
                                               const Packet& consumer, char input) {
    if (reg == 0) return Forward::None;
    const auto& curr = latches_.read();
    const Packet* producer = nullptr;
    auto from = Forward::None;
    // Newer EX/MEM results take precedence. A matching load cannot reach EX before MEM/WB.
    if (curr.exMem && writesTo(curr.exMem.inst, reg)) {
        if (curr.exMem.inst.load()) return Forward::None;
        producer = &curr.exMem;
        from = Forward::Ex;
    } else if (curr.memWb && writesTo(curr.memWb.inst, reg)) {
        producer = &curr.memWb;
        from = Forward::Mem;
    }
    if (producer) {
        value = producer->value;
        diagnose(EventKind::Forward, std::string(from == Forward::Ex ? "EX→EX" : "MEM→EX") +
                 " 前递：将「" + describe(*producer) + "」写入 x" + std::to_string(reg) +
                 " 的值（" + hex(value) + "）直接送入「" + describe(consumer) + "」的输入 " + input + "。");
    }
    return from;
}

// EX: execute on latched operands, with EX/MEM and MEM/WB bypass muxes.
Simulator::Packet Simulator::execute(const Packet& incoming) {
    using Inst = pipeline::InstructionBase;
    Packet out = incoming;
    if (!out || out.stop != Stop::None) return out;
    const auto& inst = out.inst;
    if (config_.forwarding) {
        if (inst.has_op1()) signals_.fwdA = forwardOperand(inst.rs1, out.opA, incoming, 'A');
        if (inst.has_op2()) signals_.fwdB = forwardOperand(inst.rs2, out.opB, incoming, 'B');
    }
    pipeline::ALU alu;
    out.actualPC = out.pc + out.width;
    switch (inst.t) {
        case Inst::R: out.aluOut = alu.get_r(inst.opcode, inst.funct3, out.opA, out.opB, inst.funct7); break;
        case Inst::I:
            out.aluOut = alu.get_i(inst.opcode, inst.funct3, out.opA, inst.imm);
            if (inst.jump()) out.actualPC = out.aluOut;
            break;
        case Inst::S: out.aluOut = alu.get_s(inst.opcode, inst.funct3, out.opA, inst.imm); break;
        case Inst::B:
            out.taken = alu.get_b(inst.opcode, inst.funct3, out.opA, out.opB);
            if (out.taken) out.actualPC = out.pc + inst.imm;
            out.aluOut = out.actualPC;
            break;
        case Inst::J: out.aluOut = out.actualPC = out.pc + inst.imm; break;
        case Inst::U: out.aluOut = (inst.opcode == 0x17 ? out.pc : 0) + inst.imm; break;
        case Inst::System: out.stop = inst.inst == 0x73 ? Stop::Ecall : Stop::Ebreak; break;
        case Inst::Fence: break; // No outstanding memory operations in this core.
        case Inst::Invalid: out.stop = Stop::Illegal; break;
    }
    if (out.actualPC % instructionAlignment() != 0) out.stop = Stop::JumpAlignment;
    out.value = inst.jump() ? out.pc + out.width : out.aluOut;
    return out;
}

// MEM: the aligned byte/half/word port completes in one cycle.
Simulator::Packet Simulator::memoryAccess(const Packet& incoming) {
    Packet out = incoming;
    if (!out || out.stop != Stop::None || !(out.inst.load() || out.inst.store())) return out;
    const auto width = 1u << (out.inst.funct3 & 3);
    if ((out.aluOut & (width - 1)) != 0) {
        out.stop = out.inst.load() ? Stop::LoadAlignment : Stop::StoreAlignment;
    } else if (out.inst.load()) {
        signals_.memRead = true;
        out.value = memory_.read(out.aluOut, width);
        if (out.inst.funct3 < 2) out.value = signExtend(out.value, width);
    } else {
        signals_.memWrite = true;
        memory_.write(out.aluOut, width, out.opB);
    }
    return out;
}

// Minimal Newlib ABI. These operations affect only simulated memory and output.
void Simulator::commitEcall(const Packet& packet) {
    const auto a0 = regs_[10], a1 = regs_[11], a2 = regs_[12];
    const bool stdio = a0 <= 2;
    constexpr std::uint32_t badFd = 0u - 9, badAddress = 0u - 14, invalid = 0u - 22;
    std::uint32_t result = 0u - 38; // ENOSYS; never call the host OS.
    switch (regs_[17]) {
        case 57: result = stdio ? 0 : badFd; break; // close
        case 62: result = stdio ? 0u - 29 : badFd; break; // lseek: ESPIPE
        case 63: result = a0 == 0 ? 0 : badFd; break; // read: stdin is EOF
        case 64: { // write to stdout or stderr
            if (a0 != 1 && a0 != 2) { result = badFd; break; }
            if (a2 > 0x7fffffffu) { result = invalid; break; }
            if (std::uint64_t{a1} + a2 > kAddressSpace) { result = badAddress; break; }
            const auto count = std::min<std::size_t>(a2, kOutputLimit - output_.size());
            const auto start = output_.size();
            output_.resize(start + count);
            for (std::size_t i = 0; i < count; ++i)
                output_[start + i] = static_cast<char>(memory_.read(a1 + static_cast<std::uint32_t>(i), 1));
            outputTruncated_ |= count < a2;
            result = a2;
            break;
        }
        case 80: { // fstat: SiFive Newlib's RV32 syscall stat layout.
            constexpr unsigned statSize = 112, modeOffset = 16;
            if (!stdio) { result = badFd; break; }
            if (a1 == 0 || std::uint64_t{a1} + statSize > kAddressSpace) { result = badAddress; break; }
            for (unsigned i = 0; i < statSize; ++i) memory_.write(a1 + i, 1, 0);
            memory_.write(a1 + modeOffset + 1, 1, 0x20); // S_IFCHR = 0x2000 (little-endian).
            result = 0;
            break;
        }
        case 93: // exit
            pc_ = packet.pc;
            reason_ = Reason::Halted;
            exitCode_ = static_cast<std::int32_t>(a0 >= 0x80000000u ? std::int64_t{a0} - 0x100000000LL : a0);
            detail_ = "C 程序已退出";
            return;
        case 214: // brk: query or change the bounded guest heap.
            if (heapBase_ && a0 >= heapBase_ && a0 <= kHeapCeiling && a0 - heapBase_ <= kMaxSegmentSize)
                heapBreak_ = a0;
            result = heapBreak_;
            break;
    }
    regs_[10] = result;
    lastWrite_ = 10;
    signals_.regWrite = true;
    ++retired_;
    pc_ = packet.pc + packet.width;
    fetchStopped_ = false;
}

// WB: commit only non-trapping instructions. x0 is never a destination.
void Simulator::writeBack(const Packet& incoming) {
    if (!incoming) return;
    if (program_.compiled && incoming.stop == Stop::Ecall) {
        commitEcall(incoming);
        return;
    }
    if (incoming.stop != Stop::None) {
        pc_ = incoming.pc;
        fetchStopped_ = true;
        reason_ = incoming.stop == Stop::Ecall || incoming.stop == Stop::Ebreak ? Reason::Halted : Reason::Fault;
        switch (incoming.stop) {
            case Stop::Ecall: detail_ = "ECALL"; break;
            case Stop::Ebreak: detail_ = "EBREAK"; break;
            case Stop::Illegal: detail_ = "非法指令 " + hex(incoming.word); break;
            case Stop::FetchAddress: detail_ = "取指越过代码段或 PC 无效"; break;
            case Stop::JumpAlignment: detail_ = "跳转目标未对齐 " + hex(incoming.actualPC); break;
            case Stop::LoadAlignment: detail_ = "读取地址未对齐 " + hex(incoming.aluOut); break;
            case Stop::StoreAlignment: detail_ = "写入地址未对齐 " + hex(incoming.aluOut); break;
            case Stop::None: break;
        }
        detail_ += "，PC = " + hex(incoming.pc);
        if (const auto loc = program_.sourceMap.find(incoming.pc); loc != program_.sourceMap.end())
            detail_ += "（第 " + std::to_string(loc->second.line) + " 行）";
        return;
    }
    ++retired_;
    if (incoming.inst.writes() && incoming.inst.rd != 0) {
        regs_[incoming.inst.rd] = incoming.value;
        signals_.regWrite = true;
        lastWrite_ = incoming.inst.rd;
    }
}

void Simulator::stepCycle() {
    if (!loaded_ || terminal()) return;
    pausedAt_.reset();
    detail_.clear();
    reason_ = Reason::Stepped;
    signals_ = {};
    const auto& curr = latches_.read();
    Latches next;
    Frame frame{};

    // Keep upstream Session::tick's WB -> MEM -> EX -> ID -> IF evaluation order.
    signals_.writeback = static_cast<bool>(curr.memWb);
    frame.slots[4] = slot(curr.memWb, Stage::WB);
    const bool returningFromSyscall = program_.compiled && curr.memWb.stop == Stop::Ecall;
    writeBack(curr.memWb);
    if (!terminal()) {
        signals_.memory = static_cast<bool>(curr.exMem);
        frame.slots[3] = slot(curr.exMem, Stage::MEM);
        next.memWb = memoryAccess(curr.exMem);
        const bool memFault = curr.exMem.stop == Stop::None && next.memWb.stop != Stop::None;
        frame.slots[2] = slot(curr.idEx, memFault ? Stage::Flush : Stage::EX);
        if (!memFault) {
            signals_.execute = static_cast<bool>(curr.idEx);
            next.exMem = execute(curr.idEx);
        }

        const bool exStop = next.exMem.stop != Stop::None;
        const bool control = next.exMem.inst.branch() || next.exMem.inst.jump();
        const bool redirect = !exStop && control && next.exMem.actualPC != next.exMem.predictedPC;
        const bool squash = memFault || exStop || redirect;
        const auto& id = curr.ifId;
        signals_.decode = static_cast<bool>(id);
        const Packet* producer = nullptr;
        unsigned blocked = 0;
        // A redirect/trap invalidates younger work before ID can hold PC or IF/ID.
        if (!squash && id.inst.has_op1()) {
            blocked = id.inst.rs1;
            producer = detectHazard(blocked);
        }
        if (!squash && !producer && id.inst.has_op2()) {
            blocked = id.inst.rs2;
            producer = detectHazard(blocked);
        }
        if (producer) {
            signals_.stall = true;
            ++stalls_;
            frame.slots[1] = slot(id, Stage::Stall);
            next.ifId = id;
            if (config_.forwarding)
                diagnose(EventKind::Stall, "Load-Use 停顿：「" + describe(*producer) +
                         "」的 x" + std::to_string(blocked) + " 尚未从 MEM 读出；「" + describe(id) +
                         "」在 ID 等待 1 周期，EX 插入气泡。");
            else
                diagnose(EventKind::Stall, "RAW 停顿：前递已关闭；「" + describe(id) +
                         "」在 ID 等待「" + describe(*producer) + "」将 x" + std::to_string(blocked) + " 写回。");
        } else {
            frame.slots[1] = slot(id, squash ? Stage::Flush : Stage::ID);
            // Check any breakpoint at the return PC at the start of the next clock.
            auto fetched = returningFromSyscall ? Packet{} : fetch();
            if (fetched) {
                signals_.fetch = true;
                ++nextId_;
                frame.slots[0] = slot(fetched, squash ? Stage::Flush : Stage::IF);
            }
            if (squash) {
                signals_.flush = true;
                const unsigned younger = static_cast<unsigned>(static_cast<bool>(id)) +
                                         static_cast<unsigned>(static_cast<bool>(fetched));
                if (redirect) {
                    ++flushes_;
                    pc_ = next.exMem.actualPC;
                    const auto& resolved = next.exMem;
                    const auto kind = resolved.inst.branch()
                        ? (resolved.taken ? " 条件成立，跳转至 " : " 条件不成立，继续至 ")
                        : " 跳转至 ";
                    diagnose(EventKind::Flush, "分支冲刷：「" + describe(resolved) + "」" + kind +
                             targetName(pc_) + "，丢弃 IF 与 ID 中的 " + std::to_string(younger) + " 条预取指令。");
                } else {
                    fetchStopped_ = true;
                    const auto& stopped = memFault ? next.memWb : next.exMem;
                    const auto squashed = younger + static_cast<unsigned>(memFault && static_cast<bool>(curr.idEx));
                    const bool syscall = program_.compiled && stopped.stop == Stop::Ecall;
                    diagnose(EventKind::Flush, std::string(syscall ? "系统调用冲刷：「" : "终止冲刷：「") +
                             describe(stopped) + "」停止取指，丢弃 " + std::to_string(squashed) + " 条较年轻的指令。");
                }
            } else {
                next.idEx = decode(id);
                next.ifId = fetched;
                if (fetched) pc_ = fetched.predictedPC;
            }
        }
        // IF uses the old BHT; the new counter becomes visible after this edge.
        if (!exStop && next.exMem.inst.branch()) reportBranch(next.exMem);
    }
    latches_.write(next);
    latches_.tick();
    frames_.push_back(frame);
    if (terminal()) return;
    if (!hasFetch() && !next.ifId && !next.idEx && !next.exMem && !next.memWb) {
        reason_ = Reason::Halted;
        detail_ = "已到达代码段末尾";
    } else if (frames_.size() >= kCycleLimit) {
        reason_ = Reason::CycleLimit;
        detail_ = "达到 100,000 周期上限；重置后可重新运行";
    }
}

void Simulator::runUntilHalt(std::uint32_t cycles) {
    auto bypass = pausedAt_;
    while (loaded_ && !terminal() && cycles > 0) {
        if (hasFetch() && bypass != pc_ && breakpoints_.count(pc_)) {
            reason_ = Reason::Breakpoint;
            detail_.clear();
            pausedAt_ = pc_;
            break;
        }
        stepCycle();
        if (!signals_.stall) bypass.reset();
        --cycles;
    }
    if (bypass && signals_.stall && !terminal()) pausedAt_ = bypass;
}

std::vector<std::uint8_t> Simulator::readMemory(std::uint32_t address, std::size_t length) const {
    if (length > (std::uint64_t{1} << 32) - address) throw std::out_of_range("Memory range exceeds RV32");
    std::vector<std::uint8_t> bytes(length);
    for (auto& byte : bytes) byte = static_cast<std::uint8_t>(memory_.read(address++, 1));
    return bytes;
}

void Simulator::diagnose(EventKind kind, std::string message) {
    events_.push_back({static_cast<std::uint32_t>(frames_.size() + 1), kind, std::move(message)});
}

std::string Simulator::describe(const Packet& packet) const {
    if (const auto loc = program_.sourceMap.find(packet.pc); loc != program_.sourceMap.end()) {
        const auto& text = loc->second.text;
        if (text.size() <= 120) return text;
        // Bound long source lines without cutting a UTF-8 sequence.
        std::size_t end = 120;
        while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
        return text.substr(0, end) + "…";
    }
    return std::string(packet.inst.mnemonic()) + " @ " + hex(packet.pc);
}

std::string Simulator::targetName(std::uint32_t address) const {
    if (const auto label = labels_.find(address); label != labels_.end())
        return std::string(label->second, 0, 120) + "（" + hex(address) + "）";
    return hex(address);
}

Simulator::Slot Simulator::slot(const Packet& packet, Stage stage) {
    return {packet.id, packet.pc, packet.word, stage, packet.width};
}

}  // namespace step
