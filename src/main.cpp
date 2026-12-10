#include "c_compiler.hpp"
#include "simulator.hpp"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string_view>
#include <utility>

namespace {
using nlohmann::json;
using httplib::Request;
using httplib::Response;

constexpr std::size_t kSourceLimit = 1u << 20;
constexpr std::uint64_t kMaxAddress = 0xffffffffu;

void send(Response& res, const json& value, int status = 200) {
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(value.dump(-1, ' ', false, json::error_handler_t::replace), "application/json; charset=utf-8");
}

void fail(Response& res, int status, std::string_view message) {
    send(res, {{"error", message}}, status);
}

bool isJson(std::string_view type) {
    type = type.substr(0, type.find(';'));
    while (!type.empty() && (type.back() == ' ' || type.back() == '\t')) type.remove_suffix(1);
    constexpr std::string_view expected = "application/json";
    return std::equal(type.begin(), type.end(), expected.begin(), expected.end(), [](char a, char b) {
        return (a >= 'A' && a <= 'Z' ? a + ('a' - 'A') : a) == b;
    });
}

bool localCompilerRequest(const Request& req, int port) {
    if (req.remote_addr != "127.0.0.1" && req.remote_addr != "::1" && req.remote_addr != "::ffff:127.0.0.1")
        return false;
    const auto host = req.get_header_value("Host");
    const auto suffix = ':' + std::to_string(port);
    if (host != "localhost" + suffix && host != "127.0.0.1" + suffix && host != "[::1]" + suffix) return false;
    return !req.has_header("Origin") || req.get_header_value("Origin") == "http://" + host;
}

std::uint32_t integer(const json& input, std::string_view key, std::uint32_t low, std::uint32_t high) {
    if (input.is_number_integer() && (input.is_number_unsigned() || input.get<std::int64_t>() >= 0)) {
        const auto count = input.get<std::uint64_t>();
        if (count >= low && count <= high) return static_cast<std::uint32_t>(count);
    }
    throw std::invalid_argument(std::string(key) + " must be an integer between " +
                                std::to_string(low) + " and " + std::to_string(high));
}

std::uint32_t query(const Request& req, const char* key, std::uint32_t fallback,
                    std::uint32_t low, std::uint32_t high, bool allowHex = false) {
    if (!req.has_param(key)) return fallback;
    const auto raw = req.get_param_value(key);
    std::string_view value = raw;
    int base = 10;
    if (allowHex && (value.substr(0, 2) == "0x" || value.substr(0, 2) == "0X")) {
        base = 16;
        value.remove_prefix(2);
    }
    std::uint32_t result = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result, base);
    if (parsed.ec != std::errc{} || parsed.ptr != end || result < low || result > high)
        throw std::invalid_argument(std::string("Invalid ") + key + " parameter");
    return result;
}

std::vector<std::uint32_t> lines(const json& value) {
    if (!value.is_array()) throw std::invalid_argument("Breakpoints must be an array of source line numbers");
    std::vector<std::uint32_t> result;
    result.reserve(value.size());
    for (const auto& item : value) result.push_back(integer(item, "Breakpoint line", 1, kSourceLimit + 1));
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

step::Predictor predictor(const json& value) {
    if (value == "not-taken") return step::Predictor::NotTaken;
    if (value == "taken") return step::Predictor::Taken;
    if (value == "bht") return step::Predictor::Bht;
    throw std::invalid_argument("Predictor must be not-taken, taken or bht");
}

struct Session {
    std::mutex lock;
    step::Simulator sim;
    std::string source;
    std::string disassembly;
    std::string_view language = "asm";
    json sourceMap = json::array();
    std::vector<std::uint32_t> breakpoints;

    json state() const {
        auto response = sim.getSnapshotJson();
        response["source"] = source;
        response["sourceMap"] = sourceMap;
        if (language == "c") response["disassembly"] = disassembly;
        response["breakpoints"] = breakpoints;
        response["language"] = language;
        return response;
    }

    json load(step::Program program, std::string text, std::string_view mode,
              std::vector<std::uint32_t> requested = {}) {
        auto map = json::array();
        map.get_ref<json::array_t&>().reserve(program.sourceMap.size());
        for (const auto& [pc, loc] : program.sourceMap)
            map.push_back({{"pc", pc}, {"line", loc.line}, {"text", loc.text}});
        disassembly = std::move(program.disassembly);
        sim.loadProgram(std::move(program));
        sim.setBreakpoints(requested);
        breakpoints = std::move(requested);
        source = std::move(text);
        sourceMap = std::move(map);
        language = mode;
        return state();
    }
};

void bindApi(httplib::Server& server, Session& session, int port) {
    const auto get = [&](const char* path, auto action) {
        server.Get(path, [&session, action](const Request& req, Response& res) {
            try {
                const std::lock_guard guard(session.lock);
                send(res, action(req));
            } catch (const std::invalid_argument& e) {
                fail(res, 400, e.what());
            }
        });
    };
    const auto post = [&](const char* path, auto action, bool localOnly = false) {
        server.Post(path, [&session, action, localOnly, port](const Request& req, Response& res) {
            try {
                if (localOnly && !localCompilerRequest(req, port)) {
                    fail(res, 403, "C 编译仅允许从本机 localhost 页面发起。");
                    return;
                }
                if (!isJson(req.get_header_value("Content-Type"))) {
                    fail(res, 415, "Use Content-Type: application/json");
                    return;
                }
                const auto body = req.body.empty() ? json::object() : json::parse(req.body, nullptr, false);
                if (!body.is_object()) {
                    fail(res, 400, "Expected a JSON object");
                    return;
                }
                const std::lock_guard guard(session.lock);
                send(res, action(body));
            } catch (const step::AssemblyError& e) {
                send(res, {{"error", e.what()}, {"line", e.line}}, 422);
            } catch (const step::CCompileError& e) {
                json error = {{"error", e.what()}};
                if (e.line) error["line"] = *e.line;
                if (!e.diagnostics.empty()) error["diagnostics"] = e.diagnostics;
                send(res, error, e.unavailable ? 503 : 422);
            } catch (const std::invalid_argument& e) {
                fail(res, 400, e.what());
            }
        });
    };

    get("/api/state", [&session](const Request&) { return session.state(); });
    get("/api/trace", [&session](const Request& req) {
        return session.sim.getTraceJson(query(req, "from", 1, 1, step::Simulator::kCycleLimit + 1),
                                        query(req, "count", 64, 1, 256));
    });
    get("/api/memory", [&session](const Request& req) {
        const auto address = query(req, "address", step::kDataBase, 0, kMaxAddress, true);
        const auto length = query(req, "length", 64, 1, 1024);
        if (std::uint64_t{address} + length > kMaxAddress + 1)
            throw std::invalid_argument("Memory range exceeds the 32-bit address space");
        return json{{"address", address}, {"bytes", session.sim.readMemory(address, length)}};
    });
    post("/api/load", [&session](const json& body) {
        const auto source = body.find("source");
        if (source == body.end() || !source->is_string()) throw std::invalid_argument("source must be a string");
        const auto& text = source->get_ref<const std::string&>();
        if (text.size() > kSourceLimit) throw std::invalid_argument("Assembly source exceeds 1 MiB");
        auto requested = body.contains("breakpoints") ? lines(body["breakpoints"]) : std::vector<std::uint32_t>{};
        return session.load(step::assemble(text), text, "asm", std::move(requested));
    });
    post("/api/compile", [&session](const json& body) {
        const auto source = body.find("source");
        if (source == body.end() || !source->is_string()) throw std::invalid_argument("源代码必须为字符串");
        const auto& text = source->get_ref<const std::string&>();
        return session.load(step::compileC(text), text, "c");
    }, true);
    post("/api/step", [&session](const json&) {
        session.sim.stepCycle();
        return session.sim.getSnapshotJson();
    });
    post("/api/run", [&session](const json& body) {
        const auto limit = step::Simulator::kCycleLimit;
        session.sim.runUntilHalt(body.contains("cycles") ? integer(body["cycles"], "cycles", 1, limit) : limit);
        return session.sim.getSnapshotJson();
    });
    post("/api/reset", [&session](const json&) {
        session.sim.reset();
        return session.sim.getSnapshotJson();
    });
    post("/api/config", [&session](const json& body) {
        auto config = session.sim.config();
        if (body.contains("forwarding")) {
            if (!body["forwarding"].is_boolean()) throw std::invalid_argument("forwarding must be true or false");
            config.forwarding = body["forwarding"].get<bool>();
        }
        if (body.contains("predictor")) config.predictor = predictor(body["predictor"]);
        session.sim.configure(config);
        return session.sim.getSnapshotJson();
    });
    post("/api/breakpoints", [&session](const json& body) {
        if (!body.contains("lines")) throw std::invalid_argument("Provide a lines array");
        auto requested = lines(body["lines"]);
        session.sim.setBreakpoints(requested);
        session.breakpoints = std::move(requested);
        return session.sim.getSnapshotJson();
    });
}

}  // namespace

int main(int argc, char** argv) {
    int port = 8080;
    if (argc != 1) {
        bool valid = false;
        if (argc == 3 && std::string_view(argv[1]) == "--port") {
            const std::string_view value(argv[2]);
            const auto end = value.data() + value.size();
            const auto result = std::from_chars(value.data(), end, port);
            valid = result.ec == std::errc{} && result.ptr == end && port >= 1 && port <= 65535;
        }
        if (!valid) {
            std::cerr << "用法：step_sim [--port 端口]\n";
            return 1;
        }
    }
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) {
        std::cerr << "无法定位 step_sim：" << ec.message() << '\n';
        return 1;
    }
    const auto web = exe.parent_path() / "web";
    Session session;
    httplib::Server server;
    server.set_payload_max_length(8 * kSourceLimit);
    server.set_file_extension_and_mimetype_mapping("html", "text/html; charset=utf-8");
    server.set_file_extension_and_mimetype_mapping("css", "text/css; charset=utf-8");
    server.set_file_extension_and_mimetype_mapping("js", "text/javascript; charset=utf-8");
    server.set_file_extension_and_mimetype_mapping("svg", "image/svg+xml");
    server.set_file_extension_and_mimetype_mapping("png", "image/png");
    server.set_file_extension_and_mimetype_mapping("jpg", "image/jpeg");
    server.set_file_extension_and_mimetype_mapping("webp", "image/webp");
    if (!server.set_mount_point("/", web.string(), {{"Cache-Control", "no-cache"}})) {
        std::cerr << "无法加载网页资源：" << web << '\n';
        return 1;
    }
    bindApi(server, session, port);
    server.set_error_handler([](const Request& req, Response& res) {
        if (req.path.compare(0, 5, "/api/") == 0 && res.body.empty()) {
            const auto status = res.status;
            fail(res, status, status == 404 ? "未知的 API 接口" : "HTTP 请求失败");
        }
    });
    if (!server.bind_to_port("0.0.0.0", port)) {
        std::cerr << "STEP 无法监听端口 " << port << '\n';
        return 1;
    }
    std::cout << "STEP — http://localhost:" << port << std::endl;
    return server.listen_after_bind() ? 0 : 1;
}
