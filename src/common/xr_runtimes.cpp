#include "common/xr_runtimes.hpp"
#include <algorithm>

namespace spatia {

std::vector<XrRuntime> xrRuntimeOrder(const std::vector<XrRuntimeFound>& found, bool active) {
    using State = XrRuntimeFound::State;
    std::vector<XrRuntime> out;
    auto put = [&](const std::string& name, const std::string& manifest) {
        for (const XrRuntime& r : out)
            if (r.manifest == manifest) return;
        out.push_back({name, manifest});
    };
    auto all = [&](State s) {
        for (const XrRuntimeFound& f : found) {
            if (f.state != s) continue;
            for (const std::string& m : f.manifests) put(f.name, m);
            if (f.manifests.empty() && s != State::Installed) put(f.name, "");
        }
    };
    all(State::Connected), all(State::Running);
    if (active) put("the active OpenXR runtime", "");
    all(State::Installed);
    return out;
}

} // namespace spatia
