#include "c_compiler.hpp"

#include "c_image.hpp"

#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace step {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr char kGcc[] = "/usr/bin/riscv64-unknown-elf-gcc";
constexpr char kObjdump[] = "/usr/bin/riscv64-unknown-elf-objdump";
constexpr char kPicolibc[] = "/usr/lib/picolibc/riscv64-unknown-elf";
constexpr auto kFileLimit = 8u * 1024 * 1024;
constexpr auto kDiagnosticLimit = 32u * 1024;

#if defined(__x86_64__)
constexpr char kLibraryDir[] = "/usr/lib/x86_64-linux-gnu";
constexpr char kInterpreter[] = "/lib64/ld-linux-x86-64.so.2";
#elif defined(__aarch64__)
constexpr char kLibraryDir[] = "/usr/lib/aarch64-linux-gnu";
constexpr char kInterpreter[] = "/lib/ld-linux-aarch64.so.1";
#else
constexpr char kLibraryDir[] = "";
constexpr char kInterpreter[] = "";
#endif

class Workspace {
public:
    Workspace() {
        char name[] = "/tmp/step-c.XXXXXX";
        if (!::mkdtemp(name)) throw CCompileError("无法创建临时编译目录", true);
        path = name;
    }
    ~Workspace() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    fs::path path;
};

class File {
public:
    explicit File(const fs::path& path) : fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)) {}
    ~File() { if (fd >= 0) ::close(fd); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    const int fd;
};

template<class Buffer>
Buffer readFile(const fs::path& path, std::size_t limit, bool truncate = false) {
    const File file(path);
    struct stat status {};
    if (file.fd < 0 || ::fstat(file.fd, &status) < 0 || !S_ISREG(status.st_mode) || status.st_size < 0)
        throw CCompileError("无法读取编译产物");
    auto size = static_cast<std::size_t>(status.st_size);
    if (size > limit) {
        if (!truncate) throw CCompileError("编译产物超过大小上限");
        size = limit;
    }
    Buffer contents(size, 0);
    for (std::size_t done = 0; done < size;) {
        const auto amount = ::read(file.fd, contents.data() + done, size - done);
        if (amount < 0 && errno == EINTR) continue;
        if (amount <= 0) throw CCompileError("无法完整读取编译产物");
        done += static_cast<std::size_t>(amount);
    }
    return contents;
}

std::optional<std::uint32_t> diagnosticLine(std::string_view text) {
    constexpr std::string_view prefix = "main.c:";
    while (!text.empty()) {
        const auto newline = text.find('\n');
        const auto row = text.substr(0, newline);
        if (row.substr(0, prefix.size()) == prefix && row.find("error:") != row.npos) {
            std::uint32_t line = 0;
            const auto end = row.data() + row.size();
            const auto parsed = std::from_chars(row.data() + prefix.size(), end, line);
            if (parsed.ec == std::errc{} && parsed.ptr < end && *parsed.ptr == ':' && line != 0) return line;
        }
        if (newline == text.npos) break;
        text.remove_prefix(newline + 1);
    }
    return std::nullopt;
}

void requireToolchain(const fs::path& runtime) {
    for (const auto* path : {"/usr/bin/bwrap", "/usr/bin/prlimit", kGcc, kObjdump, kInterpreter}) {
        if (::access(path, X_OK) != 0)
            throw CCompileError("缺少 C 编译工具，请在 WSL 安装 gcc-riscv64-unknown-elf、binutils-riscv64-unknown-elf、picolibc-riscv64-unknown-elf 和 bubblewrap。", true);
    }
    for (const auto* part : {"abi.h", "start.S", "console.c", "layout.ld"}) {
        if (::access((runtime / part).c_str(), R_OK) != 0)
            throw CCompileError("缺少 C 运行时资源，请重新构建 STEP。", true);
    }
    if (::access((fs::path(kPicolibc) / "lib/rv32i/ilp32/libc.a").c_str(), R_OK) != 0)
        throw CCompileError("缺少 Picolibc 的 RV32I 标准库，请在 WSL 安装 picolibc-riscv64-unknown-elf。", true);
}

std::vector<std::string> sandbox(const fs::path& work, const fs::path& runtime) {
    std::vector<std::string> args{
        "/usr/bin/prlimit", "--as=805306368:805306368", "--cpu=5:5", "--fsize=8388608:8388608", "--core=0:0", "--nofile=128:128",
        "--", "/usr/bin/bwrap", "--unshare-all", "--unshare-user", "--disable-userns", "--die-with-parent", "--new-session",
        "--clearenv", "--setenv", "PATH", "/usr/bin", "--setenv", "LC_ALL", "C", "--setenv", "TMPDIR", "/tmp",
        "--dev", "/dev", "--size", "67108864", "--tmpfs", "/tmp", "--symlink", "usr/lib", "/lib",
    };
    const auto readonly = [&](std::string_view path) {
        args.insert(args.end(), {"--ro-bind", std::string(path), std::string(path)});
    };
    readonly(kLibraryDir);
    readonly(kInterpreter);
    readonly("/usr/lib/gcc/riscv64-unknown-elf");
    readonly("/usr/lib/riscv64-unknown-elf");
    readonly(kPicolibc);
    readonly(kGcc);
    readonly(kObjdump);
    args.insert(args.end(), {"--ro-bind", runtime.string(), "/runtime", "--bind", work.string(), "/work", "--chdir", "/work", "--"});
    return args;
}

struct SpawnSettings {
    SpawnSettings() {
        if (posix_spawn_file_actions_init(&files) != 0) throw CCompileError("无法初始化编译进程", true);
        if (posix_spawnattr_init(&attributes) != 0) {
            posix_spawn_file_actions_destroy(&files);
            throw CCompileError("无法初始化编译进程", true);
        }
    }
    ~SpawnSettings() {
        posix_spawnattr_destroy(&attributes);
        posix_spawn_file_actions_destroy(&files);
    }
    SpawnSettings(const SpawnSettings&) = delete;
    SpawnSettings& operator=(const SpawnSettings&) = delete;
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attributes;
};

void runTool(std::vector<std::string> args, const fs::path& work, const char* errorMessage) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    char path[] = "PATH=/usr/bin:/bin";
    char locale[] = "LC_ALL=C";
    char* env[] = {path, locale, nullptr};

    const auto out = work / "tool.out";
    const auto err = work / "tool.err";
    SpawnSettings setup;
    if (posix_spawn_file_actions_addopen(&setup.files, STDIN_FILENO, "/dev/null", O_RDONLY, 0) != 0 ||
        posix_spawn_file_actions_addopen(&setup.files, STDOUT_FILENO, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600) != 0 ||
        posix_spawn_file_actions_addopen(&setup.files, STDERR_FILENO, err.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600) != 0 ||
        posix_spawn_file_actions_addclosefrom_np(&setup.files, 3) != 0 ||
        posix_spawnattr_setflags(&setup.attributes, POSIX_SPAWN_SETPGROUP) != 0 ||
        posix_spawnattr_setpgroup(&setup.attributes, 0) != 0)
        throw CCompileError("无法配置编译进程", true);

    pid_t pid = -1;
    const auto rc = posix_spawn(&pid, argv.front(), &setup.files, &setup.attributes, argv.data(), env);
    if (rc != 0) throw CCompileError("无法启动编译进程", true, std::strerror(rc));
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    int status = 0;
    for (;;) {
        const auto result = ::waitpid(pid, &status, WNOHANG);
        if (result == pid) break;
        if (result < 0 && errno != EINTR) throw CCompileError("无法等待编译进程", true);
        if (std::chrono::steady_clock::now() >= deadline) {
            ::kill(-pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            throw CCompileError("编译超时，请缩小程序后重试。");
        }
        std::this_thread::sleep_for(10ms);
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return;
    auto diagnostics = readFile<std::string>(err, kDiagnosticLimit, true);
    if (diagnostics.rfind("bwrap:", 0) == 0 || diagnostics.rfind("prlimit:", 0) == 0)
        throw CCompileError("无法启动隔离编译；请检查 WSL 的 Bubblewrap 和用户命名空间支持。", true, std::move(diagnostics));
    const auto line = diagnosticLine(diagnostics);
    throw CCompileError(errorMessage, false, std::move(diagnostics), line);
}

}  // namespace

CCompileError::CCompileError(const std::string& message, bool unavailable, std::string diagnostics,
                             std::optional<std::uint32_t> line)
    : std::runtime_error(message), unavailable(unavailable), diagnostics(std::move(diagnostics)), line(line) {}

Program compileC(std::string_view source, const std::filesystem::path& runtime) {
    if (source.size() > kCSourceLimit) throw CCompileError("C 源码不能超过 128 KiB。");
    if (source.find_first_not_of(" \t\r\n\v\f") == source.npos) throw CCompileError("请输入 C 源码。");
    requireToolchain(runtime);
    const Workspace job;
    {
        std::ofstream file(job.path / "main.c", std::ios::binary);
        file.write(source.data(), static_cast<std::streamsize>(source.size()));
        file.close();
        if (!file) throw CCompileError("无法写入临时 C 源文件", true);
    }

    auto args = sandbox(job.path, runtime);
    args.insert(args.end(), {kGcc, "-march=rv32i", "-mabi=ilp32", "-mno-relax", "-mstrict-align", "-msmall-data-limit=0",
                             "-std=c17", "-O0", "-ffunction-sections", "-fdata-sections", "-fno-pie", "-no-pie",
                             "-fno-stack-protector", "-fdiagnostics-color=never", "-Werror=implicit-function-declaration",
                             "-nostdlib", "-isystem", std::string(kPicolibc) + "/include",
                             "-L" + std::string(kPicolibc) + "/lib/rv32i/ilp32",
                             "-Wl,--gc-sections,--no-relax,-T,/runtime/layout.ld", "-o", "program.elf",
                             "/runtime/start.S", "main.c", "/runtime/console.c", "-Wl,--start-group", "-lc", "-lm", "-lgcc", "-Wl,--end-group"});
    runTool(std::move(args), job.path, "C 编译或链接失败，请查看编译诊断。");

    args = sandbox(job.path, runtime);
    args.insert(args.end(), {kObjdump, "-d", "-z", "--no-show-raw-insn", "-j", ".text", "program.elf"});
    runTool(std::move(args), job.path, "无法反汇编 C 编译产物。");
    Program program;
    try {
        program = loadCImage(readFile<std::vector<std::uint8_t>>(job.path / "program.elf", kFileLimit),
                             readFile<std::string>(job.path / "tool.out", kFileLimit));
    } catch (const CCompileError&) {
        throw;
    } catch (const std::runtime_error& error) {
        throw CCompileError(error.what());
    }
    const auto exit = program.symbols.find("_exit");
    if (exit == program.symbols.end()) throw CCompileError("C 编译产物缺少退出入口。");
    program.cExitPc = exit->second;
    return program;
}

}  // namespace step
