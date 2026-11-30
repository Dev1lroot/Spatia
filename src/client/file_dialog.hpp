#pragma once
// The system's own file dialog (zenity, else kdialog), run beside the game so that it keeps drawing: Import and
// Export open it. Where there is none (no such program, no desktop, in VR) the game's own file browser is used.
#include <memory>
#include <string>
#include <vector>

namespace spatia {

class FileDialog {
public:
    static bool available();   // (a dialog program and a desktop to show it on)
    // opens it: to pick a file of these kinds (".character" ...) in dir, or (save) to name one, name suggested
    bool start(bool save, const std::string& title, const std::string& dir, const std::string& name, const std::vector<std::string>& kinds);
    bool busy() const;
    // once it has closed: true, and the path chosen ("" if it was cancelled)
    bool finished(std::string& path);

private:
    struct State;
    std::shared_ptr<State> st_;
};

} // namespace spatia
