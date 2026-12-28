#pragma once
// A floating browser screen's page, drawn by a browser of the player's choice (Settings > Browser): Firefox (Gecko),
// or Raccoon, the ecosystem's own (a small program beside the game, tools/raccoon-screen: started for each screen, it
// sends the page's pictures over the loopback and takes the clicks, the wheel and the keys).
//
// Firefox has no way to be embedded on the desktop, so each browser screen runs one of its own: headless (no window),
// with a profile made for it (thrown away after), driven over Marionette, Firefox's remote protocol on the loopback:
// the page is opened at the screen's URL and its picture taken again and again (as fast as Firefox gives them, ~10-30
// a second), and clicks, the wheel and typing are sent to it. Its sound plays from Firefox itself, on this machine.
// A screen for everyone has everyone's own Firefox open the same URL (what each one then clicks is theirs).
#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace spatia {

// the sites a browser opens without "unknown sources" (Settings > Browser): well-known public ones, and theirs
const std::vector<std::string>& knownSites();
bool knownSite(const std::string& url);        // (its host one of them, or under one)
std::string normaliseUrl(const std::string& typed);   // "youtube.com" -> https://youtube.com; words -> a search

enum class BrowserKind : uint8_t { Firefox, Raccoon };
const char* browserName(BrowserKind k);

class Browser {
public:
    Browser(int width, int height, BrowserKind kind);
    ~Browser();
    static bool available(BrowserKind kind);   // it is installed (Raccoon: its program is beside the game)
    BrowserKind kind() const { return kind_; }
    // a page that may be opened whatever its site is (the host's stream: "http://127.0.0.1:1234"; "" none)
    void allow(const std::string& origin);
    void open(const std::string& url);
    const std::string& url() const { return url_; }
    // the page's latest picture, if a newer one came (RGBA, width x height, top row first)
    bool takeFrame(std::vector<uint8_t>& rgba, int& w, int& h);
    void click(float u, float v);     // where on the page (0..1 from its top left)
    void scroll(float u, float v, float dy);
    void type(const std::string& utf8);
    void key(const std::string& webdriverKey);   // "" Enter, "" Backspace ...
    std::string status() const;       // ("" while it works; why not, else)
    std::string pageUrl() const;      // where the page really is now (links clicked take it elsewhere)
    std::atomic<bool> anySite{false}; // (else: a page that goes off the known sites is taken back to a blank one)
    // a text field on the page has the focus now (an input, a textarea, something editable): the floating keyboard
    // shows for it. Asked of the page a few times a second, and soon after each click
    bool editing() const { return editing_; }

private:
    void run();
    void runFirefox();
    void runRaccoon();
    bool launch(std::vector<std::string> args, const std::vector<std::pair<std::string, std::string>>& env);
    void finish(int patienceMs);   // (the program told to go, and made to if it doesn't)
    bool allowed(const std::string& url) const;
    bool send(const std::string& cmd, const std::string& params, std::string* result);
    int w_, h_;
    BrowserKind kind_;
    std::string url_, origin_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::pair<std::string, std::string>> queue_;   // commands for the page: name, JSON params
    std::vector<uint8_t> frame_;
    bool fresh_ = false;
    int fw_ = 0, fh_ = 0;
    std::string status_ = "starting ...";
    int pid_ = -1, sock_ = -1, msgId_ = 1;
    void* proc_ = nullptr;   // (Windows: its process handle)
    std::string profile_, inbox_, pageUrl_;
    std::atomic<bool> editing_{false};
    bool askFocus_ = false;   // (a click sent: the focus asked again soon)
};

} // namespace spatia
