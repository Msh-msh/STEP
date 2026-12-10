#include "simulator.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <string_view>

namespace step {
namespace {
using nlohmann::json;
using namespace std::string_view_literals;
constexpr std::array kSlotStates{"IF"sv, "ID"sv, "EX"sv, "MEM"sv, "WB"sv, "STALL"sv, "FLUSH"sv};

std::string hexAddress(std::uint32_t value) {
    char digits[8];
    const auto end = std::to_chars(digits, digits + sizeof(digits), value, 16).ptr;
    return "0x" + std::string(digits, end);
}

std::string instructionText(std::uint32_t word, unsigned width, std::uint32_t pc, bool allowM) {
    using Instruction = pipeline::InstructionBase;
    const auto ins = width == 2 ? pipeline::decodeCompressed(static_cast<std::uint16_t>(word))
                               : pipeline::decodeWord(word, allowM);
    const std::string name(ins.mnemonic());
    const auto reg = [](unsigned index) { return "x" + std::to_string(index); };
    const auto immediate = ins.imm < 0x80000000u ? std::int64_t{ins.imm} : std::int64_t{ins.imm} - 0x100000000LL;

    switch (ins.t) {
        case Instruction::R:
            return name + " " + reg(ins.rd) + ", " + reg(ins.rs1) + ", " + reg(ins.rs2);
        case Instruction::I:
            if (name == "nop") return name;
            if (ins.load() || ins.jump())
                return name + " " + reg(ins.rd) + ", " + std::to_string(immediate) + "(" + reg(ins.rs1) + ")";
            if (ins.funct3 == 1 || ins.funct3 == 5)
                return name + " " + reg(ins.rd) + ", " + reg(ins.rs1) + ", " + std::to_string(ins.imm & 31u);
            return name + " " + reg(ins.rd) + ", " + reg(ins.rs1) + ", " + std::to_string(immediate);
        case Instruction::S:
            return name + " " + reg(ins.rs2) + ", " + std::to_string(immediate) + "(" + reg(ins.rs1) + ")";
        case Instruction::B:
            return name + " " + reg(ins.rs1) + ", " + reg(ins.rs2) + ", " + hexAddress(pc + ins.imm);
        case Instruction::U:
            return name + " " + reg(ins.rd) + ", " + hexAddress(ins.imm >> 12);
        case Instruction::J:
            return name + " " + reg(ins.rd) + ", " + hexAddress(pc + ins.imm);
        case Instruction::Fence:
        case Instruction::System:
            return name;
        case Instruction::Invalid:
            return (width == 2 ? ".2byte " : ".word ") + hexAddress(word);
    }
    return name;
}
}

json Simulator::sourceJson(std::uint32_t pc) const {
    const auto loc = program_.sourceMap.find(pc);
    if (loc == program_.sourceMap.end()) return {{"pc", pc}, {"line", nullptr}, {"text", ""}};
    return {{"pc", pc}, {"line", loc->second.line}, {"text", loc->second.text}};
}

json Simulator::latchJson(const Packet& packet, Stage stage) const {
    if (!packet) return nullptr;
    const auto& ins = packet.inst;
    auto value = sourceJson(packet.pc);
    value.update({{"id", packet.id}, {"word", packet.word}, {"width", packet.width}, {"mnemonic", ins.mnemonic()},
                  {"predictedPC", packet.predictedPC}, {"memRead", ins.load()}, {"memWrite", ins.store()},
                  {"regWrite", ins.writes() && ins.rd != 0}, {"branch", ins.branch()}, {"jump", ins.jump()}});
    if (ins.has_op1()) value["rs1"] = ins.rs1;
    if (ins.has_op2()) value["rs2"] = ins.rs2;
    if (ins.writes()) value["rd"] = ins.rd;
    if (ins.t == pipeline::InstructionBase::I || ins.t == pipeline::InstructionBase::S || ins.branch() ||
        ins.t == pipeline::InstructionBase::U || ins.t == pipeline::InstructionBase::J) value["imm"] = ins.imm;
    if (stage != Stage::IF) {
        if (ins.has_op1()) value["opA"] = packet.opA;
        if (ins.has_op2()) value["opB"] = packet.opB;
    }
    if (stage == Stage::EX || stage == Stage::MEM) {
        value["aluOut"] = packet.aluOut;
        if (ins.store()) value["storeValue"] = packet.opB;
        if (ins.writes() && (!ins.load() || stage == Stage::MEM)) value["value"] = packet.value;
        if (ins.branch() || ins.jump()) value["actualPC"] = packet.actualPC;
        if (ins.branch()) {
            value["predictedTaken"] = packet.predictedTaken;
            value["taken"] = packet.taken;
        }
    }
    return value;
}

json Simulator::eventJson(const Event& event) {
    static constexpr std::array kinds{"forward"sv, "stall"sv, "flush"sv};
    return {{"cycle", event.cycle}, {"kind", kinds[static_cast<unsigned>(event.kind)]}, {"message", event.message}};
}

json Simulator::getSnapshotJson() const {
    static constexpr std::array reasons{"empty"sv, "ready"sv, "stepped"sv, "breakpoint"sv, "halted"sv, "cycle-limit"sv, "fault"sv};
    static constexpr std::array predictors{"not-taken"sv, "taken"sv, "bht"sv};
    const auto& c = latches_.read();
    // The diagram's stage activity belongs to the last completed clock, like signals_.
    // The latches below report the contents after that clock's edge.
    const Frame frame = frames_.empty() ? Frame{} : frames_.back();
    auto stages = json::array();
    for (const auto& s : frame.slots) {
        if (!s.id) {
            stages.push_back(nullptr);
            continue;
        }
        stages.push_back({{"id", s.id}, {"pc", s.pc}, {"state", kSlotStates[static_cast<unsigned>(s.stage)]},
                          {"word", s.word}, {"width", s.width},
                          {"text", s.width ? json(instructionText(s.word, s.width, s.pc, program_.compiled)) : json(nullptr)}});
    }
    return {
        {"loaded", loaded_}, {"halted", terminal()}, {"pc", pc_},
        {"reason", reasons[static_cast<unsigned>(reason_)]}, {"detail", detail_.empty() ? json(nullptr) : json(detail_)},
        {"nextIf", !terminal() && hasFetch() ? sourceJson(pc_) : json(nullptr)},
        {"output", output_}, {"outputTruncated", outputTruncated_},
        {"exitCode", exitCode_ ? json(*exitCode_) : json(nullptr)},
        {"config", {{"forwarding", config_.forwarding}, {"predictor", predictors[static_cast<unsigned>(config_.predictor)]}}},
        {"metrics", {{"cycles", frames_.size()}, {"retired", retired_},
                     {"cpi", retired_ ? json(static_cast<double>(frames_.size()) / retired_) : json(nullptr)},
                     {"dataStalls", stalls_}, {"controlFlushes", flushes_},
                     {"predictionAccuracy", branches_ ? json(100.0 * correct_ / branches_) : json(nullptr)},
                     {"branches", branches_}, {"correctPredictions", correct_}}},
        {"registers", regs_}, {"lastWrite", lastWrite_ ? json(*lastWrite_) : json(nullptr)},
        {"stages", std::move(stages)},
        {"latestEvent", events_.empty() ? json(nullptr) : eventJson(events_.back())},
        {"signals", {{"fetch", signals_.fetch}, {"decode", signals_.decode}, {"execute", signals_.execute},
                     {"memory", signals_.memory}, {"writeback", signals_.writeback},
                     {"fwdA", signals_.fwdA != Forward::None}, {"fwdB", signals_.fwdB != Forward::None},
                     {"fwdExA", signals_.fwdA == Forward::Ex}, {"fwdExB", signals_.fwdB == Forward::Ex},
                     {"fwdMemA", signals_.fwdA == Forward::Mem}, {"fwdMemB", signals_.fwdB == Forward::Mem},
                     {"stall", signals_.stall}, {"flush", signals_.flush},
                     {"memRead", signals_.memRead}, {"memWrite", signals_.memWrite}, {"regWrite", signals_.regWrite}}},
        {"latches", {{"IF/ID", latchJson(c.ifId, Stage::IF)}, {"ID/EX", latchJson(c.idEx, Stage::ID)},
                     {"EX/MEM", latchJson(c.exMem, Stage::EX)}, {"MEM/WB", latchJson(c.memWb, Stage::MEM)}}},
    };
}

json Simulator::getTraceJson(std::uint32_t from, std::uint32_t count) const {
    const auto last = static_cast<std::uint32_t>(frames_.size());
    const auto first = std::clamp(from, 1u, last + 1);
    const auto end = std::min(last + 1, first + std::min(count, 256u));
    auto frames = json::array();
    for (auto cycle = first; cycle < end; ++cycle) {
        auto slots = json::array();
        for (const auto& s : frames_[cycle - 1].slots) {
            if (s.id) slots.push_back({{"id", s.id}, {"pc", s.pc}, {"state", kSlotStates[static_cast<unsigned>(s.stage)]}});
            else slots.push_back(nullptr);
        }
        frames.push_back({{"cycle", cycle}, {"slots", std::move(slots)}});
    }
    auto events = json::array();
    for (auto i = std::lower_bound(events_.begin(), events_.end(), first,
                                   [](const Event& e, std::uint32_t cycle) { return e.cycle < cycle; });
         i != events_.end() && i->cycle < end; ++i) events.push_back(eventJson(*i));
    return {{"firstCycle", first}, {"lastCycle", last}, {"frames", std::move(frames)}, {"events", std::move(events)}};
}

}  // namespace step
