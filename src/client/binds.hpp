#pragma once
// The desktop's controls: each action two keys (or mouse buttons), as Strata keeps them; changed in Settings > Controls
// and kept in settings.json ("controls", by the action's name). Esc (the menu) and typing are never rebound.
#include "common/store.hpp"
#include <string>

struct GLFWwindow;

namespace spatia {

constexpr int MOUSE_BIND = 1000;   // a mouse button: MOUSE_BIND + its number (a key: GLFW's number; 0 none)

enum class Act { Forward, Back, Left, Right, Jump, Run, Grab, Remove, Chat, Talk, Emotions, Screenshot, Record, Crouch, Poses, Count };

const char* actName(Act a);        // (its key in settings.json)
const char* actLabel(Act a);       // what it is called in the menu
std::array<int, 2> actDefault(Act a);
std::array<int, 2> binding(const Settings& s, Act a);
bool held(GLFWwindow* w, const Settings& s, Act a);   // one of its keys is down now
std::string keyName(int code);     // "W", "Space", "Left mouse" ... ("-" for none)

} // namespace spatia
