#include "common/world_scripts.hpp"
#include "common/forma_state.hpp"
#include <quickjs.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace spatia {

namespace {

// Forma's animator, in JavaScript (Forma/src/io/EntityScript.cpp kPrelude, as it is), then the world's own scripts
const char* kPrelude = R"JS(
var __E = [], __timers = [], __time = 0, __nextTimer = 1;
// The game around the level. Its own values (set, get) are kept from level to level, and a game made with Forma's Game
// Creator Companion shares them with its HUD; there is none here: what is sent goes nowhere.
var __heard = {}, __kept = {};
var game = {
    get time() { return __time; },
    send: function (name, data) { __tell("send", name, data); return this; },
    on: function (name, fn) { (__heard[name] = __heard[name] || []).push(fn); return this; },
    set: function (key, value) { __kept[key] = value; __tell("set", key, value); return this; },
    get: function (key, otherwise) { return __kept[key] === undefined ? otherwise : __kept[key]; },
    level: function (name) { __tell("level", name); },
    restart: function () { __tell("restart", ""); },
    quit: function () { __tell("quit", ""); }
};
function __tell(what, name, data) {
    if (__native.game) __native.game(what, String(name), data === undefined ? "null" : JSON.stringify(data));
}
// From the HUD: a message, or a value it set.
function __hear(what, name, json) {
    var data = JSON.parse(json);
    if (what === "set") __kept[name] = data;
    var h = __heard[what === "set" ? "set:" + name : name];
    if (h) h.slice().forEach(function (fn) { __guard(function () { fn(data); }); });
}
var __ease = {
    linear: function (t) { return t; },
    inQuad: function (t) { return t * t; },
    outQuad: function (t) { return t * (2 - t); },
    inOutQuad: function (t) { return t < 0.5 ? 2 * t * t : 1 - 2 * (1 - t) * (1 - t); },
    inCubic: function (t) { return t * t * t; },
    outCubic: function (t) { var u = 1 - t; return 1 - u * u * u; },
    inOutCubic: function (t) { var u = 1 - t; return t < 0.5 ? 4 * t * t * t : 1 - 4 * u * u * u; },
    outBack: function (t) { var u = t - 1; return 1 + 2.70158 * u * u * u + 1.70158 * u * u; },
    outBounce: function (t) {
        if (t < 1 / 2.75) return 7.5625 * t * t;
        if (t < 2 / 2.75) { t -= 1.5 / 2.75; return 7.5625 * t * t + 0.75; }
        if (t < 2.5 / 2.75) { t -= 2.25 / 2.75; return 7.5625 * t * t + 0.9375; }
        t -= 2.625 / 2.75; return 7.5625 * t * t + 0.984375;
    },
    outElastic: function (t) {
        if (t <= 0 || t >= 1) return t;
        return Math.pow(2, -10 * t) * Math.sin((t * 10 - 0.75) * 2 * Math.PI / 3) + 1;
    }
};
function __Entity(i, info) {
    this._i = i;
    this.name = info.name;
    this.classname = info.classname;
    this.targets = info.targets;
    this.target = info.targets.length ? info.targets[0].name : "";
    this.states = info.states;
    this.linked = info.linked;
    this.state = info.start;
    this._h = {};
    this._a = null;
    this._seq = null;
}
__Entity.prototype = {
    get moving() { return this._a !== null || this._seq !== null; },
    _index: function (name) {
        var k = this.states.indexOf(name);
        if (k < 0) throw new Error(this.classname + " " + (this.name || "(unnamed)") + " has no state \"" + name + "\"; it has: " + this.states.join(", "));
        return k;
    },
    set: function (name) {
        var k = this._index(name);
        this._a = null;
        this._seq = null;
        this.state = name;
        __native.setPose(this._i, k, k, 0);
        return this;
    },
    tween: function (to, opts, done) {
        this._seq = null;
        this._tween(to, opts, done);
        return this;
    },
    _tween: function (to, opts, done) {
        if (typeof opts === "number") opts = { duration: opts };
        if (typeof opts === "function") { done = opts; opts = {}; }
        opts = opts || {};
        var b = this._index(to), dur = opts.duration === undefined ? 1 : opts.duration;
        var ease = __ease[opts.easing || "inOutQuad"];
        if (!ease) throw new Error("no easing called \"" + opts.easing + "\"");
        var cur = this._a, t = 0, a;
        if (opts.from !== undefined) a = this._index(opts.from);
        else if (cur && cur.a === b && cur.dur > 0) {
            a = cur.b;
            t = (1 - cur.t / cur.dur) * dur;
        } else a = this._index(this.state);
        this._a = { a: a, b: b, t: t, dur: dur, ease: ease, done: done, to: to };
        if (dur <= 0) this._step(0);
    },
    _step: function (dt) {
        var A = this._a;
        A.t += dt;
        if (A.t >= A.dur) {
            this._a = null;
            this.state = A.to;
            __native.setPose(this._i, A.b, A.b, 0);
            if (A.done) A.done.call(this);
        } else {
            __native.setPose(this._i, A.a, A.b, A.ease(A.t / A.dur));
        }
    },
    play: function (list, opts, done) {
        if (typeof opts === "number") opts = { duration: opts };
        if (typeof opts === "function") { done = opts; opts = {}; }
        opts = opts || {};
        for (var k = 0; k < list.length; ++k) this._index(list[k]);
        var self = this, n = 0;
        var seq = {};
        this._seq = seq;
        function next() {
            if (self._seq !== seq) return;
            if (n >= list.length) {
                if (opts.loop && list.length > 1) n = 0;
                else {
                    self._seq = null;
                    if (done) done.call(self);
                    return;
                }
            }
            self._tween(list[n++], opts, next);
        }
        next();
        return this;
    },
    find: function (name) {
        if (!name) return [];
        return __native.resolve(this._i, name).map(function (k) { return __E[k]; });
    },
    stop: function () { this._a = null; this._seq = null; return this; },
    send: function (event, arg) {
        var h = this._h[event];
        if (h) for (var k = 0; k < h.length; ++k) h[k].call(this, arg);
        return this;
    },
    fire: function (arg) {
        var self = this;
        this.targets.forEach(function (t) {
            function go() { self.find(t.name).forEach(function (e) { e.send("trigger", arg); }); }
            if (t.delay > 0) after(t.delay, go);
            else go();
        });
        return this;
    },
    // (Spatia: world scripts hear an entity's events too)
    on: function (event, fn) { (this._h[event] = this._h[event] || []).push(fn); return this; }
};
function log() { __native.print(Array.prototype.join.call(arguments, " ")); }
function after(seconds, fn) {
    var id = __nextTimer++;
    __timers.push({ id: id, at: __time + seconds, fn: fn });
    return id;
}
function every(seconds, fn) {
    var id = __nextTimer++;
    __timers.push({ id: id, at: __time + seconds, fn: fn, repeat: Math.max(seconds, 0.001) });
    return id;
}
function cancel(id) { __timers = __timers.filter(function (t) { return t.id !== id; }); }
function __guard(fn) {
    try { fn(); } catch (e) { __native.error(String(e) + (e.lineNumber ? " (line " + e.lineNumber + ")" : "")); }
}
function __add(i, info) { __E[i] = new __Entity(i, info); }
function __load(i, body) {
    var self = __E[i];
    function on(event, fn) { (self._h[event] = self._h[event] || []).push(fn); }
    function find(name) { return self.find(name); }
    __guard(function () { body(self, on, after, every, cancel, find, log, game); });
}
function __event(i, event) { __guard(function () { __E[i].send(event); }); }
var __world = { _h: {} };
function __loadWorld(body) {
    function on(event, fn) { (__world._h[event] = __world._h[event] || []).push(fn); }
    function find(name) { return name ? __native.resolve(-1, name).map(function (k) { return __E[k]; }) : []; }
    __guard(function () { body(on, after, every, cancel, find, log, game); });
}
function __worldEvent(event, arg) {
    var h = __world._h[event];
    if (h) for (var k = 0; k < h.length; ++k) { var f = h[k]; __guard(function () { f(arg); }); }
}
function __update(dt) {
    __time += dt;
    var due = __timers.filter(function (t) { return t.at <= __time; });
    due.forEach(function (t) {
        if (t.repeat) t.at += t.repeat;
        else cancel(t.id);
        __guard(t.fn);
    });
    __E.forEach(function (e) {
        __guard(function () {
            if (e._a) e._step(dt);
            if (e._h.tick) e.send("tick", dt);
        });
    });
    __worldEvent("tick", dt);
}
)JS";

const char* kDoor = R"JS(// Opens when pressed, walked into or triggered, and closes again.
var closed = self.states[0], open = self.states[1];
var openTime = 1.0, staysOpen = 3.0;
if (self.states.length < 2) { log(self.name, "needs two states: open the component and press F5 twice"); return; }

var timer = 0;
function openDoor() {
    cancel(timer);
    self.tween(open, { duration: openTime }, function () {
        timer = after(staysOpen, function () { self.tween(closed, { duration: openTime }); });
    });
}
on("use", openDoor);
on("touch", openDoor);
on("trigger", openDoor);
)JS";
const char* kButton = R"JS(// Goes in, fires its target, comes back out.
var up = self.states[0], down = self.states[1];
if (self.states.length < 2) { log(self.name, "needs two states: open the component and press F5 twice"); return; }

on("use", function () {
    if (self.moving) return;
    self.tween(down, { duration: 0.12 }, function () {
        self.fire();
        after(0.4, function () { self.tween(up, { duration: 0.2 }); });
    });
});
)JS";
const char* kActor = R"JS(// Plays every state as a keyframe, forever, from the start.
var secondsPerState = 1.0;
on("start", function () {
    self.play(self.states, { duration: secondsPerState, easing: "linear", loop: true });
});
)JS";

constexpr long long CALL_NS = 50'000'000;   // 50 ms a call at most (Forma's watchdog: 2 s; a game frame can't wait)
long long nowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
WorldScripts& self(JSContext* ctx) { return *static_cast<WorldScripts*>(JS_GetContextOpaque(ctx)); }
std::string str(JSContext* ctx, JSValueConst v) {
    const char* c = JS_ToCString(ctx, v);
    std::string s = c ? c : "";
    if (c) JS_FreeCString(ctx, c);
    return s;
}
std::string exceptionText(JSContext* ctx) {
    JSValue e = JS_GetException(ctx);
    std::string s = str(ctx, e);
    JSValue ln = JS_GetPropertyStr(ctx, e, "lineNumber");
    int32_t line = 0;
    if (JS_IsNumber(ln)) JS_ToInt32(ctx, &line, ln);
    JS_FreeValue(ctx, ln);
    JS_FreeValue(ctx, e);
    if (line > 0) s += " (line " + std::to_string(line) + ")";
    return s.empty() ? "an error" : s;
}
JSValue nSetPose(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_UNDEFINED;
    int32_t i, a, b;
    double t;
    JS_ToInt32(ctx, &i, argv[0]), JS_ToInt32(ctx, &a, argv[1]), JS_ToInt32(ctx, &b, argv[2]), JS_ToFloat64(ctx, &t, argv[3]);
    self(ctx).setPose(i, a, b, t);
    return JS_UNDEFINED;
}
JSValue nResolve(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JSValue arr = JS_NewArray(ctx);
    if (argc < 2) return arr;
    int32_t from;
    JS_ToInt32(ctx, &from, argv[0]);
    const std::vector<int> hit = forma::resolveEntityName(self(ctx).world().entities, from, str(ctx, argv[1]));
    for (size_t k = 0; k < hit.size(); ++k) JS_SetPropertyUint32(ctx, arr, uint32_t(k), JS_NewInt32(ctx, hit[k]));
    return arr;
}
JSValue nPrint(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc > 0) std::printf("script: %s\n", str(ctx, argv[0]).substr(0, 500).c_str()), std::fflush(stdout);
    return JS_UNDEFINED;
}
JSValue nError(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc > 0) self(ctx).addError(str(ctx, argv[0]));
    return JS_UNDEFINED;
}
int interrupt(JSRuntime*, void* opaque) { return nowNs() > static_cast<WorldScripts*>(opaque)->deadline_; }

// the language alone (no files, no system, no network), the prelude's natives
JSContext* sandbox(JSRuntime*& rt, void* opaque) {
    rt = JS_NewRuntime();
    if (!rt) return nullptr;
    JS_SetMemoryLimit(rt, 64u << 20);
    JS_SetMaxStackSize(rt, 512 * 1024);
    JS_SetInterruptHandler(rt, interrupt, opaque);
    JSContext* ctx = JS_NewContextRaw(rt);
    if (!ctx) return nullptr;
    JS_SetContextOpaque(ctx, opaque);
    JS_AddIntrinsicBaseObjects(ctx);
    JS_AddIntrinsicEval(ctx);
    JS_AddIntrinsicJSON(ctx);
    JS_AddIntrinsicMapSet(ctx);
    JS_AddIntrinsicRegExp(ctx);
    JS_AddIntrinsicTypedArrays(ctx);
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue n = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, n, "setPose", JS_NewCFunction(ctx, nSetPose, "setPose", 4));
    JS_SetPropertyStr(ctx, n, "resolve", JS_NewCFunction(ctx, nResolve, "resolve", 2));
    JS_SetPropertyStr(ctx, n, "print", JS_NewCFunction(ctx, nPrint, "print", 1));
    JS_SetPropertyStr(ctx, n, "error", JS_NewCFunction(ctx, nError, "error", 1));
    JS_SetPropertyStr(ctx, global, "__native", n);
    JS_FreeValue(ctx, global);
    return ctx;
}

// "(function (self, on, ...) {" on the script's first line: messages count its own lines, as Forma's
std::string wrapEntity(const std::string& code) { return "(function (self, on, after, every, cancel, find, log, game) {" + code + "\n})"; }
std::string wrapWorld(const std::string& code) { return "(function (on, after, every, cancel, find, log, game) {" + code + "\n})"; }
} // namespace

const char* defaultEntityScript(const std::string& c) {
    if (c == "func_door") return kDoor;
    if (c == "func_button") return kButton;
    if (c == "func_actor") return kActor;
    return "";
}

bool checkEntityScript(const std::string& code, bool worldScript, std::string& error) {
    JSRuntime* rt = nullptr;
    WorldScripts holder;   // (only for the interrupt's deadline)
    holder.deadline_ = nowNs() + CALL_NS;
    JSContext* ctx = sandbox(rt, &holder);
    if (!ctx) return error = "no script engine", false;
    const std::string src = worldScript ? wrapWorld(code) : wrapEntity(code);
    JSValue v = JS_Eval(ctx, src.c_str(), src.size(), "script", JS_EVAL_TYPE_GLOBAL);
    const bool ok = !JS_IsException(v);
    if (!ok) error = exceptionText(ctx);
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return ok;
}

// ---------------------------------------------------------------- the entities
bool WorldEntities::load(const std::vector<uint8_t>& forma, std::string& error, bool materials) {
    if (!readFormaState(forma, state, error, materials)) return false;
    entities = forma::prepareEntities(state);
    linked.assign(entities.size(), 0);
    for (size_t i = 0; i < entities.size(); ++i)
        for (size_t j = 0; j < entities.size(); ++j)
            for (const forma::EntityTarget& t : entities[j].props.targets) {
                const std::vector<int> hit = forma::resolveEntityName(entities, int(j), t.name);
                if (i != j && std::find(hit.begin(), hit.end(), int(i)) != hit.end()) linked[i] = 1;
            }
    return true;
}

bool WorldEntities::usable(int i) const {
    if (i < 0 || i >= int(entities.size()) || entities[size_t(i)].props.classname.empty()) return false;
    return !linked[size_t(i)] || entities[size_t(i)].props.classname == "func_button";
}

bool WorldEntities::pose(int i, const EntityPose& p, std::vector<int>* moved) {
    if (i < 0 || i >= int(entities.size())) return false;
    forma::AnimEntity& e = entities[size_t(i)];
    if (p.a < 0 || p.b < 0 || p.a >= int(e.states.size()) || p.b >= int(e.states.size())) return false;
    e.poseA = p.a, e.poseB = p.b, e.poseT = p.t;
    const bool shape = forma::poseEntity(state, e, p.a, p.b, p.t);
    if (moved) moved->push_back(i);
    forma::poseMounted(state, entities, i, [&](int j) {
        if (moved) moved->push_back(j);
    });
    return shape;
}

// ---------------------------------------------------------------- the scripts
WorldScripts::~WorldScripts() {
    if (ctx_) JS_FreeContext(ctx_);
    if (rt_) JS_FreeRuntime(rt_);
}

void WorldScripts::addError(const std::string& e) {
    if (errors.size() < 50 && std::find(errors.begin(), errors.end(), e) == errors.end()) errors.push_back(e);
    std::fprintf(stderr, "world script error: %s\n", e.c_str());
}

void WorldScripts::setPose(int i, int a, int b, double t) {
    if (i < 0 || i >= count()) return;
    EntityPose p{int16_t(a), int16_t(b), float(std::clamp(t, 0.0, 1.0))};
    if (poses_[size_t(i)] == p) return;
    poses_[size_t(i)] = p;
    changed_.insert(i);
}

std::set<int> WorldScripts::takeChanged() {
    std::set<int> c;
    c.swap(changed_);
    return c;
}

bool WorldScripts::call(const char* fn, int entity, const char* event) {
    if (!ctx_) return false;
    JSValue global = JS_GetGlobalObject(ctx_);
    JSValue f = JS_GetPropertyStr(ctx_, global, fn);
    JSValue args[2] = {JS_NewInt32(ctx_, entity), JS_NewString(ctx_, event)};
    deadline_ = nowNs() + CALL_NS;
    JSValue r = JS_Call(ctx_, f, global, 2, args);
    const bool ok = !JS_IsException(r);
    if (!ok) addError(exceptionText(ctx_));
    JS_FreeValue(ctx_, r);
    JS_FreeValue(ctx_, args[1]);
    JS_FreeValue(ctx_, f);
    JS_FreeValue(ctx_, global);
    return ok;
}

bool WorldScripts::load(const std::vector<uint8_t>& forma, const std::vector<std::pair<std::string, std::string>>& worldScripts, std::string& error) {
    if (!forma.empty() && !world_.load(forma, error)) return false;   // (none: scripts alone, a prop's)
    if (world_.entities.empty() && worldScripts.empty()) return false;
    poses_.assign(world_.entities.size(), {});
    touching_.assign(world_.entities.size(), 0);
    ctx_ = sandbox(rt_, this);
    if (!ctx_) return error = "no script engine", false;
    deadline_ = nowNs() + CALL_NS * 4;
    JSValue pre = JS_Eval(ctx_, kPrelude, std::strlen(kPrelude), "prelude", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(pre)) return error = "prelude: " + exceptionText(ctx_), false;
    JS_FreeValue(ctx_, pre);
    JSValue global = JS_GetGlobalObject(ctx_);
    JSValue add = JS_GetPropertyStr(ctx_, global, "__add"), loadFn = JS_GetPropertyStr(ctx_, global, "__load");
    for (int i = 0; i < count(); ++i) {   // all of them, then their scripts: find() sees them all
        const forma::AnimEntity& e = world_.entities[size_t(i)];
        int start = -1;
        for (int k = 0; k < int(e.states.size()); ++k)
            if (e.states[size_t(k)] == e.props.startState) start = k;
        if (start < 0 && !e.states.empty()) start = 0;
        if (start >= 0) setPose(i, start, start, 0);
        JSValue info = JS_NewObject(ctx_);
        JS_SetPropertyStr(ctx_, info, "name", JS_NewString(ctx_, e.props.targetname.c_str()));
        JS_SetPropertyStr(ctx_, info, "classname", JS_NewString(ctx_, e.props.classname.c_str()));
        JSValue targets = JS_NewArray(ctx_);
        for (size_t k = 0; k < e.props.targets.size(); ++k) {
            JSValue t = JS_NewObject(ctx_);
            JS_SetPropertyStr(ctx_, t, "name", JS_NewString(ctx_, e.props.targets[k].name.c_str()));
            JS_SetPropertyStr(ctx_, t, "delay", JS_NewFloat64(ctx_, e.props.targets[k].delay));
            JS_SetPropertyUint32(ctx_, targets, uint32_t(k), t);
        }
        JS_SetPropertyStr(ctx_, info, "targets", targets);
        JS_SetPropertyStr(ctx_, info, "linked", JS_NewBool(ctx_, world_.linked[size_t(i)]));
        JS_SetPropertyStr(ctx_, info, "start", JS_NewString(ctx_, start >= 0 ? e.states[size_t(start)].c_str() : ""));
        JSValue names = JS_NewArray(ctx_);
        for (size_t k = 0; k < e.states.size(); ++k) JS_SetPropertyUint32(ctx_, names, uint32_t(k), JS_NewString(ctx_, e.states[k].c_str()));
        JS_SetPropertyStr(ctx_, info, "states", names);
        JSValue args[2] = {JS_NewInt32(ctx_, i), info};
        JS_FreeValue(ctx_, JS_Call(ctx_, add, global, 2, args));
        JS_FreeValue(ctx_, info);
    }
    for (int i = 0; i < count(); ++i) {
        const forma::AnimEntity& e = world_.entities[size_t(i)];
        if (!e.props.isEntity()) continue;
        const std::string label = (e.props.classname + " " + e.props.targetname);
        const std::string code = e.props.script.empty() ? defaultEntityScript(e.props.classname) : e.props.script;
        const std::string src = wrapEntity(code);
        deadline_ = nowNs() + CALL_NS;
        JSValue body = JS_Eval(ctx_, src.c_str(), src.size(), label.c_str(), JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(body)) {
            addError(label + ": " + exceptionText(ctx_));
            continue;
        }
        JSValue args[2] = {JS_NewInt32(ctx_, i), body};
        JSValue r = JS_Call(ctx_, loadFn, global, 2, args);
        if (JS_IsException(r)) addError(label + ": " + exceptionText(ctx_));
        JS_FreeValue(ctx_, r);
        JS_FreeValue(ctx_, body);
    }
    JSValue loadWorld = JS_GetPropertyStr(ctx_, global, "__loadWorld");
    for (const auto& [name, code] : worldScripts) {
        const std::string src = wrapWorld(code);
        deadline_ = nowNs() + CALL_NS;
        JSValue body = JS_Eval(ctx_, src.c_str(), src.size(), name.c_str(), JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(body)) {
            addError(name + ": " + exceptionText(ctx_));
            continue;
        }
        JS_FreeValue(ctx_, JS_Call(ctx_, loadWorld, global, 1, &body));
        JS_FreeValue(ctx_, body);
    }
    JS_FreeValue(ctx_, loadWorld);
    JS_FreeValue(ctx_, add);
    JS_FreeValue(ctx_, loadFn);
    JS_FreeValue(ctx_, global);
    for (int i = 0; i < count(); ++i) call("__event", i, "start");
    {   // and the world's own start
        JSValue g = JS_GetGlobalObject(ctx_);
        JSValue f = JS_GetPropertyStr(ctx_, g, "__worldEvent");
        JSValue ev = JS_NewString(ctx_, "start");
        deadline_ = nowNs() + CALL_NS;
        JS_FreeValue(ctx_, JS_Call(ctx_, f, g, 1, &ev));
        JS_FreeValue(ctx_, ev), JS_FreeValue(ctx_, f), JS_FreeValue(ctx_, g);
    }
    return true;
}

void WorldScripts::update(double dt) {
    if (!ctx_) return;
    JSValue global = JS_GetGlobalObject(ctx_);
    JSValue f = JS_GetPropertyStr(ctx_, global, "__update");
    JSValue a = JS_NewFloat64(ctx_, dt);
    deadline_ = nowNs() + CALL_NS;
    JSValue r = JS_Call(ctx_, f, global, 1, &a);
    if (JS_IsException(r)) addError(exceptionText(ctx_));
    JS_FreeValue(ctx_, r), JS_FreeValue(ctx_, f), JS_FreeValue(ctx_, global);
}

void WorldScripts::use(int i) {
    if (world_.usable(i)) call("__event", i, "use");
}

void WorldScripts::touch(int i, bool on) {
    if (i < 0 || i >= count()) return;
    int& n = touching_[size_t(i)];
    const int before = n;
    n = std::max(0, n + (on ? 1 : -1));
    if (before == 0 && n > 0 && !world_.linked[size_t(i)] && !world_.entities[size_t(i)].props.classname.empty()) call("__event", i, "touch");
}

} // namespace spatia
