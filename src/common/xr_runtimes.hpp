#pragma once
// Which OpenXR runtime to play through (engine/vr): the one a headset is on now, whichever the system calls its active
// one. Only the choosing is here; what is running and installed is found by engine/vr.
#include <string>
#include <vector>

namespace spatia {

struct XrRuntime {
    std::string name, manifest;   // (manifest empty: the system's active runtime, as the loader finds it)
    bool operator==(const XrRuntime&) const = default;
};
struct XrRuntimeFound {
    enum class State { Installed, Idle, Running, Connected };   // Idle: running, and says no headset is on it
    std::string name;
    std::vector<std::string> manifests;
    State state = State::Installed;
};
// what to try, in order: with a headset on it, running, the system's active one (active: there is one to ask), installed.
// One running with no headset is never asked: WiVRn's would keep us waiting till one comes.
// One that runs from a place we don't know is tried as the active one (it makes itself that)
std::vector<XrRuntime> xrRuntimeOrder(const std::vector<XrRuntimeFound>& found, bool active = true);

} // namespace spatia
