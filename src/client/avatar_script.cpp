#include "client/avatar_script.hpp"
#include <quickjs.h>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace spatia {

namespace {
constexpr size_t MEMORY = 8u << 20;
constexpr long long BUDGET_NS = 2'000'000;   // 2 ms a frame

long long nowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

AvatarScript& self(JSContext* ctx) { return *static_cast<AvatarScript*>(JS_GetContextOpaque(ctx)); }

std::string str(JSContext* ctx, JSValueConst v) {
    const char* c = JS_ToCString(ctx, v);
    std::string s = c ? c : "";
    if (c) JS_FreeCString(ctx, c);
    return s;
}
double num(JSContext* ctx, JSValueConst v) {
    double d = 0;
    JS_ToFloat64(ctx, &d, v);
    return std::isfinite(d) ? d : 0;
}

JSValue jsTurn(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    AvatarScript& s = self(ctx);
    if (argc < 5 || !s.model_) return JS_UNDEFINED;
    const int b = s.model_->bone(str(ctx, argv[0]));
    if (b < 0) return JS_UNDEFINED;
    vec3 a{float(num(ctx, argv[1])), float(num(ctx, argv[2])), float(num(ctx, argv[3]))};
    const float l = length(a);
    if (l < 1e-6f) return JS_UNDEFINED;
    a = a * (1 / l);
    const float ang = float(std::fmod(num(ctx, argv[4]), 3600.0) * M_PI / 180), c = std::cos(ang), sn = std::sin(ang), t = 1 - c;
    mat4 r;
    r(0, 0) = t * a.x * a.x + c, r(0, 1) = t * a.x * a.y - sn * a.z, r(0, 2) = t * a.x * a.z + sn * a.y;
    r(1, 0) = t * a.x * a.y + sn * a.z, r(1, 1) = t * a.y * a.y + c, r(1, 2) = t * a.y * a.z - sn * a.x;
    r(2, 0) = t * a.x * a.z - sn * a.y, r(2, 1) = t * a.y * a.z + sn * a.x, r(2, 2) = t * a.z * a.z + c;
    auto it = s.turns.find(b);
    s.turns[b] = it == s.turns.end() ? r : it->second * r;
    return JS_UNDEFINED;
}

JSValue jsShape(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    AvatarScript& s = self(ctx);
    if (argc < 2 || !s.model_ || s.shapes.size() > 256) return JS_UNDEFINED;
    const int m = s.model_->morph(str(ctx, argv[0]));
    if (m >= 0) s.shapes.push_back({m, float(std::clamp(num(ctx, argv[1]), -1.0, 1.0))});
    return JS_UNDEFINED;
}

JSValue jsToggle(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    AvatarScript& s = self(ctx);
    if (argc < 1 || !s.in_.config) return JS_FALSE;
    const std::string n = str(ctx, argv[0]);
    for (const AvatarToggle& t : s.in_.config->toggles)
        if (t.name == n) return JS_NewBool(ctx, t.on);
    return JS_FALSE;
}

JSValue jsSlider(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    AvatarScript& s = self(ctx);
    if (argc < 1 || !s.in_.config) return JS_NewFloat64(ctx, 0);
    const std::string n = str(ctx, argv[0]);
    for (const AvatarSlider& sl : s.in_.config->sliders)
        if (sl.name == n) return JS_NewFloat64(ctx, sl.value);
    return JS_NewFloat64(ctx, 0);
}

JSValue jsParam(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    AvatarScript& s = self(ctx);
    if (argc < 1 || !s.in_.config) return JS_NewFloat64(ctx, 0);
    const std::string n = str(ctx, argv[0]);
    for (const AvatarParam& pa : s.in_.config->params)
        if (pa.name == n) return JS_NewFloat64(ctx, pa.value);
    return JS_NewFloat64(ctx, 0);
}

JSValue jsChoice(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {   // (the option chosen, by its name)
    AvatarScript& s = self(ctx);
    if (argc < 1 || !s.in_.config) return JS_NewString(ctx, "");
    const std::string n = str(ctx, argv[0]);
    for (const AvatarChoice& c : s.in_.config->choices)
        if (c.name == n && c.value >= 0 && size_t(c.value) < c.options.size()) return JS_NewString(ctx, c.options[size_t(c.value)].c_str());
    return JS_NewString(ctx, "");
}

JSValue jsLog(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc > 0) std::fprintf(stderr, "[avatar script] %s\n", str(ctx, argv[0]).substr(0, 300).c_str());
    return JS_UNDEFINED;
}

int interrupt(JSRuntime*, void* opaque) { return nowNs() > static_cast<AvatarScript*>(opaque)->deadline_; }

std::string exceptionText(JSContext* ctx) {
    JSValue e = JS_GetException(ctx);
    std::string s = str(ctx, e);
    JS_FreeValue(ctx, e);
    return s.empty() ? "an error" : s;
}
} // namespace

AvatarScript::~AvatarScript() {
    if (ctx_) JS_FreeContext(ctx_);
    if (rt_) JS_FreeRuntime(rt_);
}

bool AvatarScript::load(const Model& m, std::string& error) {
    if (m.avatar.scripts.empty()) return false;
    model_ = &m;
    rt_ = JS_NewRuntime();
    if (!rt_) return error = "no script runtime", false;
    JS_SetMemoryLimit(rt_, MEMORY);
    JS_SetMaxStackSize(rt_, 256 * 1024);
    JS_SetInterruptHandler(rt_, interrupt, this);
    ctx_ = JS_NewContextRaw(rt_);   // (the language alone: no files, no system, no network)
    if (!ctx_) return error = "no script context", false;
    JS_SetContextOpaque(ctx_, this);
    JS_AddIntrinsicBaseObjects(ctx_);
    JS_AddIntrinsicEval(ctx_);
    JS_AddIntrinsicJSON(ctx_);
    JS_AddIntrinsicMapSet(ctx_);
    JS_AddIntrinsicTypedArrays(ctx_);
    JSValue global = JS_GetGlobalObject(ctx_);
    JSValue av = JS_NewObject(ctx_);
    JS_SetPropertyStr(ctx_, av, "turn", JS_NewCFunction(ctx_, jsTurn, "turn", 5));
    JS_SetPropertyStr(ctx_, av, "shape", JS_NewCFunction(ctx_, jsShape, "shape", 2));
    JS_SetPropertyStr(ctx_, av, "toggle", JS_NewCFunction(ctx_, jsToggle, "toggle", 1));
    JS_SetPropertyStr(ctx_, av, "slider", JS_NewCFunction(ctx_, jsSlider, "slider", 1));
    JS_SetPropertyStr(ctx_, av, "param", JS_NewCFunction(ctx_, jsParam, "param", 1));
    JS_SetPropertyStr(ctx_, av, "choice", JS_NewCFunction(ctx_, jsChoice, "choice", 1));
    JS_SetPropertyStr(ctx_, global, "avatar", av);
    JS_SetPropertyStr(ctx_, global, "log", JS_NewCFunction(ctx_, jsLog, "log", 1));
    JS_FreeValue(ctx_, global);
    for (const auto& [name, src] : m.avatar.scripts) {
        deadline_ = nowNs() + 50'000'000;   // (50 ms to load)
        JSValue r = JS_Eval(ctx_, src.c_str(), src.size(), name.c_str(), JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(r)) {
            error = name + ": " + exceptionText(ctx_);
            JS_FreeValue(ctx_, r);
            stopped_ = true;
            return false;
        }
        JS_FreeValue(ctx_, r);
    }
    return true;
}

void AvatarScript::update(const Inputs& in) {
    turns.clear(), shapes.clear();
    if (!running()) return;
    in_ = in;
    JSValue global = JS_GetGlobalObject(ctx_);
    JSValue av = JS_GetPropertyStr(ctx_, global, "avatar");
    JS_SetPropertyStr(ctx_, av, "time", JS_NewFloat64(ctx_, in.time));
    JS_SetPropertyStr(ctx_, av, "dt", JS_NewFloat64(ctx_, in.dt));
    JS_SetPropertyStr(ctx_, av, "speaking", JS_NewFloat64(ctx_, in.speaking));
    JS_SetPropertyStr(ctx_, av, "speed", JS_NewFloat64(ctx_, in.speed));
    JS_SetPropertyStr(ctx_, av, "vr", JS_NewBool(ctx_, in.vr));
    JS_FreeValue(ctx_, av);
    JSValue fn = JS_GetPropertyStr(ctx_, global, "update");
    if (JS_IsFunction(ctx_, fn)) {
        deadline_ = nowNs() + BUDGET_NS;
        JSValue r = JS_Call(ctx_, fn, global, 0, nullptr);
        if (JS_IsException(r)) {
            lastError = exceptionText(ctx_);
            turns.clear(), shapes.clear();
            if (++strikes_ >= 3) stopped_ = true, std::fprintf(stderr, "avatar script stopped: %s\n", lastError.c_str());
        }
        JS_FreeValue(ctx_, r);
    }
    JS_FreeValue(ctx_, fn);
    JS_FreeValue(ctx_, global);
}

} // namespace spatia
