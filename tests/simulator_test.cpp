#include "simulator.hpp"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <iostream>
#include <string_view>

using nlohmann::json;
using step::Simulator;

namespace {

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void load(Simulator& sim, std::string_view source) {
    sim.loadProgram(step::assemble(source));
}

void forwardingAndTrace() {
    Simulator sim;
    load(sim, ".data\nvalue: .word 17\n.text\n"
              "lui x1, 0x10000\nlw x5, 0(x1)\naddi x6, x5, 1\nadd x7, x6, x6\nsw x7, 4(x1)\n");
    check(sim.getSnapshotJson()["stages"] == json::array({nullptr, nullptr, nullptr, nullptr, nullptr}),
          "cycle zero has no stage activity");
    sim.runUntilHalt(4);
    auto state = sim.getSnapshotJson();
    check(state["signals"]["stall"] == true && state["signals"]["fwdExA"] == true,
          "cycle 4: load uses the forwarded base while the consumer stalls");
    check(state["latches"]["ID/EX"].is_null() && state["latches"]["IF/ID"]["line"] == 6,
          "load-use inserts a bubble and holds IF/ID");
    check(sim.getTraceJson(4, 1)["frames"][0]["slots"][1]["state"] == "STALL",
          "held instruction has a STALL cell");
    check(state["stages"][0].is_null() && state["stages"][1]["state"] == "STALL" &&
          state["stages"][1]["text"] == "addi x6, x5, 1" && state["stages"][2]["text"] == "lw x5, 0(x1)",
          "cycle snapshot shows the held instruction and the load in their original stages");
    sim.stepCycle();
    sim.stepCycle();
    check(sim.getSnapshotJson()["signals"]["fwdMemA"] == true,
          "cycle 6: load result forwards from MEM/WB");
    sim.runUntilHalt();
    state = sim.getSnapshotJson();
    check(state["metrics"]["cycles"] == 10 && state["metrics"]["retired"] == 5 &&
          state["metrics"]["dataStalls"] == 1, "five instructions drain in ten cycles with forwarding");
    check(state["registers"][7] == 36 && sim.readMemory(step::kDataBase + 4, 4)[0] == 36,
          "forwarding covers both ALU inputs and store data");
    check(state["stages"][4]["text"] == "sw x7, 4(x1)" && state["latches"]["MEM/WB"].is_null(),
          "the last WB instruction remains visible after the latches drain");

    sim.configure({false, step::Predictor::NotTaken});
    check(sim.readMemory(step::kDataBase + 4, 4)[0] == 0, "replay restores initial data");
    sim.runUntilHalt();
    state = sim.getSnapshotJson();
    check(state["metrics"]["cycles"] == 17 && state["metrics"]["dataStalls"] == 8 &&
          state["registers"][7] == 36, "without forwarding, each immediate RAW waits for WB");
}

void redirectOverridesStall() {
    Simulator sim;
    sim.configure({false, step::Predictor::NotTaken});
    load(sim, "jalr x5, 12(x0)\naddi x6, x5, 5\nsw x5, 0(x0)\naddi x7, x5, 1\n");
    auto originalText = sim.readMemory(0, 4);
    sim.runUntilHalt(3);
    auto state = sim.getSnapshotJson();
    check(state["signals"]["flush"] == true && state["signals"]["stall"] == false,
          "EX redirect beats a simultaneous ID dependency on the link register");
    check(state["pc"] == 12 && state["metrics"]["dataStalls"] == 0 &&
          state["latches"]["IF/ID"].is_null() && state["latches"]["ID/EX"].is_null(),
          "redirect cancels the wrong-path latches");
    auto slots = sim.getTraceJson(3, 1)["frames"][0]["slots"];
    check(slots[0]["state"] == "FLUSH" && slots[1]["state"] == "FLUSH", "both younger slots are flushed");
    check(state["stages"][0]["state"] == "FLUSH" && state["stages"][0]["text"] == "sw x5, 0(x0)" &&
          state["stages"][1]["state"] == "FLUSH" && state["stages"][1]["text"] == "addi x6, x5, 5" &&
          state["stages"][2]["text"] == "jalr x5, 12(x0)",
          "cycle snapshot identifies both discarded instructions and the redirecting EX instruction");
    sim.runUntilHalt();
    state = sim.getSnapshotJson();
    check(state["registers"][5] == 4 && state["registers"][6] == 0 &&
          state["registers"][7] == 5 && sim.readMemory(0, 4) == originalText,
          "only the correct path writes architectural state");
}

void predictorAndBreakpoints() {
    Simulator sim;
    load(sim, "addi x1, x0, 6\nloop: addi x1, x1, -1\nbne x1, x0, loop\nnop\n");
    const auto run = [&](step::Predictor mode, int correct) {
        sim.configure({true, mode});
        sim.runUntilHalt();
        auto state = sim.getSnapshotJson();
        check(state["metrics"]["branches"] == 6 && state["metrics"]["correctPredictions"] == correct &&
              state["metrics"]["controlFlushes"] == 6 - correct && state["registers"][1] == 0,
              "predictor changes flushes but not results");
    };
    run(step::Predictor::NotTaken, 1);
    run(step::Predictor::Taken, 5);
    run(step::Predictor::Bht, 4);
    sim.reset();
    sim.setBreakpoints({2});
    sim.runUntilHalt();
    auto state = sim.getSnapshotJson();
    check(state["reason"] == "breakpoint" && state["metrics"]["cycles"] == 1 && state["pc"] == 4,
          "run stops before fetching the breakpoint PC");
    sim.runUntilHalt();
    state = sim.getSnapshotJson();
    check(state["reason"] == "breakpoint" && state["metrics"]["cycles"] > 1 && state["pc"] == 4,
          "restarting passes one occurrence, then stops on the next iteration");
    const auto cycles = state["metrics"]["cycles"].get<unsigned>();
    sim.stepCycle();
    check(sim.getSnapshotJson()["metrics"]["cycles"] == cycles + 1, "manual step passes a breakpoint");
}

void x0AndFaults() {
    Simulator sim;
    load(sim, "lw x0, 0(x0)\naddi x0, x0, 123\naddi x3, x0, -64\nsrai x4, x3, 4\n"
              "srli x5, x3, 4\nslt x6, x3, x0\nsltu x7, x0, x3\nebreak\naddi x8, x0, 1\n");
    sim.runUntilHalt();
    auto state = sim.getSnapshotJson();
    const auto& regs = state["registers"];
    check(regs[0] == 0 && state["metrics"]["dataStalls"] == 0, "writes to x0 create no hazards");
    check(regs[4] == 0xfffffffcu && regs[5] == 0x0ffffffcu && regs[6] == 1 && regs[7] == 1,
          "signed comparisons and arithmetic/logical shifts use RV32 widths");
    check(regs[8] == 0 && state["reason"] == "halted" && state["metrics"]["retired"] == 7,
          "EBREAK stops precisely and does not retire");

    load(sim, "addi x3, x0, 11\nlw x4, 1(x0)\naddi x5, x0, 19\n");
    sim.runUntilHalt();
    state = sim.getSnapshotJson();
    check(state["reason"] == "fault" && state["registers"][3] == 11 && state["registers"][5] == 0,
          "misaligned load faults without committing the younger instruction");

    load(sim, "spin: j spin\n");
    sim.runUntilHalt();
    state = sim.getSnapshotJson();
    check(state["reason"] == "cycle-limit" && state["metrics"]["cycles"] == Simulator::kCycleLimit,
          "infinite loop is stopped at the cycle limit");
}

void mixedWidthFetchAndSyscallResume() {
    Simulator sim;
    step::Program mixed;
    mixed.entry = mixed.textBase = 0x10ffe;
    mixed.compiled = mixed.compressed = true;
    // addi x5, x0, 7 spans a page edge, followed by c.nop and ebreak.
    mixed.text = {0x93, 0x02, 0x70, 0x00, 0x01, 0x00, 0x73, 0x00, 0x10, 0x00};
    sim.loadProgram(std::move(mixed));
    sim.stepCycle();
    auto state = sim.getSnapshotJson();
    check(state["pc"] == 0x11002 && state["stages"][0]["word"] == 0x00700293 && state["stages"][0]["width"] == 4,
          "mixed-width fetch combines parcels from both pages at the real ELF address");
    sim.runUntilHalt();
    check(sim.getSnapshotJson()["registers"][5] == 7, "the page-straddling instruction executes");

    auto syscalls = step::assemble("addi a7, x0, 1024\necall\naddi x5, a0, 0\naddi a7, x0, 93\necall\n");
    syscalls.compiled = true;
    sim.loadProgram(std::move(syscalls));
    // Let ECALL reach EX and discard the speculative fetch before arming the breakpoint.
    sim.runUntilHalt(4);
    sim.setBreakpoints({3});
    sim.runUntilHalt();
    state = sim.getSnapshotJson();
    check(state["reason"] == "breakpoint" && state["pc"] == 8 &&
          state["registers"][10] == 0xffffffdau && state["registers"][5] == 0,
          "the next fetch after a non-exit syscall honors the return-PC breakpoint");
    sim.runUntilHalt();
    state = sim.getSnapshotJson();
    check(state["exitCode"] == -38 && state["registers"][5] == 0xffffffdau,
          "unsupported syscalls return guest ENOSYS and the next instruction sees it");
}

}  // namespace

int main() {
    forwardingAndTrace();
    redirectOverridesStall();
    predictorAndBreakpoints();
    x0AndFaults();
    mixedWidthFetchAndSyscallResume();
    std::cout << "Pipeline timing and architectural state checks passed\n";
}
