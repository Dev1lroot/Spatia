// 3D pens: a prop with "pen": true (common/prop.hpp: penProp), held, draws lines in the air with its tip, or paints
// the level where it touches it (the desktop: where we look), and rubs them out with its back; the lines are the host's (Msg::StrokeDraw ... StrokeGone), each player's mesh of them made
// here: flat ribbons through the points, turned to face the eye as they are drawn (Renderer::strokes; on a wall, flat
// on it), each line's
// made once and kept. A palette of colours and widths, a little window with a title bar to move it by, floats with
// whoever holds one.
#include "client/app.hpp"
#include "common/prop.hpp"
#include "engine/vr.hpp"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <set>

namespace spatia {

namespace {
constexpr float PI = 3.14159265f;
constexpr int COLS = 12, ROWS = 6;             // the palette: hues by lightness, then greys; a row of widths below
constexpr float CELL = 0.022f;
constexpr float PAL_W = COLS * CELL, PAL_H = (ROWS + 1) * CELL + 0.008f;
constexpr float PAD = 0.006f, BAR = 0.026f, RIM = 0.0025f;   // (its margin, its title bar, its frame's edge)
constexpr float BODY_W = PAL_W + 2 * PAD, BODY_H = PAL_H + 2 * PAD;
constexpr float BAR_Y = BODY_H / 2 + BAR / 2;                // (the bar's middle, above the swatches)
constexpr int NWIDTHS = 5, WALL_CELL = (ROWS + 1) * COLS - 1, CELLS = (ROWS + 1) * COLS;   // (the last cell: walls or not)
constexpr float WIDTHS[NWIDTHS] = {0.0025f, 0.006f, 0.014f, 0.028f, 0.05f};
constexpr float WALL_REACH = 2.9f;             // (the desktop's, from the pen: the host allows 3)
bool cellUsed(int i) { return i < COLS * ROWS + NWIDTHS || i == WALL_CELL; }
constexpr double TAP = 0.3, TRIPLE = 0.9;      // (a click: shorter than this; three of them: within this)

vec3 v(const V3& a) { return {a.x, a.y, a.z}; }
V3 V(const vec3& a) { return {a.x, a.y, a.z}; }
vec3 qrot(const Quat& q, vec3 p) { return quatMat(q).transformPoint(p); }

uint32_t rgba(float r, float g, float b) {
    auto c = [](float x) { return uint32_t(std::clamp(x, 0.0f, 1.0f) * 255 + 0.5f); };
    return c(r) << 24 | c(g) << 16 | c(b) << 8 | 0xffu;
}
void unpack(uint32_t c, float out[4]) {
    out[0] = float(c >> 24 & 255) / 255, out[1] = float(c >> 16 & 255) / 255, out[2] = float(c >> 8 & 255) / 255, out[3] = 1;
}
// a swatch's colour: rows 0..4 each hue paler to darker, row 5 white to black
uint32_t swatch(int i) {
    const int col = i % COLS, row = i / COLS;
    if (row == ROWS - 1) {
        const float g = 1 - float(col) / (COLS - 1);
        return rgba(g, g, g);
    }
    static const float sat[5] = {0.35f, 0.7f, 1, 1, 1}, val[5] = {1, 1, 1, 0.7f, 0.42f};
    const float h = float(col) / COLS * 6, s = sat[row], vv = val[row];
    const float c = vv * s, x = c * (1 - std::fabs(std::fmod(h, 2.0f) - 1)), m = vv - c;
    float r = 0, g = 0, b = 0;
    switch (int(h)) {
        case 0: r = c, g = x; break;
        case 1: r = x, g = c; break;
        case 2: g = c, b = x; break;
        case 3: g = x, b = c; break;
        case 4: r = x, b = c; break;
        default: r = c, b = x; break;
    }
    return rgba(r + m, g + m, b + m);
}
// the middle of a cell (its own frame: x right, y up, facing +z); cells after the colours are the widths
vec3 cellAt(int i) {
    const int col = i % COLS, row = i / COLS;
    return {-PAL_W / 2 + CELL * (float(col) + 0.5f), PAL_H / 2 - 0.004f - CELL * (float(row) + 0.5f) - (row >= ROWS ? 0.004f : 0.0f), 0};
}
float segDist2(vec3 p, vec3 a, vec3 b) {
    const vec3 ab = b - a;
    const float L = dot(ab, ab);
    const float t = L > 0 ? std::clamp(dot(p - a, ab) / L, 0.0f, 1.0f) : 0;
    const vec3 d = p - (a + ab * t);
    return dot(d, d);
}
// a line's ribbon: two vertices a point (its sides, spread facing the eye by the shader), a round dot at each end
// and where it turns sharply; a single point a dot
void ribbon(const std::vector<V3>& pts, const std::vector<V3>& normals, float width, uint32_t colour, std::vector<Renderer::StrokeVertex>& vs, std::vector<uint32_t>& ts) {
    if (pts.empty()) return;
    const uint8_t col[4] = {uint8_t(colour >> 24), uint8_t(colour >> 16), uint8_t(colour >> 8), 255};
    const float half = width / 2;
    vec3 n;   // (the wall's there; none in the air)
    auto wall = [&](size_t i) { n = i < normals.size() ? v(normals[i]) : vec3(); };
    auto add = [&](vec3 p, vec3 dir, float cx, float cy) {
        Renderer::StrokeVertex sv;
        sv.pos[0] = p.x, sv.pos[1] = p.y, sv.pos[2] = p.z, sv.dir[0] = dir.x, sv.dir[1] = dir.y, sv.dir[2] = dir.z;
        sv.corner[0] = cx, sv.corner[1] = cy, sv.half = half;
        std::copy(col, col + 4, sv.color);
        sv.normal[0] = n.x, sv.normal[1] = n.y, sv.normal[2] = n.z;
        vs.push_back(sv);
    };
    auto blob = [&](vec3 c) {
        const uint32_t b = uint32_t(vs.size());
        add(c, {}, -1, -1), add(c, {}, 1, -1), add(c, {}, 1, 1), add(c, {}, -1, 1);
        ts.insert(ts.end(), {b, b + 1, b + 2, b, b + 2, b + 3});
    };
    wall(0);
    blob(v(pts.front()));
    if (pts.size() == 1) return;
    for (size_t i = 0; i < pts.size(); ++i) {
        const vec3 p = v(pts[i]), prev = v(pts[i > 0 ? i - 1 : 0]), next = v(pts[std::min(i + 1, pts.size() - 1)]);
        vec3 t = next - prev;
        if (length(t) < 1e-6f) t = {1, 0, 0};
        wall(i);
        const uint32_t b = uint32_t(vs.size());
        add(p, t, -1, 0), add(p, t, 1, 0);
        if (i > 0) ts.insert(ts.end(), {b - 2, b - 1, b + 1, b - 2, b + 1, b});
        if (i > 0 && i + 1 < pts.size()) {   // (a sharp turn: a dot over the join)
            const vec3 a = p - prev, c = next - p;
            if (length(a) > 1e-6f && length(c) > 1e-6f && dot(normalize(a), normalize(c)) < 0.3f) blob(p);
        }
    }
    blob(v(pts.back()));
}
} // namespace

bool App::isPen(const std::string& hash) {
    if (auto it = penHashes_.find(hash); it != penHashes_.end()) return it->second;
    std::vector<uint8_t> bytes;
    if (!assets::get(hash, bytes)) return false;   // (not here yet: asked again)
    PropConfig cfg;
    std::vector<uint8_t> forma;
    std::vector<std::pair<std::string, std::string>> scripts;
    return penHashes_[hash] = readProp(bytes, cfg, forma, scripts) && cfg.pen;
}

int App::penHand() {
    for (int h : {1, 0})
        if (held_[h])
            if (auto it = session.props.find(held_[h]); it != session.props.end() && isPen(it->second.hash)) return h;
    return -1;
}

// what the palette floats with: the eye, turned the way we look, lagging behind (it stays where we left it till we
// turn well away)
mat4 App::penPaletteFrame() {
    const Pose p = localPose();
    const vec3 f = qrot(p.headRot, {0, 0, -1});
    const float look = std::fabs(f.x) + std::fabs(f.z) > 1e-4f ? std::atan2(-f.x, -f.z) : yaw_;
    if (!penPaletteSet_) penPaletteYaw_ = look, penPaletteSet_ = true;
    if (penPalHeld_ < 0) {   // (held: it goes where it is put)
        float d = look - penPaletteYaw_;
        while (d > PI) d -= 2 * PI;
        while (d < -PI) d += 2 * PI;
        if (std::fabs(d) > 0.9f) penPaletteYaw_ += d - (d > 0 ? 0.9f : -0.9f);
    }
    return mat4::translate(v(p.headPos)) * mat4::rotateY(penPaletteYaw_);
}

mat4 App::penPaletteFacing(vec3 at) {
    const vec3 eye = v(localPose().headPos);
    vec3 z = eye - at;
    z = length(z) > 1e-4f ? normalize(z) : vec3(0, 0, 1);
    vec3 x = cross({0, 1, 0}, z);
    x = length(x) < 1e-3f ? vec3(1, 0, 0) : normalize(x);
    const vec3 y = cross(z, x);
    mat4 m;
    m.m[0] = x.x, m.m[1] = x.y, m.m[2] = x.z;
    m.m[4] = y.x, m.m[5] = y.y, m.m[6] = y.z;
    m.m[8] = z.x, m.m[9] = z.y, m.m[10] = z.z;
    m.m[12] = at.x, m.m[13] = at.y, m.m[14] = at.z;
    return m;
}

// the palette: where it was put (with us), else low on the left, ahead
mat4 App::penPaletteXf() {
    const vec3 off = penPalPlaced_ ? penPalOffset_ : inVr() ? vec3(-0.22f, -0.25f, -0.42f) : vec3(-0.32f, -0.28f, -0.5f);
    return penPaletteFacing(penPaletteFrame().transformPoint(off));
}

int App::penPaletteHit(vec3 o, vec3 d, float& t, vec3& q) {
    const mat4 inv = rigidInverse(penPaletteXf());
    const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
    if (ld.z > -1e-4f) return 0;   // (from its front only)
    t = -lo.z / ld.z;
    if (t <= 0 || t > 4) return 0;
    q = lo + ld * t;
    if (std::fabs(q.x) > BODY_W / 2 + RIM) return 0;
    if (q.y >= BODY_H / 2 && q.y <= BODY_H / 2 + BAR + RIM) return 1;
    if (std::fabs(q.y) <= BODY_H / 2 + RIM) return 2;
    return 0;
}

int App::penPaletteAt(vec3 q) const {
    for (int i = 0; i < CELLS; ++i) {
        if (!cellUsed(i)) continue;
        const vec3 c = cellAt(i);
        if (std::fabs(q.x - c.x) <= CELL / 2 && std::fabs(q.y - c.y) <= CELL / 2) return i;
    }
    return -1;
}

void App::updatePen(double) {
    const int h = penHand();
    const bool desktop = !inVr();
    auto pick = [&](int i) {
        if (i < 0) return;
        if (i == WALL_CELL) {   // (VR's tip rests on it: once)
            if (i != penPicked_) {
                settings.penWalls = !settings.penWalls, settings.save();
                status = settings.penWalls ? "the brush paints walls it touches" : "the brush draws in the air only";
            }
        } else if (i < COLS * ROWS) penColor_ = swatch(i);
        else penWidth_ = WIDTHS[i - COLS * ROWS];
    };
    // what is pressed: draw (the desktop's click, VR's trigger), rub out (the desktop's right button)
    bool draw = false, erase = false;
    const bool menuOpen = menusOpen();
    if (h >= 0 && !menuOpen) {
        if (desktop) {
            draw = penShot_ || (captured_ && glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS);
            erase = captured_ && glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
        } else if (vr_) {
            draw = vr_->hands[h].trigger;
            if (draw) trigBlocked_[h] = true;   // (not a click on what its ray points at too)
        }
    }
    auto it = h >= 0 ? session.props.find(held_[h]) : session.props.end();
    const uint32_t pen = it != session.props.end() ? it->first : 0;
    // the desktop: the right button turns the pen round, its back ahead, and back again
    if (desktop && h == 1 && erase != penFlipped_) {
        heldOffset_[1] = heldOffset_[1] * mat4::rotateY(PI);
        penFlipped_ = erase;
    }
    if (h < 0) penFlipped_ = false;
    const mat4 pxf = pen ? transformMat(it->second.xf) : mat4();
    const vec3 tip = pxf.transformPoint({0, 0, PEN_TIP_Z}), back = pxf.transformPoint({0, 0, PEN_BACK_Z});
    // the palette: held by its title bar and moved (VR: either hand's ray and trigger; the desktop: aimed at, dragged),
    // kept where it is put, with us. A colour: VR, the tip touching a swatch; the desktop, aimed at and clicked
    bool picked = false;
    if (pen) {
        auto moveTo = [&](vec3 o, vec3 d) {
            const vec3 at = o + d * penPalHeldT_;
            const mat4 f = penPaletteFacing(at);
            const vec3 x{f.m[0], f.m[1], f.m[2]}, y{f.m[4], f.m[5], f.m[6]};
            penPalOffset_ = rigidInverse(penPaletteFrame()).transformPoint(at - x * penPalHeldQ_.x - y * penPalHeldQ_.y);
            penPalPlaced_ = true;
        };
        if (!desktop && vr_) {
            for (int hh = 0; hh < 2; ++hh) {
                const bool trig = vr_->hands[hh].trigger;
                float t = 0;
                vec3 q;
                const int where = penPaletteHit(vrRayO_[hh], vrRayD_[hh], t, q);
                if (where) vrLaser_[hh] = t, vrLaserAt_[hh] = Laser::Ui;   // (the laser stops on it)
                if (trig && !penPalTrigWas_[hh] && penPalHeld_ < 0 && where == 1) {
                    penPalHeld_ = hh, penPalHeldT_ = t, penPalHeldQ_ = q;
                    trigBlocked_[hh] = true;
                }
                if (penPalHeld_ == hh) {
                    if (trig) moveTo(vrRayO_[hh], vrRayD_[hh]);
                    else penPalHeld_ = -1;
                }
                penPalTrigWas_[hh] = trig;
            }
            if (penPalHeld_ == h) draw = false;   // (the pen's own hand moving it: no line)
            const vec3 q = rigidInverse(penPaletteXf()).transformPoint(tip);
            if (penPalHeld_ < 0 && std::fabs(q.z) < 0.02f) {
                const int i = penPaletteAt(q);
                if (i >= 0) pick(i), picked = true;
                penPicked_ = i;
            } else penPicked_ = -1;
        } else if (desktop) {
            const Pose p = localPose();
            const vec3 o = v(p.headPos), d = qrot(p.headRot, {0, 0, -1});
            if (draw && !penDrawWas_) {
                float t = 0;
                vec3 q;
                const int where = penPaletteHit(o, d, t, q);
                if (where == 1) penPalHeld_ = 2, penPalHeldT_ = t, penPalHeldQ_ = q, penPickWas_ = true;
                else if (where == 2) {   // (on the palette: a colour, or nothing; never a line)
                    pick(penPaletteAt(q));
                    picked = true, penPickWas_ = true;
                }
            }
            if (penPalHeld_ == 2) {
                if (draw) moveTo(o, d);
                else penPalHeld_ = -1;
            }
        }
    } else {
        penPalHeld_ = -1;
    }
    if (penPickWas_ && !draw) penPickWas_ = false;
    if (penPickWas_ || (picked && !desktop)) draw = false;   // (choosing a colour draws nothing)
    // VR: the trigger pressed with the back on a line, nearer than the tip: rubbing out, while it is held
    auto nearest = [&](vec3 at, float slack) {
        std::vector<uint32_t> hit;
        for (const auto& [id, s] : session.strokes) {
            const float r = s.width / 2 + slack;
            for (size_t k = 0; k < s.pts.size(); ++k)
                if (segDist2(at, v(s.pts[k]), v(s.pts[k + 1 < s.pts.size() ? k + 1 : k])) < r * r) {
                    hit.push_back(id);
                    break;
                }
        }
        return hit;
    };
    if (!desktop && draw && !penDrawWas_) penErasing_ = !nearest(back, 0.025f).empty() && nearest(tip, 0.025f).empty();
    if (!desktop && !draw) penErasing_ = false;
    const bool rubbing = desktop ? erase : (draw && penErasing_);
    const bool drawing = draw && !(!desktop && penErasing_);
    // three quick clicks of what rubs out (VR: of the trigger, any end): all the pen drew, gone
    const bool tapDown = desktop ? (erase && !penEraseWas_) : (draw && !penDrawWas_);
    const bool tapUp = desktop ? (!erase && penEraseWas_) : (!draw && penDrawWas_);
    if (tapDown) penDownAt_ = now;
    if (tapUp && now - penDownAt_ < TAP) {
        penTaps_.push_back(now);
        std::erase_if(penTaps_, [&](double t) { return now - t > TRIPLE; });
        if (penTaps_.size() >= 3 && pen) {
            session.eraseStrokes(pen, {}, true);
            penTaps_.clear();
            penMine_.clear(), penLine_ = false;
            status = "the pen's lines rubbed out";
        }
    }
    // the wall it is at: VR, from its back to a little beyond its tip (pushed into the wall, it still paints it); the
    // desktop, what we look at, as far as the host lets a pen paint
    vec3 wallAt, wallN;
    bool wall = false;
    if (pen && settings.penWalls && !menuOpen) {
        const Pose p = localPose();
        const vec3 o = desktop ? v(p.headPos) : back, d = desktop ? qrot(p.headRot, {0, 0, -1}) : normalize(tip - back);
        const float reach = desktop ? WALL_REACH + 0.6f : length(tip - back) + 0.025f;
        const float t = world_.surfaceAt(o, d, reach, wallN);
        if (t >= 0) wallAt = o + d * t, wall = length(wallAt - tip) < WALL_REACH;
        for (const auto& [id, pr] : session.props) {   // (what stands before it isn't painted, nor the wall behind it)
            if (!wall) break;
            if (id == held_[0] || id == held_[1]) continue;
            mat4 xf;
            World* w = propScene(id, pr.hash, &xf);
            if (!w) continue;
            const mat4 inv = inverseMat(xf);
            const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
            if (w->rayHit(lo, ld, t) >= 0) wall = false;
        }
    }
    penAim_ = wall && !penErasing_ && !picked && !penPickWas_ && penPalHeld_ < 0, penAimAt_ = wallAt, penAimN_ = wallN;
    if (rubbing && pen && now - penEraseSentAt_ > 0.08) {
        std::vector<uint32_t> hit = nearest(back, desktop ? 0.03f : 0.015f);
        if (desktop && wall)
            for (uint32_t id : nearest(wallAt, 0.01f))   // (what is painted where we look)
                if (session.strokes[id].wall && std::find(hit.begin(), hit.end(), id) == hit.end()) hit.push_back(id);
        if (!hit.empty()) session.eraseStrokes(pen, hit, false), penEraseSentAt_ = now;
    }
    // drawing: points as the tip moves, sent a few times a second. A line begun on a wall stays on walls (off its edge
    // it stops, and goes on where it meets one again); VR's, begun in the air, goes on on the wall it comes to
    if (drawing && pen && !penDrawWas_) penOnWall_ = wall;
    if (drawing && pen && !desktop && wall) penOnWall_ = true;
    if (!drawing || !pen || (penLine_ && pen != penPen_)) penEnd();
    else if (penOnWall_ && !wall) penEnd();
    else {
        const vec3 at = penOnWall_ ? wallAt : tip, n = penOnWall_ ? wallN : vec3();
        bool on = penLine_ && penMine_.back().wall == penOnWall_ && penMine_.back().pts.size() < 4096;
        if (on && penOnWall_) {   // (round a corner, or on to another wall: another line, none across the gap)
            const vec3 last = v(penMine_.back().pts.back()), ln = v(penMine_.back().normals.back());
            const float far = length(at - last);
            on = dot(n, ln) > 0.9f && std::fabs(dot(at - last, ln)) < 0.01f + 0.25f * far && std::fabs(dot(at - last, n)) < 0.01f + 0.25f * far;
        }
        if (!on && (penLine_ || !penDrawWas_ || penOnWall_)) penEnd(), penBegin(pen, penOnWall_, at, n);
        else if (on && length(at - v(penMine_.back().pts.back())) > 0.004f) penPoint(at, n);
    }
    penSend(false);
    penDrawWas_ = draw || penPickWas_, penEraseWas_ = erase;
}

void App::penBegin(uint32_t pen, bool wall, vec3 at, vec3 n) {
    penKey_ = uint32_t(now * 1000) ^ (penKey_ + 1) * 2654435761u, penPen_ = pen;
    PenLocal l;
    l.key = penKey_, l.color = penColor_, l.width = penWidth_, l.wall = wall;
    penMine_.push_back(std::move(l));
    penLine_ = true, penSentPts_ = 0;
    penPoint(at, n);
}

void App::penPoint(vec3 at, vec3 n) {
    penMine_.back().pts.push_back(V(at));
    if (penMine_.back().wall) penMine_.back().normals.push_back(V(n));
}

void App::penSend(bool all) {
    if (!penLine_ || (!all && now - penSentAt_ < 0.05)) return;
    const PenLocal& l = penMine_.back();
    if (penSentPts_ >= l.pts.size()) return;
    const long k = long(penSentPts_);
    session.drawStroke(penPen_, l.key, l.color, l.width, {l.pts.begin() + k, l.pts.end()},
                       l.wall ? std::vector<V3>(l.normals.begin() + k, l.normals.end()) : std::vector<V3>());
    penSentPts_ = l.pts.size(), penSentAt_ = now;
}

void App::penEnd() {
    if (!penLine_) return;
    penSend(true);
    penMine_.back().until = now + 2;   // (ours shown till the host's copy has it all)
    penLine_ = false;
}

void App::drawPens() {
    // the lines we draw: ours as they grow (their own small buffers), till the host's copy has each
    std::erase_if(penMine_, [&](const PenLocal& l) {
        if (l.until == 0) return false;
        if (now > l.until) return true;
        for (const auto& [id, s] : session.strokes)
            if (s.author == session.myId && s.key == l.key && s.pts.size() >= l.pts.size()) return true;
        return false;
    });
    auto put = [](PenMesh& m, const std::vector<Renderer::StrokeVertex>& vs, const std::vector<uint32_t>& ts) {
        const uint32_t base = uint32_t(m.verts.size());
        m.verts.insert(m.verts.end(), vs.begin(), vs.end());
        for (uint32_t i : ts) m.tris.push_back(base + i);
    };
    uint64_t mine = 1469598103934665603ull, keys = mine;
    for (const PenLocal& l : penMine_) {
        keys = (keys ^ l.key) * 1099511628211ull;
        mine = ((mine ^ l.key) * 1099511628211ull ^ l.pts.size()) * 1099511628211ull;
    }
    if (mine != penMeshLocal_) {
        for (PenMesh& m : penLive_) m.verts.clear(), m.tris.clear(), ++m.rev;
        for (const PenLocal& l : penMine_) {
            std::vector<Renderer::StrokeVertex> vs;
            std::vector<uint32_t> ts;
            ribbon(l.pts, l.normals, l.width, l.color, vs, ts);
            put(penLive_[l.wall], vs, ts);
        }
        penMeshLocal_ = mine;
    }
    // everyone's: each line's ribbon made once (again only as it grows), all of them put together when one changes
    const uint64_t sig = (keys ^ session.strokesRevision) * 1099511628211ull;
    if (sig != penMeshSession_) {
        for (auto it = penLines_.begin(); it != penLines_.end();)
            it = session.strokes.count(it->first) ? std::next(it) : penLines_.erase(it);
        for (PenMesh& m : penAll_) m.verts.clear(), m.tris.clear(), ++m.rev;
        for (const auto& [id, s] : session.strokes) {
            if (s.author == session.myId && std::any_of(penMine_.begin(), penMine_.end(), [&, k = s.key](const PenLocal& l) { return l.key == k; })) continue;
            PenLine& l = penLines_[id];
            if (l.points != s.pts.size() || l.verts.empty()) {
                l.verts.clear(), l.tris.clear();
                ribbon(s.pts, s.normals, s.width, s.rgba, l.verts, l.tris);
                l.points = s.pts.size();
            }
            put(penAll_[s.wall], l.verts, l.tris);
        }
        penMeshSession_ = sig;
    }
    for (int k : {1, 0}) {   // (walls first: what is in the air is before them)
        renderer_.strokes(penAll_[k].verts, penAll_[k].tris, penAll_[k].rev, k * 2);
        renderer_.strokes(penLive_[k].verts, penLive_[k].tris, penLive_[k].rev, k * 2 + 1);
    }
    // a pen in hand: its tip in the colour it draws, the palette by us
    const int h = penHand();
    if (h < 0 || cameraPass_) return;
    auto it = session.props.find(held_[h]);
    if (it == session.props.end()) return;
    float col[4];
    unpack(penColor_, col);
    const mat4 pxf = transformMat(it->second.xf);
    renderer_.box(pxf * mat4::translate({0, 0, PEN_TIP_Z + 0.004f}) * mat4::scale(vec3(0.0075f, 0.0075f, 0.009f)), col, 0.3f);
    if (penAim_ && !penLine_) {   // (where it would paint, and how wide)
        vec3 y = std::fabs(penAimN_.y) < 0.95f ? vec3(0, 1, 0) : vec3(1, 0, 0);
        const vec3 x = normalize(cross(y, penAimN_)), at = penAimAt_ + penAimN_ * (0.002f + 0.0015f * length(v(localPose().headPos) - penAimAt_));
        y = cross(penAimN_, x);
        mat4 m;
        m.m[0] = x.x, m.m[1] = x.y, m.m[2] = x.z, m.m[4] = y.x, m.m[5] = y.y, m.m[6] = y.z;
        m.m[8] = penAimN_.x, m.m[9] = penAimN_.y, m.m[10] = penAimN_.z, m.m[12] = at.x, m.m[13] = at.y, m.m[14] = at.z;
        const float w = std::max(penWidth_, 0.006f);
        renderer_.board(m * mat4::scale(vec3(w, w, 1)), col, {w, w, w / 2, 15});
    }
    // the palette: a window's frame, its title bar (lit while held or aimed at) with a grip on it, the swatches
    const mat4 pal = penPaletteXf();
    bool barLit = penPalHeld_ >= 0;
    if (!barLit) {
        float t = 0;
        vec3 q;
        if (inVr()) {
            for (int hh = 0; hh < 2; ++hh) barLit = barLit || penPaletteHit(vrRayO_[hh], vrRayD_[hh], t, q) == 1;
        } else {
            const Pose p = localPose();
            barLit = penPaletteHit(v(p.headPos), qrot(p.headRot, {0, 0, -1}), t, q) == 1;
        }
    }
    const float frame[4] = {0.24f, 0.27f, 0.34f, 1}, body[4] = {0.09f, 0.10f, 0.13f, 1};
    const float title[4] = {barLit ? 0.25f : 0.13f, barLit ? 0.28f : 0.15f, barLit ? 0.36f : 0.20f, 1};
    const float fullH = BODY_H + BAR;
    renderer_.board(pal * mat4::translate({0, BAR / 2, -0.0015f}) * mat4::scale(vec3(BODY_W + 2 * RIM, fullH + 2 * RIM, 1)), frame,
                    {BODY_W + 2 * RIM, fullH + 2 * RIM, 0.008f, 15});
    renderer_.board(pal * mat4::translate({0, 0, -0.001f}) * mat4::scale(vec3(BODY_W, BODY_H, 1)), body, {BODY_W, BODY_H, 0.006f, 3});
    renderer_.board(pal * mat4::translate({0, BAR_Y, -0.001f}) * mat4::scale(vec3(BODY_W, BAR, 1)), title, {BODY_W, BAR, 0.006f, 12});
    const float grip[4] = {0.58f, 0.62f, 0.70f, 1};
    for (int k = -1; k <= 1; ++k)   // (three short lines: hold it here)
        renderer_.board(pal * mat4::translate({0, BAR_Y + float(k) * 0.005f, -0.0005f}) * mat4::scale(vec3(0.04f, 0.0016f, 1)), grip, {0.04f, 0.0016f, 0.0008f, 15});
    renderer_.board(pal * mat4::translate({-BODY_W / 2 + 0.014f, BAR_Y, -0.0005f}) * mat4::scale(vec3(0.011f, 0.011f, 1)), col, {0.011f, 0.011f, 0.0055f, 15});
    for (int i = 0; i < CELLS; ++i) {
        if (!cellUsed(i)) continue;
        const vec3 c = cellAt(i);
        if (i == WALL_CELL) {   // (walls or not: a wall with a stroke of the brush on it, framed while on, dim while off)
            const bool on = settings.penWalls;
            const float ring[4] = {1, 1, 1, 1}, wallC[4] = {on ? 0.78f : 0.25f, on ? 0.74f : 0.24f, on ? 0.66f : 0.22f, 1};
            if (on) renderer_.board(pal * mat4::translate(c + vec3(0, 0, 0.0005f)) * mat4::scale(vec3(CELL, CELL, 1)), ring, {CELL, CELL, 0.004f, 15});
            const float sz = CELL - 0.004f;
            renderer_.board(pal * mat4::translate(c + vec3(0, 0, 0.001f)) * mat4::scale(vec3(sz, sz, 1)), wallC, {sz, sz, 0.003f, 15});
            float dab[4];
            unpack(penColor_, dab);
            if (!on)
                for (int k = 0; k < 3; ++k) dab[k] *= 0.4f;
            renderer_.board(pal * mat4::translate(c + vec3(0, 0, 0.0015f)) * mat4::rotateZ(0.6f) * mat4::scale(vec3(0.013f, 0.0045f, 1)), dab, {0.013f, 0.0045f, 0.00225f, 15});
            continue;
        }
        const bool widthCell = i >= COLS * ROWS;
        const bool chosen = widthCell ? std::fabs(WIDTHS[i - COLS * ROWS] - penWidth_) < 1e-5f : swatch(i) == penColor_;
        if (chosen) {
            const float ring[4] = {1, 1, 1, 1};
            renderer_.board(pal * mat4::translate(c + vec3(0, 0, 0.0005f)) * mat4::scale(vec3(CELL, CELL, 1)), ring, {CELL, CELL, 0.004f, 15});
        }
        float sc[4];
        unpack(widthCell ? penColor_ : swatch(i), sc);
        const float sz = widthCell ? std::min(CELL - 0.004f, 0.003f + 0.5f * std::sqrt(WIDTHS[i - COLS * ROWS]) * 0.13f) : CELL - 0.004f;
        renderer_.board(pal * mat4::translate(c + vec3(0, 0, 0.001f)) * mat4::scale(vec3(sz, sz, 1)), sc, {sz, sz, widthCell ? sz / 2 : 0.003f, 15});
    }
}

} // namespace spatia
