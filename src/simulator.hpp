#pragma once

#include "program.hpp"
#include "pipeline/Instruction.hpp"
#include "pipeline/Memory.hpp"
#include "pipeline/Register.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace step {

enum class Predictor { NotTaken, Taken, Bht };

struct Config {
    bool forwarding = true;
    Predictor predictor = Predictor::NotTaken;
};

class Simulator {
public:
    static constexpr std::uint32_t kCycleLimit = 100'000;

    void loadProgram(Program program);
    void reset();
    void stepCycle();
    void runUntilHalt(std::uint32_t cycles = kCycleLimit);
    void configure(Config config);
    Config config() const { return config_; }
    void setBreakpoints(const std::vector<std::uint32_t>& lines);

    nlohmann::json getSnapshotJson() const;
    nlohmann::json getTraceJson(std::uint32_t from, std::uint32_t count) const;
    std::vector<std::uint8_t> readMemory(std::uint32_t address, std::size_t length) const;

private:
    enum class Stop { None, Ecall, Ebreak, Illegal, FetchAddress, JumpAlignment, LoadAlignment, StoreAlignment };
    enum class Reason { Empty, Ready, Stepped, Breakpoint, Halted, CycleLimit, Fault };
    enum class Stage : std::uint8_t { IF, ID, EX, MEM, WB, Stall, Flush };
    enum class EventKind { Forward, Stall, Flush };
    enum class Forward { None, Ex, Mem };

    struct Packet {
        pipeline::InstructionBase inst;
        std::uint32_t id = 0, pc = 0, predictedPC = 0, actualPC = 0;
        std::uint32_t opA = 0, opB = 0, aluOut = 0, value = 0;
        std::uint32_t word = 0;
        std::uint8_t width = 0;
        bool predictedTaken = false, taken = false;
        Stop stop = Stop::None;
        explicit operator bool() const { return id != 0; }
    };

    struct Latches { Packet ifId, idEx, exMem, memWb; };
    struct Slot {
        std::uint32_t id = 0, pc = 0, word = 0;
        Stage stage = Stage::IF;
        std::uint8_t width = 0;
    };
    struct Frame { std::array<Slot, 5> slots; };
    struct Event { std::uint32_t cycle; EventKind kind; std::string message; };
    struct Signals {
        bool fetch = false, decode = false, execute = false, memory = false, writeback = false;
        bool stall = false, flush = false, memRead = false, memWrite = false, regWrite = false;
        Forward fwdA = Forward::None, fwdB = Forward::None;
    };

    Program program_;
    std::map<std::uint32_t, std::string> labels_;
    bool loaded_ = false, fetchStopped_ = false;
    Reason reason_ = Reason::Empty;
    std::string detail_;
    std::string output_;
    bool outputTruncated_ = false;
    std::uint32_t heapBase_ = 0, heapBreak_ = 0;
    std::optional<std::int32_t> exitCode_;
    Config config_;
    std::uint32_t pc_ = 0, nextId_ = 1;
    pipeline::Register<Latches> latches_;
    pipeline::Memory memory_;
    std::array<std::uint32_t, 32> regs_{};
    std::optional<std::uint32_t> lastWrite_, pausedAt_;
    std::array<std::uint8_t, 256> bht_{};
    std::set<std::uint32_t> breakpoints_;
    Signals signals_;
    std::uint32_t retired_ = 0, stalls_ = 0, flushes_ = 0, branches_ = 0, correct_ = 0;
    std::vector<Frame> frames_;
    std::vector<Event> events_;

    bool terminal() const;
    unsigned instructionAlignment() const { return program_.compressed ? 2 : 4; }
    bool inText(std::uint32_t pc, unsigned width) const;
    bool hasFetch() const;
    bool predictsTaken(std::uint32_t pc) const;
    void reportBranch(const Packet& packet);
    Packet fetch() const;
    Packet decode(const Packet& incoming) const;
    Packet execute(const Packet& incoming);
    Packet memoryAccess(const Packet& incoming);
    void writeBack(const Packet& incoming);
    void commitEcall(const Packet& packet);
    const Packet* detectHazard(unsigned reg) const;
    Forward forwardOperand(unsigned reg, std::uint32_t& value, const Packet& consumer, char input);
    void diagnose(EventKind kind, std::string message);
    std::string describe(const Packet& packet) const;
    std::string targetName(std::uint32_t address) const;
    static Slot slot(const Packet& packet, Stage stage);
    nlohmann::json sourceJson(std::uint32_t pc) const;
    nlohmann::json latchJson(const Packet& packet, Stage stage) const;
    static nlohmann::json eventJson(const Event& event);
};

}  // namespace step
