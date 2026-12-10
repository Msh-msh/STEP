# STEP — See The Execution Pipeline

STEP 是一个逐周期运行的 RISC-V 五级流水线模拟器，支持手写 RV32I 汇编和 C 编译生成的 RV32IMC 程序。C++17 后端在 WSL2 Ubuntu 中运行，Windows 浏览器通过本机 HTTP 打开。网页不依赖 Node.js，首次启动时编辑器为空。

## 在 WSL2 构建和运行

```bash
sudo apt update
sudo apt install -y build-essential cmake
mkdir -p build
cd build
cmake ..
make -j
ctest --output-on-failure
./step_sim
```

打开 Windows 浏览器中的 **[http://localhost:8080](http://localhost:8080)**。如果旧版仍在运行，先在它的 WSL 终端按 `Ctrl+C`，启动新版后刷新网页。也可用 `./step_sim --port 8081` 在 [http://localhost:8081](http://localhost:8081) 运行独立会话。

构建将网页复制到 `step_sim` 旁，可从任意目录启动。仅运行手写汇编时不需要交叉编译工具链。

### C 模式：与 Ripes 相同的 SiFive 工具链

在 x86-64 WSL 中安装 SiFive GCC 8.3.0-2020.04.1 的 Linux 版（与 Ripes 的 Windows 版同版本）：

```bash
sudo apt install -y bubblewrap curl zlib1g
archive=riscv64-unknown-elf-gcc-8.3.0-2020.04.1-x86_64-linux-ubuntu14.tar.gz
mkdir -p "$HOME/.local/opt"
curl -fLO "https://static.dev.sifive.com/dev-tools/$archive"
tar -xzf "$archive" -C "$HOME/.local/opt"
```

也可以将 `STEP_RIPES_TOOLCHAIN` 设为解压后的 Linux 工具链根目录，然后启动服务。后端在 Bubblewrap 隔离环境中运行以下命令，不使用 Windows `.exe`，也不改用其他版本的编译器。C 编译仅接受本机页面的请求；请勿将服务对公网开放。

```bash
riscv64-unknown-elf-c++ -march=rv32imc -mabi=ilp32 -O0 -g -x c main.c -o program.elf -static -lm
riscv64-unknown-elf-objdump -d -z -M numeric program.elf
```

## 操作

- 默认打开 **C 源代码**。直接输入含 `main` 的 C 程序或导入 `.c` 文件，点击 **编译并装载**。成功后显示 **反汇编**，尚未开始执行。每条指令按 **地址、机器码、指令** 三列对齐，函数标签单独占一行，不插入空白行。执行后可在 **C 程序输出** 查看 `printf` 输出和 `main` 返回码。直接执行草稿会先编译装载。编译失败会显示 GCC 诊断和可定位的行号，不覆盖已装载的程序。
- **手写汇编** 支持编辑及导入 `.s` / `.asm`。在手写汇编或反汇编视图点击行号可设置断点。断点按取指 PC 触发，推测取指也可能命中。
- 在 **执行控制** 中选择 **单步**、**多步** 或 **自动运行**。单步推进一个周期并忽略本次断点，多步推进指定周期数。自动运行按设定的周期/秒刷新，启动时打开 **数据通路** 并将整张图适应可见宽度，可随时暂停。多步、自动运行和 **运行至结束** 遇断点都会暂停。**重置** 恢复程序的初始状态，保留断点和微架构设置。
- **数据通路** 上方显示最新完成周期的五级指令及停顿、冲刷状态。点击流水线寄存器可查看该周期结束时的锁存值。**流水线与指标** 提供逐周期轨迹、冒险诊断和 **固定基线** 对比。切换前递或预测器会重置执行，可用同一程序比较指标。
- **寄存器与内存** 可查看 ABI 寄存器名、十六进制 / 有符号十进制值和指定地址范围的字节。

## 模型范围

- C 模式使用 `rv32imc/ilp32` 及工具链自带的 Newlib，保留 ELF 的入口和装载地址。支持 16/32 位混合取指，`M` 运算在 EX 中按一拍建模。标准输入读到 EOF，输出最多保留 16 KiB；文件、网络和其他未实现的系统调用不会转发到宿主机。
- 手写汇编器支持规格所列的 RV32I 指令（含 `fence`）、常见伪指令、标签和数据指示语。`li`、`la`、`call` 展开的多条指令映射至同一源码行。
- 手写汇编的 `.text` 从 `0x00000000` 开始，数据从 `0x10000000` 开始，`ecall`、`ebreak` 为停机指令。两种模式均以 `0x7FFFFFF0` 为栈顶，内存为小端，未初始化字节读作零，非对齐数据访存产生异常。每次运行最多推进至 100,000 个周期。
- 关闭前递时，ID 等待生产者进入 WB，同周期可读回写后的值。开启时，EX/MEM 和 MEM/WB 可旁路到 EX，紧邻的 Load-Use 仍插入一拍气泡。错误路径由 EX 重定向冲刷，优先于停顿。
- 条件分支预测可选静态不跳转、静态跳转、256 项两位饱和计数器 BHT（初始弱不跳转）。只有条件分支计入预测准确率；`jal` 在 IF 使用直接目标，`jalr` 在 EX 解析。**控制冒险冲刷周期** 记录发生控制重定向的周期数；CPI 为总周期数除以已提交指令数。

## 上游与依赖

采用 [skyzh/RISCV-Simulator 的 `pipeline` 分支](https://github.com/skyzh/RISCV-Simulator/tree/0f8a4b9a01f6276ea097905f64b44b8c55a15cb2)，MIT，Copyright © 2019 Alex Chi，原始许可证见 [third_party/LICENSE.skyzh-riscv-simulator](third_party/LICENSE.skyzh-riscv-simulator)。该分支约 1,500 行 C++，用十六进制机器码加载，具有五级流水线、双缓冲寄存器、前递、Load-Use 停顿和预测恢复。审计还检查了 `hehao98/RISCV-Simulator`（偏 RV64/ELF 和缓存）、`Sh0g0-1758/RISCV-Instruction-simulator`（所查最终流水线版本未实现所需的 Load-Use 停顿）和 `kkarun7/riscv-pipeline-simulator`（所查提交只有 CLI 框架）。

STEP 保留上游机器码字段解码、ALU 运算和五阶段时钟结构，将阶段逻辑重构为 `Simulator::loadProgram / reset / stepCycle / runUntilHalt / getSnapshotJson`。新增两遍汇编器、RV32I 语义修正、双缓冲快照与追踪、配置和断点、HTTP 服务与原生网页；不使用上游的交互式 CLI 或十六进制文件加载器。`src/pipeline/` 中的改编代码保留上游署名。

依赖：[cpp-httplib v0.70.0](https://github.com/yhirose/cpp-httplib/tree/v0.70.0) 和 [nlohmann/json v3.12.0](https://github.com/nlohmann/json/tree/v3.12.0)，许可证位于 `third_party/`。
