#include "common/api_server.hpp"
#include "engine/sockets.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>

namespace spatia {

bool privateAddress(const std::string& ip) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (std::sscanf(ip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255) return false;
    return a == 127 || a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

std::string urlDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            o += char(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else o += s[i];
    }
    return o;
}

bool parseHttpRequest(const std::string& text, ApiRequest& out, std::string& token) {
    const size_t headEnd = text.find("\r\n\r\n");
    if (headEnd == std::string::npos) return false;
    const size_t lineEnd = text.find("\r\n");
    const std::string line = text.substr(0, lineEnd);
    const size_t s1 = line.find(' '), s2 = line.rfind(' ');
    if (s1 == std::string::npos || s2 <= s1 || line.compare(s2 + 1, 5, "HTTP/") != 0) return false;
    out.method = line.substr(0, s1);
    std::string target = line.substr(s1 + 1, s2 - s1 - 1);
    const size_t q = target.find('?');
    out.path = target.substr(0, q);
    while (out.path.size() > 1 && out.path.back() == '/') out.path.pop_back();
    if (q != std::string::npos)
        for (size_t a = q + 1; a <= target.size();) {
            size_t b = target.find('&', a);
            if (b == std::string::npos) b = target.size();
            const std::string kv = target.substr(a, b - a);
            const size_t eq = kv.find('=');
            if (!kv.empty()) out.query[urlDecode(kv.substr(0, eq))] = eq == std::string::npos ? "" : urlDecode(kv.substr(eq + 1));
            a = b + 1;
        }
    token.clear();
    size_t at = lineEnd + 2;
    size_t length = 0;
    while (at < headEnd) {
        const size_t e = text.find("\r\n", at);
        const std::string h = text.substr(at, e - at);
        at = e + 2;
        const size_t colon = h.find(':');
        if (colon == std::string::npos) continue;
        std::string name = h.substr(0, colon), value = h.substr(colon + 1);
        for (char& ch : name) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        while (!value.empty() && value.front() == ' ') value.erase(value.begin());
        if (name == "authorization" && value.rfind("Bearer ", 0) == 0) token = value.substr(7);
        if (name == "content-length") length = size_t(std::strtoul(value.c_str(), nullptr, 10));
    }
    if (token.empty())
        if (auto it = out.query.find("token"); it != out.query.end()) token = it->second;
    out.body = text.substr(headEnd + 4, length);
    return out.body.size() == length;
}

ApiServer::~ApiServer() { stop(); }

bool ApiServer::start(uint16_t port, bool lan, const std::string& token, std::string& error) {
    stop();
    if (token.size() < 16) return error = "a token of 16 or more characters is needed", false;
    sock::startup();
    const int fd = int(socket(AF_INET, SOCK_STREAM, 0));
    if (fd < 0) return error = sock::errorText(sock::lastError()), false;
#ifndef _WIN32
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(lan ? INADDR_ANY : INADDR_LOOPBACK);
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0 || ::listen(fd, 8) < 0) {
        error = sock::errorText(sock::lastError());
        sock::closeSocket(fd);
        return false;
    }
    socklen_t len = sizeof addr;
    getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
    fd_ = fd, port_ = ntohs(addr.sin_port), lan_ = lan, token_ = token;
    quit_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void ApiServer::stop() {
    if (fd_ < 0) return;
    quit_ = true;
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    sock::closeSocket(fd_);
    fd_ = -1;
    std::lock_guard<std::mutex> l(mu_);
    for (auto& p : queue_) p->done = true;
    queue_.clear();
}

void ApiServer::serve(const std::function<ApiResponse(const ApiRequest&)>& handle) {
    std::deque<std::shared_ptr<Pending>> todo;
    {
        std::lock_guard<std::mutex> l(mu_);
        todo.swap(queue_);
    }
    for (auto& p : todo) {
        ApiResponse r = handle(p->req);
        std::lock_guard<std::mutex> l(mu_);
        p->res = std::move(r), p->done = true;
    }
    if (!todo.empty()) cv_.notify_all();
}

namespace {
const char* reason(int s) {
    switch (s) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}
bool sendAll(int fd, const std::string& s) {
    size_t at = 0;
    while (at < s.size()) {
        const auto n = ::send(fd, s.data() + at, int(s.size() - at), sock::NO_SIGPIPE);
        if (n <= 0) return false;
        at += size_t(n);
    }
    return true;
}
}   // namespace

void ApiServer::run() {
    while (!quit_) {
        sock::Poll pl{};
        pl.fd = decltype(pl.fd)(fd_), pl.events = POLLIN;
        if (sock::poll(&pl, 1, 200) <= 0) continue;
        sockaddr_in from{};
        socklen_t fl = sizeof from;
        const int c = int(::accept(fd_, reinterpret_cast<sockaddr*>(&from), &fl));
        if (c < 0) continue;
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
        ApiResponse res;
        auto answer = [&] {
            const std::string out = "HTTP/1.1 " + std::to_string(res.status) + " " + reason(res.status) +
                                    "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(res.body.size()) +
                                    "\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n" + res.body;
            sendAll(c, out);
            sock::closeSocket(c);
        };
        if (!privateAddress(ip)) {   // (never the internet, whatever the computer is open to)
            res = {403, R"j({"ok":false,"error":"only this computer and the local network may call it"})j"};
            answer();
            continue;
        }
        // the request: at most 16 KB, within 3 s
        std::string text;
        ApiRequest req;
        std::string token;
        bool parsed = false;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!quit_ && std::chrono::steady_clock::now() < until && text.size() <= 16384) {
            sock::Poll cp{};
            cp.fd = decltype(cp.fd)(c), cp.events = POLLIN;
            if (sock::poll(&cp, 1, 100) <= 0) continue;
            char buf[4096];
            const auto n = ::recv(c, buf, sizeof buf, 0);
            if (n <= 0) break;
            text.append(buf, size_t(n));
            req = {};
            if ((parsed = parseHttpRequest(text, req, token))) break;
        }
        if (!parsed) {
            res = {text.size() > 16384 ? 413 : 400, R"j({"ok":false,"error":"not a request it understands"})j"};
            answer();
            continue;
        }
        req.peer = ip;
        if (token != token_) {
            res = {401, R"j({"ok":false,"error":"the token is missing or wrong (Settings > API shows it)"})j"};
            answer();
            continue;
        }
        // to the game, and back
        auto p = std::make_shared<Pending>();
        p->req = std::move(req);
        {
            std::unique_lock<std::mutex> l(mu_);
            queue_.push_back(p);
            cv_.wait_for(l, std::chrono::seconds(3), [&] { return p->done || quit_.load(); });
            if (p->done) res = p->res;
            else res = {503, R"j({"ok":false,"error":"the game didn't answer in time"})j"};
        }
        answer();
    }
}

} // namespace spatia
