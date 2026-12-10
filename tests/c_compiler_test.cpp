#include "c_compiler.hpp"
#include "simulator.hpp"

#include <nlohmann/json.hpp>

#include <iostream>
#include <stdexcept>

namespace {

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void checkProgram(const std::filesystem::path& runtime) {
    auto program = step::compileC(R"(
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

volatile int factors[] = {6, 7};
static int result;

static int product(int left, int right) {
    return left * right;
}

int main(void) {
    int* number = malloc(sizeof(int));
    if (!number || result != 0 || errno != 0) return 90;
    result = *number = product(factors[0], factors[1]);
    printf("结果：%d\n", *number);
    free(number);
    return -3;
}
)", runtime);
    const auto mainPc = program.symbols.at("main");
    const auto line = program.sourceMap.at(mainPc).line;
    step::Simulator simulation;
    simulation.loadProgram(std::move(program));
    simulation.setBreakpoints({line});
    simulation.stepCycle();
    check(simulation.getSnapshotJson()["metrics"]["cycles"] == 1, "C executable advances one cycle");
    simulation.runUntilHalt(4);
    check(simulation.getSnapshotJson()["metrics"]["cycles"] == 5, "C executable advances four more cycles");
    simulation.runUntilHalt(10'000);
    auto state = simulation.getSnapshotJson();
    check(state["reason"] == "breakpoint" && state["nextIf"]["pc"] == mainPc,
          "disassembly breakpoint pauses before fetching main");
    const auto pausedCycle = state["metrics"]["cycles"].get<unsigned>();
    check(pausedCycle < 10'005, "bounded execution stops early at the breakpoint");
    simulation.stepCycle();
    check(simulation.getSnapshotJson()["metrics"]["cycles"] == pausedCycle + 1,
          "single cycle execution advances through the paused breakpoint");
    simulation.setBreakpoints({}); // Ignore later speculative fetches of the same PC.
    simulation.runUntilHalt();
    state = simulation.getSnapshotJson();
    if (state["exitCode"] != -3 || state["output"] != "结果：42\n")
        std::cerr << state["detail"] << " / " << state["output"] << " / " << state["exitCode"] << '\n';
    check(state["reason"] == "halted" && state["exitCode"] == -3 && state["output"] == "结果：42\n",
          "compiled RV32I C executes libc and returns a signed exit status");
    simulation.reset();
    state = simulation.getSnapshotJson();
    check(state["exitCode"].is_null() && state["output"] == "", "reset clears C output and exit status");
}

void checkDiagnostic(const std::filesystem::path& runtime) {
    try {
        (void)step::compileC("int main(void) {\n    return missing_value;\n}\n", runtime);
    } catch (const step::CCompileError& error) {
        if (error.line != 2) std::cerr << error.diagnostics << '\n';
        check(!error.unavailable && error.line == 2 && error.diagnostics.find("missing_value") != std::string::npos,
              "compiler reports the offending C source line and diagnostic");
        return;
    }
    throw std::runtime_error("invalid C must not produce an executable");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        checkProgram(argv[1]);
        checkDiagnostic(argv[1]);
        std::cout << "C compiler, disassembly breakpoints, stdout and diagnostics passed\n";
    } catch (const step::CCompileError& error) {
        std::cerr << error.what() << '\n' << error.diagnostics << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
