// Minimal self-contained HTTP service that links the bladder solver
// library directly (no third-party dependencies, tiny RSS).
//
//   GET  /health    -> {"status":"ok"}
//   POST /simulate  -> JSON body with K, thresholds, hoseCoeff, targets,
//                      optional levelsN, fdCheckN; returns fracture events,
//                      target equilibria and convergence cross-checks.
#include "../solver/solver.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Tiny JSON value (objects, arrays, doubles, strings, bools, null)
// ---------------------------------------------------------------------------
namespace {

struct Json {
    enum Type { NUL, BOOL, NUM, STR, ARR, OBJ } type = NUL;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<Json> arr;
    std::map<std::string, Json> obj;

    static Json makeNum(double v) { Json j; j.type = NUM; j.num = v; return j; }
    static Json makeStr(const std::string& v) { Json j; j.type = STR; j.str = v; return j; }
    static Json makeBool(bool v) { Json j; j.type = BOOL; j.b = v; return j; }
    static Json makeArr() { Json j; j.type = ARR; return j; }
    static Json makeObj() { Json j; j.type = OBJ; return j; }

    const Json* find(const std::string& k) const {
        if (type != OBJ) return nullptr;
        auto it = obj.find(k);
        return it == obj.end() ? nullptr : &it->second;
    }
};

struct JsonParser {
    const char* s;
    const char* end;
    std::string err;

    JsonParser(const std::string& text) : s(text.c_str()), end(s + text.size()) {}

    void skipWs() { while (s < end && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')) ++s; }

    bool parse(Json& out) {
        skipWs();
        if (!parseValue(out)) return false;
        skipWs();
        if (s != end) { err = "trailing characters"; return false; }
        return true;
    }

    bool parseValue(Json& out) {
        skipWs();
        if (s >= end) { err = "unexpected end"; return false; }
        char c = *s;
        if (c == '{') return parseObject(out);
        if (c == '[') return parseArray(out);
        if (c == '"') { out.type = Json::STR; return parseString(out.str); }
        if (c == 't' || c == 'f') return parseBool(out);
        if (c == 'n') return parseNull(out);
        return parseNumber(out);
    }

    bool parseObject(Json& out) {
        out.type = Json::OBJ;
        ++s;  // {
        skipWs();
        if (s < end && *s == '}') { ++s; return true; }
        while (true) {
            skipWs();
            if (s >= end || *s != '"') { err = "expected key string"; return false; }
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (s >= end || *s != ':') { err = "expected ':'"; return false; }
            ++s;
            Json val;
            if (!parseValue(val)) return false;
            out.obj[key] = val;
            skipWs();
            if (s >= end) { err = "unterminated object"; return false; }
            if (*s == ',') { ++s; continue; }
            if (*s == '}') { ++s; return true; }
            err = "expected ',' or '}'";
            return false;
        }
    }

    bool parseArray(Json& out) {
        out.type = Json::ARR;
        ++s;  // [
        skipWs();
        if (s < end && *s == ']') { ++s; return true; }
        while (true) {
            Json val;
            if (!parseValue(val)) return false;
            out.arr.push_back(std::move(val));
            skipWs();
            if (s >= end) { err = "unterminated array"; return false; }
            if (*s == ',') { ++s; continue; }
            if (*s == ']') { ++s; return true; }
            err = "expected ',' or ']'";
            return false;
        }
    }

    bool parseString(std::string& out) {
        ++s;  // opening quote
        while (s < end && *s != '"') {
            char c = *s++;
            if (c == '\\') {
                if (s >= end) { err = "bad escape"; return false; }
                char e = *s++;
                switch (e) {
                    case 'n': out.push_back('\n'); break;
                    case 't': out.push_back('\t'); break;
                    case 'r': out.push_back('\r'); break;
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        if (s >= end) { err = "unterminated string"; return false; }
        ++s;  // closing quote
        return true;
    }

    bool parseBool(Json& out) {
        if (end - s >= 4 && std::strncmp(s, "true", 4) == 0) {
            out.type = Json::BOOL; out.b = true; s += 4; return true;
        }
        if (end - s >= 5 && std::strncmp(s, "false", 5) == 0) {
            out.type = Json::BOOL; out.b = false; s += 5; return true;
        }
        err = "bad literal";
        return false;
    }

    bool parseNull(Json& out) {
        if (end - s >= 4 && std::strncmp(s, "null", 4) == 0) {
            out.type = Json::NUL; s += 4; return true;
        }
        err = "bad literal";
        return false;
    }

    bool parseNumber(Json& out) {
        const char* start = s;
        if (*s == '-' || *s == '+') ++s;
        bool any = false;
        while (s < end && (std::isdigit(static_cast<unsigned char>(*s)) ||
                           *s == '.' || *s == 'e' || *s == 'E' ||
                           *s == '+' || *s == '-')) { ++s; any = true; }
        if (!any) { err = "bad number"; return false; }
        std::string tok(start, s - start);
        try {
            out.type = Json::NUM;
            out.num = std::stod(tok);
        } catch (...) {
            err = "bad number";
            return false;
        }
        return true;
    }
};

// Serialisation (deterministic, compact enough for API consumers).
std::string escapeJson(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 2);
    for (char c : in) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c);
        }
    }
    return out;
}

std::string num(double v) {
    if (std::isfinite(v)) {
        char buf[40];
        std::snprintf(buf, sizeof(buf), "%.10g", v);
        return buf;
    }
    return "null";
}

std::string dump(const Json& j) {
    switch (j.type) {
        case Json::NUL: return "null";
        case Json::BOOL: return j.b ? "true" : "false";
        case Json::NUM: return num(j.num);
        case Json::STR: return "\"" + escapeJson(j.str) + "\"";
        case Json::ARR: {
            std::string out = "[";
            for (std::size_t i = 0; i < j.arr.size(); ++i) {
                if (i) out += ",";
                out += dump(j.arr[i]);
            }
            return out + "]";
        }
        case Json::OBJ: {
            std::string out = "{";
            bool first = true;
            for (const auto& kv : j.obj) {
                if (!first) out += ",";
                first = false;
                out += "\"" + escapeJson(kv.first) + "\":" + dump(kv.second);
            }
            return out + "}";
        }
    }
    return "null";
}

// ---------------------------------------------------------------------------
// Request -> solver
// ---------------------------------------------------------------------------
Json errorResponse(const std::string& msg) {
    Json out = Json::makeObj();
    out.obj["error"] = Json::makeStr(msg);
    return out;
}

Json runSimulation(const Json& req) {
    bladder::Params par;

    if (const Json* v = req.find("K")) {
        if (v->type != Json::NUM) return errorResponse("K must be a number");
        par.K = v->num;
    }
    if (const Json* v = req.find("hoseCoeff")) {
        if (v->type != Json::NUM) return errorResponse("hoseCoeff must be a number");
        par.hoseCoeff = v->num;
    }
    if (const Json* v = req.find("thresholds")) {
        if (v->type != Json::ARR || v->arr.size() != bladder::NUM_STRAPS)
            return errorResponse("thresholds must be an array of 4 numbers");
        for (int i = 0; i < bladder::NUM_STRAPS; ++i) {
            if (v->arr[i].type != Json::NUM)
                return errorResponse("threshold entries must be numbers");
            par.threshold[i] = v->arr[i].num;
        }
    }
    if (const Json* v = req.find("targets")) {
        if (v->type != Json::ARR || v->arr.empty())
            return errorResponse("targets must be a non-empty array");
        par.targets.clear();
        for (const Json& t : v->arr) {
            if (t.type != Json::NUM) return errorResponse("target entries must be numbers");
            par.targets.push_back(t.num);
        }
    } else {
        return errorResponse("targets is required");
    }
    if (const Json* v = req.find("levelsN")) {
        if (v->type != Json::ARR || v->arr.empty())
            return errorResponse("levelsN must be a non-empty array");
        par.levelsN.clear();
        for (const Json& t : v->arr) {
            if (t.type != Json::NUM) return errorResponse("levelsN entries must be integers");
            par.levelsN.push_back(static_cast<int>(t.num));
        }
    }
    if (const Json* v = req.find("fdCheckN")) {
        if (v->type != Json::NUM) return errorResponse("fdCheckN must be an integer");
        par.fdCheckN = static_cast<int>(v->num);
    }

    bladder::FullResult res = bladder::simulate(par);
    if (!res.error.empty()) return errorResponse(res.error);

    Json out = Json::makeObj();
    Json events = Json::makeArr();
    for (const auto& ev : res.primary.events) {
        Json e = Json::makeObj();
        Json straps = Json::makeArr();
        for (int s : ev.straps) straps.arr.push_back(Json::makeNum(s));
        e.obj["straps"] = straps;
        e.obj["V"] = Json::makeNum(ev.V);
        e.obj["pressureBefore"] = Json::makeNum(ev.pressureBefore);
        e.obj["pressureAfter"] = Json::makeNum(ev.pressureAfter);
        events.arr.push_back(e);
    }
    out.obj["events"] = events;

    Json points = Json::makeArr();
    for (const auto& tp : res.primary.targetPoints) {
        Json t = Json::makeObj();
        t.obj["V"] = Json::makeNum(tp.V);
        t.obj["pressure"] = Json::makeNum(tp.pressure);
        Json intact = Json::makeArr();
        for (int s : tp.intact) intact.arr.push_back(Json::makeNum(s));
        t.obj["intact"] = intact;
        points.arr.push_back(t);
    }
    out.obj["targetPoints"] = points;

    Json conv = Json::makeArr();
    for (const auto& c : res.convergence) {
        Json row = Json::makeObj();
        row.obj["levelN"] = Json::makeNum(c.levelN);
        auto pushArr = [](const std::vector<double>& vv) {
            Json a = Json::makeArr();
            for (double x : vv) a.arr.push_back(Json::makeNum(x));
            return a;
        };
        row.obj["breakV"] = pushArr(c.breakV);
        row.obj["pressureBefore"] = pushArr(c.pBefore);
        row.obj["pressureAfter"] = pushArr(c.pAfter);
        row.obj["targetPressure"] = pushArr(c.targetP);
        row.obj["fdMaxAbsCompliance"] = Json::makeNum(c.fdMaxAbsPressure);
        row.obj["fdIterations"] = Json::makeNum(c.fdMaxIterations);
        row.obj["peakMemoryBytes"] = Json::makeNum(static_cast<double>(c.peakMemoryBytes));
        conv.arr.push_back(row);
    }
    out.obj["convergence"] = conv;
    out.obj["peakMemoryBytes"] = Json::makeNum(static_cast<double>(res.peakMemoryBytes));
    out.obj["memoryLimitBytes"] =
        Json::makeNum(static_cast<double>(bladder::MEMORY_LIMIT_BYTES));
    return out;
}

// ---------------------------------------------------------------------------
// HTTP plumbing
// ---------------------------------------------------------------------------
constexpr int MAX_BODY = 1 << 20;  // 1 MiB request cap

void sendAll(int fd, const std::string& data) {
    const char* p = data.data();
    std::size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::send(fd, p + off, data.size() - off, MSG_NOSIGNAL);
        if (n <= 0) {
            if (errno == EINTR) continue;
            return;
        }
        off += static_cast<std::size_t>(n);
    }
}

void respond(int fd, int status, const std::string& reason, const Json& body) {
    const std::string payload = dump(body);
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << status << " " << reason << "\r\n"
        << "Content-Type: application/json\r\n"
        << "Content-Length: " << payload.size() << "\r\n"
        << "Connection: close\r\n\r\n";
    sendAll(fd, hdr.str());
    sendAll(fd, payload);
}

std::string readRequest(int fd) {
    std::string buf;
    char chunk[4096];
    while (buf.find("\r\n\r\n") == std::string::npos) {
        ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            if (errno == EINTR) continue;
            return buf;
        }
        buf.append(chunk, static_cast<std::size_t>(n));
        if (buf.size() > MAX_BODY) return buf;
    }
    // Read any declared body beyond the headers.
    std::size_t headerEnd = buf.find("\r\n\r\n") + 4;
    std::size_t contentLength = 0;
    std::size_t pos = buf.find("Content-Length:");
    if (pos == std::string::npos) pos = buf.find("content-length:");
    if (pos != std::string::npos) {
        contentLength = static_cast<std::size_t>(
            std::strtoul(buf.c_str() + pos + 15, nullptr, 10));
    }
    while (buf.size() < headerEnd + contentLength) {
        if (buf.size() >= MAX_BODY) break;
        ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            if (errno == EINTR) continue;
            break;
        }
        buf.append(chunk, static_cast<std::size_t>(n));
    }
    return buf;
}

void handleConnection(int fd) {
    std::string raw = readRequest(fd);
    if (raw.empty()) { respond(fd, 400, "Bad Request", errorResponse("empty request")); return; }

    std::istringstream lineStream(raw);
    std::string method, target, version;
    lineStream >> method >> target >> version;

    if (method == "GET" && (target == "/health" || target == "/healthz")) {
        Json ok = Json::makeObj();
        ok.obj["status"] = Json::makeStr("ok");
        respond(fd, 200, "OK", ok);
        return;
    }
    if (method != "POST" || target != "/simulate") {
        respond(fd, 404, "Not Found", errorResponse("use POST /simulate or GET /health"));
        return;
    }
    std::size_t headerEnd = raw.find("\r\n\r\n");
    if (headerEnd == std::string::npos) {
        respond(fd, 400, "Bad Request", errorResponse("malformed HTTP headers"));
        return;
    }
    std::string body = raw.substr(headerEnd + 4);
    if (body.size() > MAX_BODY) {
        respond(fd, 413, "Payload Too Large", errorResponse("body exceeds 1 MiB"));
        return;
    }
    Json req;
    JsonParser parser(body);
    if (!parser.parse(req)) {
        respond(fd, 400, "Bad Request",
                errorResponse("invalid JSON: " + parser.err));
        return;
    }
    if (req.type != Json::OBJ) {
        respond(fd, 400, "Bad Request", errorResponse("JSON body must be an object"));
        return;
    }
    respond(fd, 200, "OK", runSimulation(req));
}

volatile sig_atomic_t g_stop = 0;
void onSignal(int) { g_stop = 1; }

}  // namespace

int main(int argc, char** argv) {
    int port = 8080;
    if (argc > 1) port = std::atoi(argv[1]);
    if (const char* envPort = std::getenv("PORT")) {
        int p = std::atoi(envPort);
        if (p > 0) port = p;
    }

    // Ignore SIGPIPE; clean shutdown on SIGTERM/SIGINT.
    ::signal(SIGPIPE, SIG_IGN);
    ::signal(SIGTERM, onSignal);
    ::signal(SIGINT, onSignal);

    int serverFd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (serverFd < 0) { std::perror("socket"); return 1; }
    int yes = 1;
    ::setsockopt(serverFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (::bind(serverFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::perror("bind");
        return 1;
    }
    if (::listen(serverFd, 16) < 0) { std::perror("listen"); return 1; }
    std::fprintf(stderr, "bladder solver service listening on :%d\n", port);

    while (!g_stop) {
        sockaddr_in cli{};
        socklen_t cliLen = sizeof(cli);
        int fd = ::accept(serverFd, reinterpret_cast<sockaddr*>(&cli), &cliLen);
        if (fd < 0) {
            if (errno == EINTR) break;
            continue;
        }
        handleConnection(fd);
        ::close(fd);
    }
    ::close(serverFd);
    return 0;
}
