#include "client/binds.hpp"
#include <GLFW/glfw3.h>
#include <cctype>

namespace spatia {

namespace {
struct Info {
    const char *name, *label;
    std::array<int, 2> keys;
};
const Info INFO[int(Act::Count)] = {
    {"forward", "Walk forward", {GLFW_KEY_W, GLFW_KEY_UP}},       {"back", "Walk back", {GLFW_KEY_S, GLFW_KEY_DOWN}},
    {"left", "Step left", {GLFW_KEY_A, GLFW_KEY_LEFT}},           {"right", "Step right", {GLFW_KEY_D, GLFW_KEY_RIGHT}},
    {"jump", "Jump", {GLFW_KEY_SPACE, 0}},                        {"run", "Run (held)", {GLFW_KEY_LEFT_SHIFT, 0}},
    {"grab", "Pick up, press, let go", {GLFW_KEY_E, 0}},          {"remove", "Take away (a model, a screen)", {GLFW_KEY_DELETE, 0}},
    {"chat", "Chat", {GLFW_KEY_T, GLFW_KEY_ENTER}},               {"talk", "Push to talk", {GLFW_KEY_V, 0}},
    {"emotions", "Emotions", {GLFW_KEY_Q, 0}},                    {"screenshot", "Screenshot", {GLFW_KEY_F12, GLFW_KEY_PRINT_SCREEN}},
    {"record", "Record a video (again: stop)", {GLFW_KEY_F9, 0}},
    {"crouch", "Crouch (again: stand up)", {GLFW_KEY_C, 0}},      {"poses", "Poses (sit, lie down, crawl ...)", {GLFW_KEY_P, 0}},
};
} // namespace

const char* actName(Act a) { return INFO[int(a)].name; }
const char* actLabel(Act a) { return INFO[int(a)].label; }
std::array<int, 2> actDefault(Act a) { return INFO[int(a)].keys; }

std::array<int, 2> binding(const Settings& s, Act a) {
    auto it = s.binds.find(actName(a));
    return it != s.binds.end() ? it->second : actDefault(a);
}

bool held(GLFWwindow* w, const Settings& s, Act a) {
    for (int code : binding(s, a)) {
        if (code <= 0) continue;
        if (code >= MOUSE_BIND ? glfwGetMouseButton(w, code - MOUSE_BIND) == GLFW_PRESS : glfwGetKey(w, code) == GLFW_PRESS) return true;
    }
    return false;
}

// (as Strata names them)
std::string keyName(int code) {
    if (!code) return "-";
    if (code >= MOUSE_BIND) {
        const int b = code - MOUSE_BIND;
        if (b == GLFW_MOUSE_BUTTON_LEFT) return "Left mouse";
        if (b == GLFW_MOUSE_BUTTON_RIGHT) return "Right mouse";
        if (b == GLFW_MOUSE_BUTTON_MIDDLE) return "Middle mouse";
        return "Mouse " + std::to_string(b + 1);
    }
    switch (code) {
    case GLFW_KEY_SPACE: return "Space";
    case GLFW_KEY_ESCAPE: return "Esc";
    case GLFW_KEY_ENTER: return "Enter";
    case GLFW_KEY_KP_ENTER: return "Keypad Enter";
    case GLFW_KEY_TAB: return "Tab";
    case GLFW_KEY_BACKSPACE: return "Backspace";
    case GLFW_KEY_INSERT: return "Insert";
    case GLFW_KEY_DELETE: return "Delete";
    case GLFW_KEY_RIGHT: return "Right arrow";
    case GLFW_KEY_LEFT: return "Left arrow";
    case GLFW_KEY_DOWN: return "Down arrow";
    case GLFW_KEY_UP: return "Up arrow";
    case GLFW_KEY_PAGE_UP: return "Page Up";
    case GLFW_KEY_PAGE_DOWN: return "Page Down";
    case GLFW_KEY_HOME: return "Home";
    case GLFW_KEY_END: return "End";
    case GLFW_KEY_CAPS_LOCK: return "Caps Lock";
    case GLFW_KEY_LEFT_SHIFT: return "Left Shift";
    case GLFW_KEY_RIGHT_SHIFT: return "Right Shift";
    case GLFW_KEY_LEFT_CONTROL: return "Left Ctrl";
    case GLFW_KEY_RIGHT_CONTROL: return "Right Ctrl";
    case GLFW_KEY_LEFT_ALT: return "Left Alt";
    case GLFW_KEY_RIGHT_ALT: return "Right Alt";
    case GLFW_KEY_LEFT_SUPER: return "Left Super";
    case GLFW_KEY_RIGHT_SUPER: return "Right Super";
    case GLFW_KEY_MENU: return "Menu";
    default: break;
    }
    if (code >= GLFW_KEY_F1 && code <= GLFW_KEY_F25) return "F" + std::to_string(code - GLFW_KEY_F1 + 1);
    if (code >= GLFW_KEY_KP_0 && code <= GLFW_KEY_KP_9) return "Keypad " + std::to_string(code - GLFW_KEY_KP_0);
    if (const char* n = glfwGetKeyName(code, 0)) {   // a printable key, as the keyboard's layout has it
        std::string s = n;
        if (s.size() == 1) s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
        return s;
    }
    return "Key " + std::to_string(code);
}

} // namespace spatia
