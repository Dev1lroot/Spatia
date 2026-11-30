#pragma once
// The local API: a little HTTP server in the game, so a player's own programs (a script on their PC, a stream deck,
// an ESP32 on their network) can switch their avatar's emotions, toggles and the rest (docs/api.md).
//
// Off unless the player turns it on (Settings > API). It listens on this computer only (127.0.0.1), or on the local
// network, and then answers only addresses that are private (10/8, 172.16/12, 192.168/16, 169.254/16, loopback):
// never the internet. Every request needs the player's token (Authorization: Bearer <token>, or ?token=<token>), so a
// web page open in a browser can't use it either. Requests are small (16 KB at most) and answered one at a time: the
// server's thread reads each one, the game answers it on its own thread (between frames), the server writes it back.
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace spatia {

struct ApiRequest {
    std::string method, path;                  // "GET", "/api/v1/emotion"
    std::map<std::string, std::string> query;  // (decoded)
    std::string body;                          // (JSON, for POST)
    std::string peer;                          // its address
};
struct ApiResponse {
    int status = 200;
    std::string body;                          // (JSON)
};

bool privateAddress(const std::string& ipv4);  // loopback, 10/8, 172.16/12, 192.168/16, 169.254/16
std::string urlDecode(const std::string& s);
// a request's text parsed (false: not HTTP as wanted); its token checked separately
bool parseHttpRequest(const std::string& text, ApiRequest& out, std::string& token);

class ApiServer {
public:
    ~ApiServer();
    // lan: on every address of this computer (private callers only), else 127.0.0.1 alone; port 0: any free one
    bool start(uint16_t port, bool lan, const std::string& token, std::string& error);
    void stop();
    bool running() const { return fd_ >= 0; }
    uint16_t port() const { return port_; }
    // the game's side: each request waiting is answered by handle (call every frame)
    void serve(const std::function<ApiResponse(const ApiRequest&)>& handle);

private:
    void run();
    struct Pending {
        ApiRequest req;
        ApiResponse res;
        bool done = false;
    };
    std::thread thread_;
    std::atomic<bool> quit_{false};
    int fd_ = -1;
    uint16_t port_ = 0;
    bool lan_ = false;
    std::string token_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::shared_ptr<Pending>> queue_;
};

} // namespace spatia
