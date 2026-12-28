// The quick ring's Place: its models (the history of those placed, the most used first), its primitives (Forma's,
// made props once and kept in the cache) and the editor, switched on and off there.
//
// The editor shapes props with Forma's own kernel (Animus/src/core: booleans, split, push/pull, its Line's drawing and
// face finding). What it may touch: our own props (any, as the host) that lie within EDIT_REACH of us (a square 6 m
// across, as high), never the world. Each prop's shape is its .forma body (primitives', and what the editor made) or,
// for any other model, its triangles. An edit makes new props from the shapes and takes the old ones away: the host
// checks the new ones as it checks any prop (its Policy), and everyone sees the result. Undo and Redo are ours alone:
// what each step took away and put up, by its bytes and where it was.
//
// Its window (a tool's: open beside the game) floats with us while it is on: VR beside us, a little low on the left,
// turning only when we turn well away; the desktop where it was put, Alt freeing the mouse to it.
#include "client/app.hpp"
#include "common/edit_shape.hpp"
#include "common/edit_snap.hpp"
#include "common/forma_state.hpp"
#include "common/pack_check.hpp"
#include "common/primitives.hpp"
#include "common/prop.hpp"
#include "common/ray_pick.hpp"
#include "core/Components.h"
#include "core/Solids.h"
#include "core/Triangulate.h"
#include "core/Units.h"
#include "engine/identity.hpp"
#include "engine/vr.hpp"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <map>
#include <set>

namespace fs = std::filesystem;

namespace spatia {

namespace {
constexpr float PI = 3.14159265f;
constexpr float EDIT_REACH = 3;          // (metres each way from our feet: 6 m across)
constexpr float ERASE_VR = 0.02f, ERASE_ANGLE = 0.014f;   // (the eraser takes the edge this near the tip; aside of the ray)
constexpr size_t MAX_SHAPE_TRIS = 60000; // (a model with more: not edited)
constexpr size_t MERGE_TRIS = 6000;      // (a model of triangles with no more: its flat faces made whole)
constexpr size_t MAX_STEPS = 40;         // (undo's memory)
const float SURFACE[3] = {0.80f, 0.81f, 0.84f};

vec3 v(const V3& a) { return {a.x, a.y, a.z}; }
vec3 qrot(const Quat& q, vec3 p) { return quatMat(q).transformPoint(p); }
double wallClock() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }
std::string historyFile() { return dataDir() + "/model_history.json"; }

// Forma's coordinates (Z up) and Spatia's (Y up): C (x, y, z) -> (x, z, -y); its inverse is its transpose
mat4 formaC() {
    mat4 c;
    c(0, 0) = 1, c(1, 1) = 0, c(2, 2) = 0, c(1, 2) = 1, c(2, 1) = -1;
    return c;
}
mat4 formaCi() {
    mat4 c;
    c(0, 0) = 1, c(1, 1) = 0, c(2, 2) = 0, c(2, 1) = 1, c(1, 2) = -1;
    return c;
}
forma::Mat4 toForma(const mat4& m) {
    forma::Mat4 r;
    for (int i = 0; i < 16; ++i) r.m[i] = m.m[i];
    return r;
}
// a whole mesh moved (its normals made again; nothing welded)
void moveMesh(forma::Mesh& m, const mat4& xf) {
    std::set<forma::Id> all;
    for (forma::Id i = 0; i < forma::Id(m.vertices.size()); ++i)
        if (m.vertices[size_t(i)].alive) all.insert(i);
    m.transformVertices(all, toForma(xf), false);
}
vec3 toS(const forma::Vec3& p) { return {float(p.x), float(p.z), float(-p.y)}; }
forma::Vec3 toF(vec3 p) { return {p.x, -p.z, p.y}; }

// a face's triangles (its loops laid flat on its plane), as corner ids
std::vector<std::array<forma::Id, 3>> faceTriangles(const forma::Mesh& m, forma::Id f) {
    const forma::Face& F = m.faces[size_t(f)];
    forma::Vec3 n = F.normal;
    if (n.length2() < 0.5) n = forma::Vec3(0, 0, 1);
    const forma::Vec3 a = std::fabs(n.x) < 0.9 ? forma::Vec3(1, 0, 0) : forma::Vec3(0, 1, 0);
    const forma::Vec3 u = n.cross(a).normalized(), w = n.cross(u);
    std::vector<std::vector<forma::Vec2>> loops;
    std::vector<forma::Id> ids;
    auto loop = [&](const std::vector<forma::Id>& l) {
        std::vector<forma::Vec2> pts;
        for (forma::Id i : l) {
            const forma::Vec3& p = m.vertices[size_t(i)].p;
            pts.push_back({p.dot(u), p.dot(w)});
            ids.push_back(i);
        }
        loops.push_back(std::move(pts));
    };
    loop(F.outer);
    for (const auto& h : F.holes) loop(h);
    std::vector<std::array<forma::Id, 3>> out;
    for (const auto& t : forma::triangulatePolygon(loops))
        if (t[0] >= 0 && t[1] >= 0 && t[2] >= 0 && size_t(std::max({t[0], t[1], t[2]})) < ids.size())
            out.push_back({ids[size_t(t[0])], ids[size_t(t[1])], ids[size_t(t[2])]});
    return out;
}

// thin quads along lines (a, b pairs), facing the eye: the overlay's triangles
void lineQuads(const std::vector<vec3>& lines, vec3 eye, float width, std::vector<vec3>& out) {
    for (size_t i = 0; i + 1 < lines.size(); i += 2) {
        const vec3 a = lines[i], b = lines[i + 1], mid = (a + b) * 0.5f;
        vec3 side = cross(b - a, eye - mid);
        if (length(side) < 1e-6f) continue;
        side = normalize(side) * (width * std::max(0.3f, length(eye - mid)) * 0.5f);
        out.insert(out.end(), {a - side, b - side, b + side, a - side, b + side, a + side});
    }
}
} // namespace

// ---- the editor's state: what it knows of each shape, what is selected, the tool's press, undo ----
struct EditorState {
    struct Shape {
        bool ok = false;
        std::string why;
        forma::Mesh mesh;                      // (Forma's coordinates: the prop's own, Z up)
        std::vector<pick::Tri> tris;           // (the prop's own, Y up)
        std::vector<forma::Id> triFace;        // (each triangle's face)
        std::vector<vec3> edges;               // (drawn edges: pairs, the prop's own, Y up)
        std::vector<forma::Id> edgeIds;        // (each pair's edge)
        std::vector<vec3> corners, middles, centres;   // (to snap to: corners, drawn edges' middles, faces' middles)
        vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
    };
    std::map<std::string, std::shared_ptr<Shape>> shapes;   // by the prop's hash
    std::map<std::string, double> notYet;                     // (hashes whose model hasn't come: tried again then)
    App::EditTool tool = App::EditTool::None;
    std::vector<uint32_t> sel;                 // (in the order chosen: the first is where results go)
    std::set<std::string> pending;             // (hashes put up, not yet back from the host: edits wait)
    double pendingSince = 0;
    std::set<std::string> selectWhenBack;      // (results: selected as they come)
    struct Placed {
        std::vector<uint8_t> bytes;
        Transform xf;
        std::string hash;
    };
    struct Step {
        std::vector<Placed> removed, added;
    };
    std::vector<Step> undo, redo;
    bool downWas = false;
    // Scale: the box of the selection in the first's frame; the corner held (-1 none), where it is now
    int handle = -1;
    vec3 boxLo, boxHi, handleAt;
    float handleT = 0;
    // Push/Pull: the face held, its prop, where it was taken, how far it has gone
    uint32_t pushProp = 0;
    forma::Id pushFace = forma::kNone;
    vec3 pushFrom, pushNormal;
    float pushDist = 0, pushT = 0;
    vec3 pushPlane;                            // (a corner of the face: how far it goes is from its plane)
    // Draw (Forma's Line): the chain's last point (world), whether one is started; lines drawn in the air before
    // they make a face (world, Forma's coordinates), the prop the chain draws on (0: the air)
    bool drawing = false;
    vec3 drawFrom;
    uint32_t drawOn = 0;
    std::string drawOnHash;   // (the shape drawn on, made again: found by its model as it comes back)
    forma::Mesh sketch;
    vec3 sketchOrigin;
    // Rectangle: its first corner, the way out of the face it is on (nought: in the air), what it is now
    bool boxing = false;
    vec3 boxFrom, boxNormal;
    uint32_t boxOn = 0;
    snap::Rect rect;
    snap::Round round;                         // (Circle, Polygon: boxFrom is its middle)
    double pushDeep = 0;                       // (Push/Pull: how far in till it comes out the back, in the world; 0: no telling)
    // Eraser: the edge under it, those it has been over since pressed (each shape's; the lines in the air's: prop 0)
    std::pair<uint32_t, forma::Id> eraseAt{0, forma::kNone};
    std::set<std::pair<uint32_t, forma::Id>> erasing;
    // what is pointed at now (for the hint and the highlight)
    vec3 aim;
    snap::Result snap;
    // what is written in the room: lengths, what it snaps to; each on a picture of its own
    struct Label {
        std::string text;
        vec3 at;
        Rgba colour;
    };
    std::vector<Label> labels;
    struct LabelPicture {
        std::unique_ptr<Window> w;
        std::string text;
        Rgba colour;
    };
    std::vector<LabelPicture> pictures;
};

// ---- Place: the history, the primitives ----
void App::placeFromHistory(const std::string& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        status = fs::path(path).filename().string() + " is gone from where it was: taken out of the list";
        forgetModel(path);
        return;
    }
    placeProp(path, 1);
    modelHistory.use(path, wallClock());
    ensureDir(dataDir());
    modelHistory.save(historyFile());
}

void App::forgetModel(const std::string& path) {
    if (modelHistory.remove(path)) modelHistory.save(historyFile());
}

std::string App::primitivePath(int i) {
    // (its version in the name: primitives made otherwise later go to a new file, not the old one)
    const std::string dir = cacheDir() + "/primitives";
    const std::string path = dir + "/" + primitiveId(i) + "-1.prop";
    std::error_code ec;
    if (fs::is_regular_file(path, ec)) return path;
    ensureDir(dir);
    const std::vector<uint8_t> bytes = primitiveProp(i);
    if (bytes.empty() || !writeFileBytes(path + ".tmp", bytes) || !replaceFile(path + ".tmp", path)) return "";
    return path;
}

// ---- the editor on and off, its window ----
void App::setEditor(bool on) {
    const Policy& pol = session.policy;
    if (on && (!pol.editor || !pol.props || !pol.interact)) {
        status = !pol.interact ? "the host lets you only walk about here" : "the host doesn't let you use the editor";
        return;
    }
    if (!ed_) ed_ = std::make_shared<EditorState>();
    editorOn = on;
    if (on) {
        Window& w = window("editor", "Editor", 320, 560);
        w.tool = true;
        const bool fresh = !w.placed && !inVr();
        openWindow("editor");
        if (fresh) w.x = 16, w.y = 60, w.placed = true;   // (the desktop: aside, what is shaped is before us)
    } else {
        closeWindow("editor");
        ed_->tool = EditTool::None, ed_->sel.clear(), ed_->drawing = false, ed_->handle = -1, ed_->pushProp = 0;
        ed_->boxing = false, ed_->erasing.clear(), ed_->labels.clear();
        ed_->sketch = forma::Mesh();
    }
}

App::EditTool App::editTool() const { return ed_ ? ed_->tool : EditTool::None; }
void App::setEditTool(EditTool t) {
    if (!ed_) return;
    ed_->tool = ed_->tool == t ? EditTool::None : t;   // (its button again: off)
    ed_->drawing = false, ed_->handle = -1, ed_->pushProp = 0, ed_->boxing = false, ed_->erasing.clear();
}
size_t App::editSelected() const { return ed_ ? ed_->sel.size() : 0; }
bool App::editCanUndo() const { return ed_ && !ed_->undo.empty(); }
bool App::editCanRedo() const { return ed_ && !ed_->redo.empty(); }

std::string App::editHint() const {
    if (!ed_) return "";
    const bool vr = inVr();
    if (!ed_->pending.empty()) return "Waiting for the host to put up what was made...";
    switch (ed_->tool) {
    case EditTool::Select:
        return vr ? "Touch a shape with the pen's tip (or point at it) and pull the trigger: selected; again: not."
                  : "Click a shape: selected; again: not. (Alt frees the mouse for this window.)";
    case EditTool::Scale:
        if (ed_->sel.empty()) return "Select something first.";
        return vr ? "Take a corner of the box with the trigger and move it; let go to scale." : "Drag a corner of the box; let go to scale.";
    case EditTool::Draw:
        return ed_->drawing ? "Click the next point; back on the first closes a face. Click the last point again to stop."
                            : "Click where the line starts: corners, middles, edges and faces of shapes snap.";
    case EditTool::Rectangle:
        return ed_->boxing ? "Click the opposite corner." : "Click a corner: on a face it is cut into it, in the air it is a new face to push into a box.";
    case EditTool::Circle:
        return ed_->boxing ? "Click how wide it is." : "Click its middle: on a face it is cut into it; pushed through, it is a hole.";
    case EditTool::Polygon:
        return ed_->boxing ? "Click its first corner." : "Click its middle. Sides below; on a face it is cut into it.";
    case EditTool::Erase:
        return vr ? "Touch edges with the pen's tip, the trigger held: rubbed out as you let go." : "Click an edge, or drag over several: rubbed out as you let go.";
    case EditTool::PushPull: return "Take a face (the trigger, or a click) and move it in or out; let go to push or pull it. Pushed to the back or past it, it cuts a hole.";
    default: break;
    }
    return "Choose a tool. Union and Split take two or more selected shapes.";
}

// a prop's shape: its .forma body, or its model's triangles (null: not yet here)
static std::shared_ptr<EditorState::Shape> makeShape(const std::vector<uint8_t>& bytes, const Model* model) {
    auto s = std::make_shared<EditorState::Shape>();
    PropConfig cfg;
    std::vector<uint8_t> formaBytes;
    std::vector<std::pair<std::string, std::string>> scripts;
    bool have = false;
    if (readProp(bytes, cfg, formaBytes, scripts) && !formaBytes.empty() && std::fabs(cfg.scale - 1) < 1e-4f) {
        forma::ModelState st;
        std::string err;
        if (readFormaState(formaBytes, st, err) && st.instances.empty() && st.mesh.aliveFaceCount() > 0) s->mesh = st.mesh, have = true;
    }
    if (!have && model) {   // (any other model: its triangles, welded, as one mesh)
        size_t n = 0;
        for (const ModelBatch& b : model->batches) n += b.layer || b.shell ? 0 : b.indices.size() / 3;
        if (n == 0 || n > MAX_SHAPE_TRIS) {
            s->why = n ? "too many triangles to edit" : "nothing to edit";
            return s;
        }
        for (const ModelBatch& b : model->batches) {
            if (b.layer || b.shell) continue;
            for (size_t k = 0; k + 2 < b.indices.size(); k += 3) {
                forma::Id c[3];
                for (int j = 0; j < 3; ++j) {
                    const uint32_t i = b.indices[k + size_t(j)];
                    if (i >= b.verts.size()) goto next;
                    const float* p = b.verts[i].pos;
                    c[j] = s->mesh.addVertex(toF({p[0], p[1], p[2]}));
                }
                if (c[0] != c[1] && c[1] != c[2] && c[0] != c[2]) {
                    s->mesh.addEdgeRaw(c[0], c[1]), s->mesh.addEdgeRaw(c[1], c[2]), s->mesh.addEdgeRaw(c[2], c[0]);
                    s->mesh.addFaceRaw({c[0], c[1], c[2]}, {});
                }
            next:;
            }
        }
        if (n <= MERGE_TRIS) mergeFlat(s->mesh);
        have = s->mesh.aliveFaceCount() > 0;
    }
    if (!have) {
        if (s->why.empty()) s->why = model ? "nothing to edit" : "";
        return model ? s : nullptr;
    }
    // what it is drawn and picked by: its faces' triangles, its drawn edges, its corners and edges' middles
    const forma::Mesh& m = s->mesh;
    for (forma::Id f = 0; f < forma::Id(m.faces.size()); ++f) {
        if (!m.faces[size_t(f)].alive) continue;
        for (const auto& t : faceTriangles(m, f)) {
            pick::Tri tri;
            const vec3 a = toS(m.vertices[size_t(t[0])].p), b = toS(m.vertices[size_t(t[1])].p), c = toS(m.vertices[size_t(t[2])].p);
            std::copy_n(&a.x, 3, tri.a), std::copy_n(&b.x, 3, tri.b), std::copy_n(&c.x, 3, tri.c);
            s->tris.push_back(tri), s->triFace.push_back(f);
        }
    }
    for (const forma::Edge& e : m.edges) {
        if (!e.alive || e.v[0] < 0 || e.v[1] < 0) continue;
        const vec3 a = toS(m.vertices[size_t(e.v[0])].p), b = toS(m.vertices[size_t(e.v[1])].p);
        if (!e.soft && !e.hidden) s->edges.push_back(a), s->edges.push_back(b), s->edgeIds.push_back(forma::Id(&e - m.edges.data())), s->middles.push_back((a + b) * 0.5f);
    }
    for (const forma::Face& f : m.faces) {   // (a mesh of triangles has no middles worth it)
        if (!f.alive || f.outer.size() < 4) continue;
        vec3 mid;
        for (forma::Id i : f.outer) mid += toS(m.vertices[size_t(i)].p) * (1.0f / float(f.outer.size()));
        s->centres.push_back(mid);
    }
    for (const forma::Vertex& vx : m.vertices)
        if (vx.alive) {
            const vec3 p = toS(vx.p);
            s->corners.push_back(p);
            s->lo = {std::min(s->lo.x, p.x), std::min(s->lo.y, p.y), std::min(s->lo.z, p.z)};
            s->hi = {std::max(s->hi.x, p.x), std::max(s->hi.y, p.y), std::max(s->hi.z, p.z)};
        }
    s->ok = !s->tris.empty();
    if (!s->ok) s->why = "nothing to edit";
    return s;
}

// ---- the editor's work, each frame ----
namespace {
struct Pointer {
    vec3 o, d;          // its ray (the desktop: the eye's; VR: the right hand's)
    vec3 tip;           // VR: the pen's tip
    bool vr = false, press = false, down = false, release = false;
};
} // namespace

void App::updateEditor(double) {
    if (!editorOn || !ed_) return;
    EditorState& E = *ed_;
    if (!session.policy.editor || !session.policy.props || !session.policy.interact) {   // (the host took it away: off)
        setEditor(false);
        status = "The host switched the editor off.";
        return;
    }
    if (!isOpen("editor")) {   // (closed by its X: the editor off)
        setEditor(false);
        return;
    }
    // results coming back: selected as they come; the wait over (or given up after a while)
    for (const auto& [id, pr] : session.props)
        if (pr.owner == session.myId) {
            if (E.pending.erase(pr.hash) && E.selectWhenBack.erase(pr.hash) && std::find(E.sel.begin(), E.sel.end(), id) == E.sel.end()) E.sel.push_back(id);
        }
    if (!E.pending.empty() && now - E.pendingSince > 8) E.pending.clear(), E.selectWhenBack.clear();
    // what may still be selected: our props, here, within reach
    const vec3 feet = v(feet_);
    std::erase_if(E.sel, [&](uint32_t id) {
        auto it = session.props.find(id);
        if (it == session.props.end()) return true;
        const vec3 p = v(it->second.xf.pos);
        return std::fabs(p.x - feet.x) > EDIT_REACH + 1 || std::fabs(p.z - feet.z) > EDIT_REACH + 1;
    });
    for (auto it = E.shapes.begin(); it != E.shapes.end();) {   // (shapes no prop has any more: let go)
        bool used = false;
        for (const auto& [id, pr] : session.props) used = used || pr.hash == it->first;
        it = used ? std::next(it) : E.shapes.erase(it);
    }

    // VR: the window with us; held and moved, it stays where it was put, about us
    if (inVr()) {
        Window& w = window("editor", "Editor", 0, 0);
        const Pose p = localPose();
        const vec3 f = qrot(p.headRot, {0, 0, -1});
        const float look = std::fabs(f.x) + std::fabs(f.z) > 1e-4f ? std::atan2(-f.x, -f.z) : yaw_;
        if (!editorFollowSet_) editorYaw_ = look, editorFollowSet_ = true;
        const bool held = gui_.dragging("editor") || gui_.resizing("editor");
        if (!held) {
            float d = look - editorYaw_;
            while (d > PI) d -= 2 * PI;
            while (d < -PI) d += 2 * PI;
            if (std::fabs(d) > 0.9f) editorYaw_ += d - (d > 0 ? 0.9f : -0.9f);
        }
        const vec3 head = v(p.headPos);
        const mat4 frame = mat4::translate(head) * mat4::rotateY(editorYaw_);
        if (held) {
            editorOffset_ = rigidInverse(frame).transformPoint({w.vrPos[0], w.vrPos[1], w.vrPos[2]});
            editorPlaced_ = true;
        } else {
            const vec3 at = frame.transformPoint(editorPlaced_ ? editorOffset_ : vec3(-0.45f, -0.3f, -0.55f));
            const Quat q = yawQuat(std::atan2(head.x - at.x, head.z - at.z));   // (facing the eye, upright)
            w.vrPos[0] = at.x, w.vrPos[1] = at.y, w.vrPos[2] = at.z;
            w.vrRot[0] = q.x, w.vrRot[1] = q.y, w.vrRot[2] = q.z, w.vrRot[3] = q.w;
            w.placed = true, w.vrScale = 0.55f;
        }
    }

    // the pointer: VR the right hand (its ray, the pen's tip; the trigger), the desktop the eye (a click, the mouse
    // looking: not over a window)
    Pointer P;
    {
        const Pose p = localPose();
        if (inVr() && vr_) {
            P.vr = true;
            editorFinger(P.o, P.d);
            P.tip = P.o + P.d * FINGER_BEAM;
            const bool onUi = vrLaserAt_[1] == Laser::Ui;
            P.down = vr_->hands[1].trigger && !holdingWith(1) && (E.downWas || !onUi) && !isOpen("emotions");
        } else {
            P.o = v(p.headPos), P.d = qrot(p.headRot, {0, 0, -1});
            P.tip = P.o;
            P.down = editShot_ || (captured_ && !menusOpen() && glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS);
        }
        P.press = P.down && !E.downWas, P.release = !P.down && E.downWas;
        E.downWas = P.down;
        if (P.down && P.vr && E.tool != EditTool::None) trigBlocked_[1] = true;
    }
    const EditTool tool = E.pending.empty() ? E.tool : EditTool::None;   // (waiting for the host: nothing new)

    // what may be edited, and what the pointer meets (the nearest, by its triangles: the world is no part of it)
    auto editable = [&](uint32_t id, const Session::Prop& pr) -> EditorState::Shape* {
        if (pr.owner != session.myId && !host) return nullptr;
        const vec3 p = v(pr.xf.pos);
        if (std::fabs(p.x - feet.x) > EDIT_REACH || std::fabs(p.z - feet.z) > EDIT_REACH || std::fabs(p.y - feet.y) > 2 * EDIT_REACH) return nullptr;
        auto it = E.shapes.find(pr.hash);
        if (it == E.shapes.end()) {
            if (auto w = E.notYet.find(pr.hash); w != E.notYet.end() && now < w->second) return nullptr;
            std::vector<uint8_t> bytes;
            const auto g = modelFor(pr.hash);
            std::shared_ptr<EditorState::Shape> s;
            if (assets::get(pr.hash, bytes)) s = makeShape(bytes, g ? &g->model : nullptr);
            if (!s) return E.notYet[pr.hash] = now + 1, nullptr;   // (its model still coming: in a second)
            E.notYet.erase(pr.hash);
            it = E.shapes.emplace(pr.hash, s).first;
        }
        (void)id;
        return it->second->ok ? it->second.get() : nullptr;
    };
    for (const auto& [id, pr] : session.props) editable(id, pr);   // (their shapes known: lit while the editor is on)
    struct Hit {
        uint32_t id = 0;
        float t = -1;
        forma::Id face = forma::kNone;
    };
    auto pointAt = [&](vec3 o, vec3 d, float reach) {
        Hit h;
        for (const auto& [id, pr] : session.props) {
            EditorState::Shape* s = editable(id, pr);
            if (!s) continue;
            const mat4 inv = inverseMat(transformMat(pr.xf));
            const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
            for (size_t k = 0; k < s->tris.size(); ++k) {
                const float t = pick::rayTri(lo, ld, s->tris[k].a, s->tris[k].b, s->tris[k].c);
                if (t >= 0 && t <= reach && (h.t < 0 || t < h.t)) h.id = id, h.t = t, h.face = s->triFace[k];
            }
        }
        return h;
    };
    // VR's pen: the shape its tip is in (by its box, then nearest its middle), else what its ray meets
    auto touched = [&]() {
        Hit h;
        if (P.vr) {
            float best = 1e9f;
            for (const auto& [id, pr] : session.props) {
                EditorState::Shape* s = editable(id, pr);
                if (!s) continue;
                const vec3 q = inverseMat(transformMat(pr.xf)).transformPoint(P.tip);
                const float slack = 0.02f / std::max(0.01f, pr.xf.scale);
                if (q.x < s->lo.x - slack || q.y < s->lo.y - slack || q.z < s->lo.z - slack || q.x > s->hi.x + slack || q.y > s->hi.y + slack ||
                    q.z > s->hi.z + slack)
                    continue;
                const float dd = length(q - (s->lo + s->hi) * 0.5f);
                if (dd < best) best = dd, h.id = id, h.t = 0;
            }
            if (h.id) return h;
        }
        return pointAt(P.o, P.d, 12);
    };
    // what there is to snap to: the shapes' corners, middles and edges, those of the lines in the air
    auto scene = [&](uint32_t but = 0) {
        snap::Scene sc;
        for (const auto& [id, pr] : session.props) {
            EditorState::Shape* s = id == but ? nullptr : editable(id, pr);
            if (!s) continue;
            const mat4 xf = transformMat(pr.xf);
            for (const vec3& p : s->corners) sc.points.push_back({xf.transformPoint(p), id, snap::Kind::Endpoint});
            for (const vec3& p : s->middles) sc.points.push_back({xf.transformPoint(p), id, snap::Kind::Midpoint});
            for (const vec3& p : s->centres) sc.points.push_back({xf.transformPoint(p), id, snap::Kind::Center});
            for (size_t k = 0; k + 1 < s->edges.size(); k += 2) sc.edges.push_back({xf.transformPoint(s->edges[k]), xf.transformPoint(s->edges[k + 1]), id});
        }
        for (const forma::Edge& e : E.sketch.edges) {
            if (!e.alive || e.v[0] < 0 || e.v[1] < 0) continue;
            const vec3 a = toS(E.sketch.vertices[size_t(e.v[0])].p), b = toS(E.sketch.vertices[size_t(e.v[1])].p);
            sc.points.push_back({a, 0, snap::Kind::Endpoint}), sc.points.push_back({b, 0, snap::Kind::Endpoint});
            sc.points.push_back({(a + b) * 0.5f, 0, snap::Kind::Midpoint});
            sc.edges.push_back({a, b, 0});
        }
        return sc;
    };
    // the way out of a shape's face, in the world
    auto faceNormal = [&](uint32_t id, forma::Id face) -> vec3 {
        auto it = session.props.find(id);
        EditorState::Shape* s = it == session.props.end() ? nullptr : editable(id, it->second);
        if (!s || face == forma::kNone) return {};
        const mat4 T = transformMat(it->second.xf);
        return normalize(T.transformPoint(toS(s->mesh.faces[size_t(face)].normal)) - T.transformPoint({0, 0, 0}));
    };
    // where the pointer draws, going on from `from` (if started), on a shape's own axes if it is drawn on one
    auto query = [&](bool started, vec3 from, uint32_t on) {
        snap::Query q;
        q.p = {P.o, P.d, P.tip, P.vr};
        q.drawing = started, q.from = from, q.step = settings.editStep;
        const Hit h = P.vr ? pointAt(P.tip - P.d * 0.03f, P.d, 0.055f) : pointAt(P.o, P.d, 12);
        if (h.id) {
            q.surface = true, q.surfaceOn = h.id, q.surfaceN = faceNormal(h.id, h.face);
            q.surfaceAt = P.vr ? P.tip - P.d * 0.03f + P.d * h.t : P.o + P.d * h.t;
        }
        if (auto it = session.props.find(on); on && it != session.props.end()) {
            const Quat r = it->second.xf.rot;
            q.axes[0] = qrot(r, {1, 0, 0}), q.axes[1] = qrot(r, {0, 0, -1}), q.axes[2] = qrot(r, {0, 1, 0});
        }
        return q;
    };
    // lengths, as the player reads them; what is written beside what is drawn
    const animus::Units units = [&] {
        animus::Units u;
        u.unit = settings.editUnit == "mm" ? animus::LengthUnit::Millimeters : settings.editUnit == "m" ? animus::LengthUnit::Meters : animus::LengthUnit::Centimeters;
        u.precision = settings.editUnit == "mm" ? 0 : settings.editUnit == "m" ? 3 : 1;
        return u;
    }();
    auto say = [&](const std::string& text, vec3 at, Rgba colour = theme::text) {
        if (!text.empty()) E.labels.push_back({text, at, colour});
    };
    auto snapColour = [](snap::Kind k) -> Rgba {
        switch (k) {
        case snap::Kind::AxisRed: return {1, 0.35f, 0.32f, 1};
        case snap::Kind::AxisGreen: return {0.35f, 0.9f, 0.4f, 1};
        case snap::Kind::AxisBlue: return {0.45f, 0.62f, 1, 1};
        case snap::Kind::Parallel:
        case snap::Kind::Perpendicular: return {1, 0.45f, 1, 1};
        case snap::Kind::Midpoint: return {0.35f, 0.9f, 0.95f, 1};
        default: return {0.5f, 0.95f, 0.5f, 1};
        }
    };
    E.labels.clear();
    // a shape changed where it stands, or lines put in the air: a face made there becomes a shape of its own
    auto sketchToShape = [&](const std::string& what) {
        forma::Mesh m = E.sketch;
        Transform xf;
        xf.pos = {E.sketchOrigin.x, E.sketchOrigin.y, E.sketchOrigin.z};
        moveMesh(m, formaCi() * mat4::translate(-E.sketchOrigin) * formaC());
        editPut(m, xf, what);
        E.sketch = forma::Mesh();
    };

    // the selection's box in the first one's frame (Scale)
    auto selectionBox = [&](vec3& lo, vec3& hi, mat4& frame) {
        lo = {1e9f, 1e9f, 1e9f}, hi = {-1e9f, -1e9f, -1e9f};
        if (E.sel.empty()) return false;
        auto first = session.props.find(E.sel[0]);
        if (first == session.props.end()) return false;
        frame = transformMat(first->second.xf);
        const mat4 inv = inverseMat(frame);
        bool any = false;
        for (uint32_t id : E.sel) {
            auto it = session.props.find(id);
            if (it == session.props.end()) continue;
            EditorState::Shape* s = editable(id, it->second);
            if (!s) continue;
            const mat4 m = inv * transformMat(it->second.xf);
            for (int c = 0; c < 8; ++c) {
                const vec3 q = m.transformPoint({c & 1 ? s->hi.x : s->lo.x, c & 2 ? s->hi.y : s->lo.y, c & 4 ? s->hi.z : s->lo.z});
                lo = {std::min(lo.x, q.x), std::min(lo.y, q.y), std::min(lo.z, q.z)};
                hi = {std::max(hi.x, q.x), std::max(hi.y, q.y), std::max(hi.z, q.z)};
                any = true;
            }
        }
        return any;
    };

    E.snap = {}, E.eraseAt = {0, forma::kNone};
    switch (tool) {
    case EditTool::Select:
        if (P.press) {
            const Hit h = touched();
            if (h.id) {
                auto it = std::find(E.sel.begin(), E.sel.end(), h.id);
                if (it == E.sel.end()) E.sel.push_back(h.id);
                else E.sel.erase(it);
            }
        }
        break;
    case EditTool::Scale: {
        vec3 lo, hi;
        mat4 frame;
        if (!selectionBox(lo, hi, frame)) break;
        if (E.handle < 0) E.boxLo = lo, E.boxHi = hi;
        auto cornerW = [&](int c) { return frame.transformPoint({c & 1 ? E.boxHi.x : E.boxLo.x, c & 2 ? E.boxHi.y : E.boxLo.y, c & 4 ? E.boxHi.z : E.boxLo.z}); };
        if (P.press && E.handle < 0) {   // a corner taken: VR the nearest to the tip (or along the ray), the desktop along the ray
            float best = 1e9f;
            for (int c = 0; c < 8; ++c) {
                const vec3 w = cornerW(c);
                const float t = dot(w - P.o, P.d);
                float d = t > 0 ? length(P.o + P.d * t - w) / std::max(0.3f, t) : 1e9f;
                if (P.vr && length(w - P.tip) < 0.06f) d = 0;
                if (d < 0.05f && d < best) best = d, E.handle = c, E.handleT = std::max(0.1f, t);
            }
            if (E.handle >= 0) E.handleAt = cornerW(E.handle);
        }
        if (E.handle >= 0 && P.down) E.handleAt = P.vr ? P.tip : P.o + P.d * E.handleT;
        if (E.handle >= 0 && P.release) {   // let go: each selected shape scaled in the box's frame, about the far corner
            const int c = E.handle;
            E.handle = -1;
            const vec3 anchor{c & 1 ? E.boxLo.x : E.boxHi.x, c & 2 ? E.boxLo.y : E.boxHi.y, c & 4 ? E.boxLo.z : E.boxHi.z};
            const vec3 was{c & 1 ? E.boxHi.x : E.boxLo.x, c & 2 ? E.boxHi.y : E.boxLo.y, c & 4 ? E.boxHi.z : E.boxLo.z};
            const vec3 now3 = inverseMat(frame).transformPoint(E.handleAt);
            auto factor = [](float n, float w, float a) { return std::fabs(w - a) < 1e-5f ? 1.0f : std::clamp((n - a) / (w - a), 0.05f, 20.0f); };
            const vec3 k{factor(now3.x, was.x, anchor.x), factor(now3.y, was.y, anchor.y), factor(now3.z, was.z, anchor.z)};
            if (std::fabs(k.x - 1) < 0.01f && std::fabs(k.y - 1) < 0.01f && std::fabs(k.z - 1) < 0.01f) break;
            const mat4 S = frame * mat4::translate(anchor) * mat4::scale(k) * mat4::translate(-anchor) * inverseMat(frame);
            std::vector<std::pair<uint32_t, forma::Mesh>> made;
            for (uint32_t id : E.sel) {
                auto it = session.props.find(id);
                EditorState::Shape* s = it == session.props.end() ? nullptr : editable(id, it->second);
                if (!s) continue;
                const mat4 T = transformMat(it->second.xf);
                forma::Mesh m = s->mesh;
                moveMesh(m, formaCi() * inverseMat(T) * S * T * formaC());
                made.push_back({id, std::move(m)});
            }
            editReplace(made, "scaled");
        }
        break;
    }
    case EditTool::PushPull: {
        if (P.press && !E.pushProp) {
            const Hit h = P.vr ? [&] {   // (VR: the face the tip is on, else what the ray meets)
                Hit near = pointAt(P.tip - P.d * 0.03f, P.d, 0.08f);
                return near.id ? near : pointAt(P.o, P.d, 12);
            }()
                                 : pointAt(P.o, P.d, 12);
            auto it = session.props.find(h.id);
            EditorState::Shape* s = h.id && it != session.props.end() ? editable(h.id, it->second) : nullptr;
            if (s && h.face != forma::kNone) {
                const mat4 T = transformMat(it->second.xf);
                E.pushProp = h.id, E.pushFace = h.face, E.pushDist = 0;
                E.pushFrom = P.vr ? P.tip : P.o + P.d * h.t;
                E.pushT = h.t;
                const vec3 n = toS(s->mesh.faces[size_t(h.face)].normal);
                E.pushNormal = normalize(T.transformPoint(n) - T.transformPoint({0, 0, 0}));
                E.pushDeep = throughDepth(s->mesh, h.face) * double(it->second.xf.scale);
                E.pushPlane = T.transformPoint(toS(s->mesh.vertices[size_t(s->mesh.faces[size_t(h.face)].outer[0])].p));
            }
        }
        if (E.pushProp && P.down) {
            float d = E.pushDist;
            if (P.vr) d = dot(P.tip - E.pushFrom, E.pushNormal);
            else if (float t; snap::alongLine(P.o, P.d, E.pushFrom, E.pushNormal, t)) d = std::clamp(t, -5.0f, 5.0f);
            // level with a point it is held to (a corner, a middle: of any shape), else in whole steps
            snap::Query q = query(false, {}, 0);
            q.surface = false;
            const snap::Result at = snap::find(scene(), q);
            const float level = dot(at.at - E.pushPlane, E.pushNormal);
            if (snap::isPoint(at.kind) && std::fabs(level) > 1e-4f && std::fabs(level) < 5) E.snap = at, E.pushDist = level;
            else E.pushDist = snap::stepped(d, settings.editStep);
            // near its back or past it: just there, a hole (as Forma's: a face straight behind pulls it in)
            const float deep = float(E.pushDeep), pull = P.vr ? 0.012f : 0.012f * std::max(0.5f, length(E.pushFrom - P.o));
            const bool through = deep > 0 && E.pushDist < -(deep - std::min(pull, deep * 0.25f));
            if (through) E.pushDist = -deep;
            E.aim = E.pushFrom + E.pushNormal * E.pushDist;
            // (in or out of a solid: its sign says which; a loose face has no inside)
            const auto it = session.props.find(E.pushProp);
            const EditorState::Shape* s = it == session.props.end() ? nullptr : editable(E.pushProp, it->second);
            say(units.format(double(s && s->mesh.aliveFaceCount() == 1 ? std::fabs(E.pushDist) : E.pushDist)), E.aim);
            if (through) say("Right through", E.pushFrom + E.pushNormal * 0.02f, {0.35f, 0.9f, 0.95f, 1});
            if (E.snap.kind != snap::Kind::None) say(std::string("Level with ") + snap::label(E.snap.kind), E.snap.at, snapColour(E.snap.kind));
        }
        if (E.pushProp && P.release) {
            auto it = session.props.find(E.pushProp);
            EditorState::Shape* s = it == session.props.end() ? nullptr : editable(E.pushProp, it->second);
            const float dist = E.pushDist / std::max(1e-3f, it == session.props.end() ? 1.0f : it->second.xf.scale);
            if (s && std::fabs(dist) > 5e-4f) {
                forma::Mesh m = s->mesh;
                const Pushed done = pushFace(m, E.pushFace, double(dist));
                if (done != Pushed::No) editReplace({{E.pushProp, std::move(m)}}, done == Pushed::Through ? "cut through" : "pushed");
                else status = "That face can't be pushed or pulled so.";
            }
            E.pushProp = 0, E.pushFace = forma::kNone, E.pushDist = 0;
        }
        break;
    }
    case EditTool::Draw: {
        if (E.drawing && !E.drawOnHash.empty()) {   // (the shape drawn on, made again: on, by its new self)
            for (const auto& [id, pr] : session.props)
                if (pr.hash == E.drawOnHash && pr.owner == session.myId) E.drawOn = id;
            E.drawOnHash.clear();
        }
        E.snap = snap::find(scene(), query(E.drawing, E.drawFrom, E.drawOn));
        E.aim = E.snap.at;
        const uint32_t on = E.snap.on;
        if (E.drawing) say(units.format(double(length(E.aim - E.drawFrom))), (E.aim + E.drawFrom) * 0.5f);
        say(snap::label(E.snap.kind), E.aim, snapColour(E.snap.kind));
        if (!P.press) break;
        if (!E.drawing) {   // the chain starts: on the shape it snapped to, else in the air
            E.drawing = true, E.drawFrom = E.aim, E.drawOn = on;
            break;
        }
        if (length(E.aim - E.drawFrom) < 5e-4f || (P.vr && length(P.tip - E.drawFrom) < 0.004f)) {   // (the last point again: the chain stops)
            E.drawing = false;
            break;
        }
        // the line: into the shape it is drawn on (its own coordinates), else into the lines in the air
        auto it = E.drawOn ? session.props.find(E.drawOn) : session.props.end();
        EditorState::Shape* s = it != session.props.end() ? editable(E.drawOn, it->second) : nullptr;
        if (s) {
            const mat4 inv = formaCi() * inverseMat(transformMat(it->second.xf));
            auto local = [&](vec3 w) {
                const vec3 q = inv.transformPoint(w);
                return forma::Vec3(q.x, q.y, q.z);
            };
            forma::Mesh m = s->mesh;
            const int faces = m.aliveFaceCount();
            m.drawLine(settle(m, local(E.drawFrom)), settle(m, local(E.aim)));
            m.removeDegenerateFaces();
            const bool closed = m.aliveFaceCount() > faces;
            const size_t steps = E.undo.size();
            editReplace({{E.drawOn, std::move(m)}}, "drawn");
            if (E.undo.size() > steps && !E.undo.back().added.empty()) E.drawOnHash = E.undo.back().added[0].hash;
            E.drawOn = 0;
            E.drawFrom = E.aim;
            if (closed) E.drawing = false;   // (a face made: the chain is done)
        } else {
            if (E.sketch.aliveVertexCount() == 0) E.sketchOrigin = E.drawFrom;
            const int faces = E.sketch.aliveFaceCount();
            E.sketch.drawLine(toF(E.drawFrom), toF(E.aim));
            E.drawFrom = E.aim;
            if (E.sketch.aliveFaceCount() > faces) sketchToShape("drawn"), E.drawing = false;   // a face in the air: a shape of its own, there
        }
        break;
    }
    case EditTool::Circle:
    case EditTool::Polygon:
    case EditTool::Rectangle: {
        const bool round = tool != EditTool::Rectangle;
        snap::Query q = query(E.boxing, E.boxFrom, E.boxOn);
        snap::Query free = q;
        free.drawing = false;   // (its sides keep to the steps, not its diagonal)
        E.snap = snap::find(scene(), free);
        E.aim = E.snap.at;
        if (!E.boxing) {
            say(snap::label(E.snap.kind), E.aim, snapColour(E.snap.kind));
            if (!P.press) break;
            E.boxing = true, E.boxFrom = E.aim, E.boxOn = E.snap.on;
            E.boxNormal = q.surface && E.snap.on == q.surfaceOn && std::fabs(dot(E.aim - q.surfaceAt, q.surfaceN)) < 2e-3f ? q.surfaceN : vec3();
            if (length(E.boxNormal) < 0.5f) E.boxOn = 0;
            E.rect = {}, E.round = {};
            break;
        }
        std::vector<vec3> c;
        if (round) {
            E.round = snap::round(q, E.snap, E.boxNormal, tool == EditTool::Circle ? 32 : settings.editSides);
            if (E.round.ok()) c = E.round.c;
        } else {
            E.rect = snap::rectangle(q, E.snap, E.boxNormal);
            if (E.rect.ok()) c.assign(E.rect.c, E.rect.c + 4);
        }
        if (c.empty()) {
            if (P.press) E.boxing = false;   // (its first corner again: given up)
            break;
        }
        const std::string snapped = snap::isPoint(E.snap.kind) || E.snap.kind == snap::Kind::OnEdge ? snap::label(E.snap.kind) : "";
        if (round) {
            E.aim = c[0];
            say("R " + units.format(double(E.round.radius)) + (tool == EditTool::Circle ? ", D " + units.format(2.0 * double(E.round.radius)) : ", " + std::to_string(c.size()) + " sides, " + units.format(double(length(c[1] - c[0])))), E.boxFrom);
            say(snapped, c[0], snapColour(E.snap.kind));
        } else {
            E.aim = c[2];
            say(units.format(double(E.rect.w)), (c[0] + c[1]) * 0.5f);
            say(units.format(double(E.rect.h)), (c[1] + c[2]) * 0.5f);
            say(E.rect.square ? "Square" : snapped, c[2], snapColour(E.snap.kind));
        }
        if (!P.press) break;
        E.boxing = false;
        auto it = E.boxOn ? session.props.find(E.boxOn) : session.props.end();
        auto outline = [&](forma::Mesh& m, const std::vector<forma::Vec3>& pts) { m.drawPolyline(pts, true, tool == EditTool::Circle ? m.newCurveId() : forma::kNone); };
        std::vector<forma::Vec3> pts;
        if (EditorState::Shape* s = it != session.props.end() ? editable(E.boxOn, it->second) : nullptr) {   // cut into the face
            const mat4 inv = formaCi() * inverseMat(transformMat(it->second.xf));
            forma::Mesh m = s->mesh;
            for (const vec3& at : c) {
                const vec3 p = inv.transformPoint(at);
                pts.push_back(settle(m, forma::Vec3(p.x, p.y, p.z)));
            }
            outline(m, pts);
            m.removeDegenerateFaces();
            editReplace({{E.boxOn, std::move(m)}}, "drawn");
        } else {   // a face in the air: a shape of its own
            forma::Mesh m;
            for (const vec3& at : c) pts.push_back(toF(at - c[0]));
            outline(m, pts);
            Transform xf;
            xf.pos = {c[0].x, c[0].y, c[0].z};
            editPut(m, xf, "drawn");
        }
        break;
    }
    case EditTool::Erase: {
        // the drawn edge nearest the pointer, not one hidden by what is looked at
        const Hit h = P.vr ? Hit() : pointAt(P.o, P.d, 12);
        float best = 1;
        auto consider = [&](vec3 a, vec3 b, uint32_t id, forma::Id e) {
            const vec3 ab = b - a;
            const float len = length(ab);
            if (len < 1e-5f) return;
            float t = 0, d;
            if (P.vr) {
                t = std::clamp(dot(P.tip - a, ab) / (len * len), 0.0f, 1.0f);
                d = length(a + ab * t - P.tip) / ERASE_VR;
            } else {
                if (!snap::alongLine(P.o, P.d, a, ab * (1 / len), t)) return;
                const vec3 at = a + ab * std::clamp(t / len, 0.0f, 1.0f);
                const float far = dot(at - P.o, P.d);
                if (far < 0.05f || far > 12 || (h.id && far > h.t + 0.03f)) return;
                d = length(P.o + P.d * far - at) / (far * ERASE_ANGLE);
            }
            if (d < best) best = d, E.eraseAt = {id, e};
        };
        for (const auto& [id, pr] : session.props) {
            EditorState::Shape* s = editable(id, pr);
            if (!s) continue;
            const mat4 xf = transformMat(pr.xf);
            for (size_t k = 0; k + 1 < s->edges.size(); k += 2) consider(xf.transformPoint(s->edges[k]), xf.transformPoint(s->edges[k + 1]), id, s->edgeIds[k / 2]);
        }
        for (forma::Id e = 0; e < forma::Id(E.sketch.edges.size()); ++e)
            if (const forma::Edge& ed = E.sketch.edges[size_t(e)]; ed.alive && ed.v[0] >= 0 && ed.v[1] >= 0)
                consider(toS(E.sketch.vertices[size_t(ed.v[0])].p), toS(E.sketch.vertices[size_t(ed.v[1])].p), 0, e);
        if (P.press) E.erasing.clear();
        if (P.down && E.eraseAt.second != forma::kNone) E.erasing.insert(E.eraseAt);
        if (!P.release || E.erasing.empty()) break;
        // let go: each out of its shape (two flat faces it was between: one again; else its faces go with it)
        std::map<uint32_t, forma::Mesh> made;
        for (const auto& [id, e] : E.erasing) {
            if (id == 0) {
                if (size_t(e) < E.sketch.edges.size() && E.sketch.edges[size_t(e)].alive) E.sketch.eraseEdge(e, true);
                continue;
            }
            auto it = session.props.find(id);
            EditorState::Shape* s = it == session.props.end() ? nullptr : editable(id, it->second);
            if (!s) continue;
            forma::Mesh& m = made.try_emplace(id, s->mesh).first->second;
            if (size_t(e) < m.edges.size() && m.edges[size_t(e)].alive) m.eraseEdge(e, true);
        }
        E.erasing.clear(), E.eraseAt = {0, forma::kNone};
        E.sketch.removeOrphanVertices();
        std::vector<std::pair<uint32_t, forma::Mesh>> list;
        for (auto& [id, m] : made) m.removeDegenerateFaces(), m.removeOrphanVertices(), list.push_back({id, std::move(m)});
        if (!list.empty()) editReplace(list, "rubbed out");
        break;
    }
    default: break;
    }
}

// ---- edits: new props from shapes, the old taken away; a step to undo ----
// (made: each prop replaced by its new shape, in its own frame; an empty shape: the prop only taken away)
void App::editReplace(const std::vector<std::pair<uint32_t, forma::Mesh>>& made, const std::string& what) {
    EditorState& E = *ed_;
    EditorState::Step step;
    std::vector<std::pair<std::vector<uint8_t>, Transform>> up;
    std::set<uint32_t> gone;
    for (const auto& [id, mesh] : made) {
        auto it = session.props.find(id);
        if (it == session.props.end()) continue;
        if (!gone.count(id)) {
            EditorState::Placed was;
            if (!assets::get(it->second.hash, was.bytes)) {
                status = "can't edit that: its model isn't here";
                return;
            }
            was.xf = it->second.xf, was.hash = it->second.hash;
            step.removed.push_back(std::move(was));
            gone.insert(id);
        }
        if (mesh.aliveFaceCount() == 0) continue;
        std::vector<uint8_t> bytes = meshProp(mesh, "Shape", SURFACE);
        up.push_back({std::move(bytes), it->second.xf});
    }
    // each checked here first (the host checks again): none too big, or nothing is done
    for (const auto& [bytes, xf] : up) {
        Model m;
        std::string err;
        if (bytes.empty() || !loadModel(bytes, m, err, {}, true)) return void(status = "the " + what + " shape can't be made: " + err);
        if (const std::string why = checkProp(session.policy, m.stats, xf.scale); !why.empty()) return void(status = "can't put that up: " + why);
    }
    for (uint32_t id : gone) session.removeProp(id);
    E.sel.erase(std::remove_if(E.sel.begin(), E.sel.end(), [&](uint32_t id) { return gone.count(id) > 0; }), E.sel.end());
    for (auto& [bytes, xf] : up) {
        EditorState::Placed p;
        p.hash = sha256Hex(bytes), p.xf = xf, p.bytes = bytes;
        session.placeProp(bytes, xf);
        E.pending.insert(p.hash), E.selectWhenBack.insert(p.hash);
        step.added.push_back(std::move(p));
    }
    E.pendingSince = now;
    E.undo.push_back(std::move(step));
    if (E.undo.size() > MAX_STEPS) E.undo.erase(E.undo.begin());
    E.redo.clear();
    status = "the editor: " + what;
}

void App::editPut(const forma::Mesh& mesh, const Transform& xf, const std::string& what) {
    EditorState& E = *ed_;
    std::vector<uint8_t> bytes = meshProp(mesh, "Shape", SURFACE);
    Model m;
    std::string err;
    if (bytes.empty() || !loadModel(bytes, m, err, {}, true)) return void(status = "the " + what + " shape can't be made: " + err);
    if (const std::string why = checkProp(session.policy, m.stats, xf.scale); !why.empty()) return void(status = "can't put that up: " + why);
    EditorState::Step step;
    EditorState::Placed p;
    p.hash = sha256Hex(bytes), p.xf = xf, p.bytes = bytes;
    session.placeProp(bytes, xf);
    E.pending.insert(p.hash), E.selectWhenBack.insert(p.hash), E.pendingSince = now;
    step.added.push_back(std::move(p));
    E.undo.push_back(std::move(step));
    if (E.undo.size() > MAX_STEPS) E.undo.erase(E.undo.begin());
    E.redo.clear();
    status = "the editor: " + what;
}

// the selected shapes, each in the first one's frame (the first: as it is); false (and why, in status) if any can't be had
bool App::editShapesInFirst(std::vector<forma::Mesh>& out) {
    EditorState& E = *ed_;
    out.clear();
    auto first = session.props.find(E.sel.empty() ? 0 : E.sel[0]);
    if (first == session.props.end()) return false;
    const mat4 inv = inverseMat(transformMat(first->second.xf));
    for (uint32_t id : E.sel) {
        auto it = session.props.find(id);
        auto sh = it == session.props.end() ? E.shapes.end() : E.shapes.find(it->second.hash);
        if (sh == E.shapes.end() || !sh->second->ok) return status = "a selected shape isn't here yet", false;
        forma::Mesh m = sh->second->mesh;
        if (id != E.sel[0]) moveMesh(m, formaCi() * inv * transformMat(it->second.xf) * formaC());
        out.push_back(std::move(m));
    }
    return true;
}

void App::editUnion() {
    if (!ed_ || ed_->sel.size() < 2 || !ed_->pending.empty()) return;
    std::vector<forma::Mesh> ms;
    if (!editShapesInFirst(ms)) return;
    forma::Mesh acc = ms[0];
    for (size_t i = 1; i < ms.size(); ++i) {
        forma::Mesh out;
        std::string err;
        if (forma::isSolid(acc) && forma::isSolid(ms[i]) && forma::booleanMeshes(acc, ms[i], forma::BoolOp::Union, out, &err)) acc = std::move(out);
        else {   // (not both closed solids: put together as they are, one shape all the same)
            forma::appendMesh(acc, ms[i], forma::Mat4(), nullptr, nullptr, true);
        }
    }
    std::vector<std::pair<uint32_t, forma::Mesh>> made;
    made.push_back({ed_->sel[0], std::move(acc)});
    for (size_t i = 1; i < ed_->sel.size(); ++i) made.push_back({ed_->sel[i], forma::Mesh()});
    editReplace(made, "united");
}

void App::editSplit() {
    if (!ed_ || ed_->sel.size() != 2 || !ed_->pending.empty()) {
        if (ed_ && ed_->sel.size() != 2) status = "Split takes two selected shapes.";
        return;
    }
    std::vector<forma::Mesh> ms;
    if (!editShapesInFirst(ms)) return;
    forma::Mesh aOnly, both, bOnly;
    std::string err;
    if (!forma::isSolid(ms[0]) || !forma::isSolid(ms[1])) return void(status = "Split needs two closed solids.");
    if (!forma::splitMeshes(ms[0], ms[1], aOnly, both, bOnly, &err)) return void(status = "can't split them: " + err);
    // three shapes, where the first was: A without B, what they share, B without A
    EditorState& E = *ed_;
    auto first = session.props.find(E.sel[0]);
    if (first == session.props.end()) return;
    const Transform xf = first->second.xf;
    std::vector<std::pair<uint32_t, forma::Mesh>> made = {{E.sel[0], std::move(aOnly)}, {E.sel[1], forma::Mesh()}};
    editReplace(made, "split");
    if (both.aliveFaceCount() > 0 || bOnly.aliveFaceCount() > 0) {   // (the other two: up as parts of the same step)
        EditorState::Step last = std::move(E.undo.back());
        E.undo.pop_back();
        for (forma::Mesh* m : {&both, &bOnly}) {
            if (m->aliveFaceCount() == 0) continue;
            editPut(*m, xf, "split");
            if (!E.undo.empty() && !E.undo.back().added.empty() && E.undo.back().removed.empty()) {
                last.added.push_back(E.undo.back().added[0]);
                E.undo.pop_back();
            }
        }
        E.undo.push_back(std::move(last));
    }
}

void App::editUndo() {
    if (!ed_ || ed_->undo.empty() || !ed_->pending.empty()) return;
    EditorState& E = *ed_;
    EditorState::Step s = std::move(E.undo.back());
    E.undo.pop_back();
    // what it put up: taken away again (ours, by its model, the nearest to where it went); what it took: back
    auto takeAway = [&](const std::vector<EditorState::Placed>& ps) {
        std::set<uint32_t> taken;
        for (const EditorState::Placed& p : ps) {
            uint32_t best = 0;
            float bd = 1e9f;
            for (const auto& [id, pr] : session.props)
                if (pr.hash == p.hash && (pr.owner == session.myId || host) && !taken.count(id) && length(v(pr.xf.pos) - v(p.xf.pos)) < bd)
                    bd = length(v(pr.xf.pos) - v(p.xf.pos)), best = id;
            if (best) session.removeProp(best), taken.insert(best);
        }
        E.sel.erase(std::remove_if(E.sel.begin(), E.sel.end(), [&](uint32_t id) { return taken.count(id) > 0; }), E.sel.end());
    };
    auto putBack = [&](const std::vector<EditorState::Placed>& ps) {
        for (const EditorState::Placed& p : ps) session.placeProp(p.bytes, p.xf), E.pending.insert(p.hash), E.selectWhenBack.insert(p.hash);
        E.pendingSince = now;
    };
    takeAway(s.added), putBack(s.removed);
    E.redo.push_back(std::move(s));
    status = "the editor: undone";
}

void App::editRedo() {
    if (!ed_ || ed_->redo.empty() || !ed_->pending.empty()) return;
    EditorState& E = *ed_;
    EditorState::Step s = std::move(E.redo.back());
    E.redo.pop_back();
    std::swap(s.added, s.removed);   // (done again: undone the other way round)
    E.undo.push_back(s);
    editUndo();
    // (editUndo moved it to redo, swapped: put it back as it was, on undo)
    EditorState::Step back = std::move(E.redo.back());
    E.redo.pop_back();
    std::swap(back.added, back.removed);
    E.undo.push_back(std::move(back));
    status = "the editor: done again";
}

void App::editSave() {
    if (!ed_) return;
    EditorState& E = *ed_;
    // the selected shapes (none selected: every one we may edit here), as one, in the first one's frame
    std::vector<uint32_t> keep = E.sel;
    if (E.sel.empty()) {
        for (const auto& [id, pr] : session.props) {
            if (pr.owner != session.myId && !host) continue;
            const vec3 p = v(pr.xf.pos), feet = v(feet_);
            auto sh = E.shapes.find(pr.hash);
            if (sh != E.shapes.end() && sh->second->ok && std::fabs(p.x - feet.x) <= EDIT_REACH && std::fabs(p.z - feet.z) <= EDIT_REACH) E.sel.push_back(id);
        }
    }
    std::vector<forma::Mesh> ms;
    const bool ok = !E.sel.empty() && editShapesInFirst(ms);
    const float scale = ok ? session.props.at(E.sel[0]).xf.scale : 1;
    E.sel = keep;
    if (!ok) return void(status = status.empty() ? "Nothing here to save." : status);
    forma::Mesh all;
    for (const forma::Mesh& m : ms) forma::appendMesh(all, m, forma::Mat4(), nullptr, nullptr, true);
    if (std::fabs(scale - 1) > 1e-4f) moveMesh(all, mat4::scale(scale));   // (as big as it is seen)
    // into the player's props (a .prop: Place > Models has it, and any world), its .forma beside it
    const std::string dir = library::folder(LibKind::Prop);
    std::string base;
    std::error_code ec;
    for (int n = 1;; ++n) {
        base = dir + "/Creation " + std::to_string(n);
        if (!fs::exists(base + ".prop", ec) && !fs::exists(base + ".forma", ec)) break;
    }
    const std::vector<uint8_t> prop = meshProp(all, fs::path(base).filename().string(), SURFACE);
    const std::string body = formaBodyJson(all, SURFACE);
    if (prop.empty() || !writeFileBytes(base + ".prop", prop) || !writeFileBytes(base + ".forma", std::vector<uint8_t>(body.begin(), body.end())))
        return void(status = "can't save in " + dir);
    modelHistory.use(base + ".prop", wallClock());
    modelHistory.save(historyFile());
    status = "saved as " + fs::path(base).filename().string() + " (.prop and .forma, in your props): Place > Models has it";
}

// ---- drawn: what may be edited (its edges, faint), what is selected (lit), the tool's handles and lines ----
bool App::editorPoints() const { return editorOn && ed_ && ed_->tool != EditTool::None && inVr() && !held_[1]; }

void App::editorFinger(vec3& tip, vec3& dir) {
    const Pose p = localPose();
    const mat4 hand = transformMat({p.handPos[1], p.handRot[1], 1});
    dir = qrot(p.handRot[1], {0, 0, -1});
    if (!fingerKnown_) return void(tip = v(p.handPos[1]) + dir * 0.05f);
    tip = hand.transformPoint(fingerAt_);
    if (!vr_->hands[1].fingersTracked) dir = normalize(hand.transformPoint(fingerAt_ + fingerDir_) - tip);   // (a tracked finger bends as it pinches: the hand's way)
}

void App::drawEditor() {
    if (!editorOn || !ed_ || cameraPass_) return;
    EditorState& E = *ed_;
    const vec3 eye = v(localPose().headPos), feet = v(feet_);
    std::vector<vec3> faint, lit, litFaces;
    for (const auto& [id, pr] : session.props) {
        auto sh = E.shapes.find(pr.hash);
        if (sh == E.shapes.end() || !sh->second->ok || (pr.owner != session.myId && !host)) continue;
        const vec3 p = v(pr.xf.pos);
        if (std::fabs(p.x - feet.x) > EDIT_REACH || std::fabs(p.z - feet.z) > EDIT_REACH) continue;
        const EditorState::Shape& s = *sh->second;
        const mat4 xf = transformMat(pr.xf);
        const bool chosen = std::find(E.sel.begin(), E.sel.end(), id) != E.sel.end();
        std::vector<vec3> ls;
        for (const vec3& a : s.edges) ls.push_back(xf.transformPoint(a));
        lineQuads(ls, eye, chosen ? 0.004f : 0.0025f, chosen ? lit : faint);
        if (chosen)
            for (const pick::Tri& t : s.tris)
                litFaces.insert(litFaces.end(), {xf.transformPoint({t.a[0], t.a[1], t.a[2]}), xf.transformPoint({t.b[0], t.b[1], t.b[2]}),
                                                 xf.transformPoint({t.c[0], t.c[1], t.c[2]})});
    }
    const float faintC[4] = {1, 1, 1, 0.3f}, litC[4] = {0.25f, 0.55f, 1, 0.95f}, faceC[4] = {0.25f, 0.5f, 1, 0.18f};
    renderer_.overlay(litFaces, faceC);
    renderer_.overlay(faint, faintC);
    renderer_.overlay(lit, litC);
    // VR: the beam out of the index finger, a point at its end (what draws)
    if (inVr() && E.tool != EditTool::None) {
        vec3 o, d;
        editorFinger(o, d);
        const vec3 z = d;
        vec3 x = cross(std::fabs(z.y) > 0.9f ? vec3(1, 0, 0) : vec3(0, 1, 0), z);
        x = normalize(x);
        const vec3 y = cross(z, x), mid = o + d * (FINGER_BEAM / 2);
        mat4 m;
        m.m[0] = x.x, m.m[1] = x.y, m.m[2] = x.z, m.m[4] = y.x, m.m[5] = y.y, m.m[6] = y.z, m.m[8] = z.x, m.m[9] = z.y, m.m[10] = z.z;
        m.m[12] = mid.x, m.m[13] = mid.y, m.m[14] = mid.z;
        const float c[4] = {0.25f, 0.55f, 1, 1}, tipC[4] = {0.75f, 0.9f, 1, 1};
        renderer_.box(m * mat4::scale(vec3(0.0025f, 0.0025f, FINGER_BEAM)), c, 0.9f);
        renderer_.box(mat4::translate(o + d * FINGER_BEAM) * mat4::scale(0.007f), tipC, 0.9f);
    }
    // Scale: the selection's box, its corners as handles
    if (E.tool == EditTool::Scale && !E.sel.empty()) {
        auto first = session.props.find(E.sel[0]);
        if (first != session.props.end()) {
            const mat4 frame = transformMat(first->second.xf);
            vec3 lo = E.boxLo, hi = E.boxHi;
            if (E.handle >= 0) {   // (held: the box as it will be)
                const vec3 q = inverseMat(frame).transformPoint(E.handleAt);
                const int c = E.handle;
                (c & 1 ? hi.x : lo.x) = q.x, (c & 2 ? hi.y : lo.y) = q.y, (c & 4 ? hi.z : lo.z) = q.z;
            }
            std::vector<vec3> ls, q;
            auto corner = [&](int c) { return frame.transformPoint({c & 1 ? hi.x : lo.x, c & 2 ? hi.y : lo.y, c & 4 ? hi.z : lo.z}); };
            for (int c = 0; c < 8; ++c)
                for (int b = 1; b < 8; b <<= 1)
                    if (!(c & b)) ls.push_back(corner(c)), ls.push_back(corner(c | b));
            lineQuads(ls, eye, 0.003f, q);
            const float boxC[4] = {1, 0.75f, 0.2f, 0.9f};
            renderer_.overlay(q, boxC);
            for (int c = 0; c < 8; ++c) {
                const float hc[4] = {1, c == E.handle ? 1.0f : 0.75f, 0.2f, 1};
                renderer_.box(mat4::translate(corner(c)) * mat4::scale(0.03f), hc, 0.5f);
            }
        }
    }
    // Push/Pull: the face held, where it goes
    if (E.pushProp) {
        auto it = session.props.find(E.pushProp);
        auto sh = it == session.props.end() ? E.shapes.end() : E.shapes.find(it->second.hash);
        if (sh != E.shapes.end()) {
            const mat4 xf = transformMat(it->second.xf);
            std::vector<vec3> tris;
            for (size_t k = 0; k < sh->second->tris.size(); ++k) {
                if (sh->second->triFace[k] != E.pushFace) continue;
                const pick::Tri& t = sh->second->tris[k];
                for (const float* c : {t.a, t.b, t.c}) tris.push_back(xf.transformPoint({c[0], c[1], c[2]}) + E.pushNormal * E.pushDist);
            }
            const float pc[4] = {1, 0.75f, 0.2f, 0.45f};
            renderer_.overlay(tris, pc);
        }
    }
    // Draw, Rectangle: the lines in the air, the one being drawn in the colour of the axis it is on, where it would go
    // (snapped: a dot); the eraser: the edges it takes
    auto lines = [&](const std::vector<vec3>& ls, float width, const float* c) {
        std::vector<vec3> q;
        lineQuads(ls, eye, width, q);
        renderer_.overlay(q, c);
    };
    if (E.sketch.aliveVertexCount() > 0) {
        std::vector<vec3> ls;
        for (const forma::Edge& e : E.sketch.edges)
            if (e.alive && e.v[0] >= 0 && e.v[1] >= 0) ls.push_back(toS(E.sketch.vertices[size_t(e.v[0])].p)), ls.push_back(toS(E.sketch.vertices[size_t(e.v[1])].p));
        const float lc[4] = {0.1f, 0.1f, 0.12f, 0.95f};
        lines(ls, 0.003f, lc);
    }
    const bool rounds = E.tool == EditTool::Circle || E.tool == EditTool::Polygon;
    if (E.tool == EditTool::Draw || E.tool == EditTool::Rectangle || rounds || E.pushProp) {
        const snap::Kind k = E.snap.kind;
        const bool along = k == snap::Kind::AxisRed || k == snap::Kind::AxisGreen || k == snap::Kind::AxisBlue;
        float lc[4] = {0.1f, 0.1f, 0.12f, 0.95f};
        if (along) lc[0] = k == snap::Kind::AxisRed ? 0.95f : 0.1f, lc[1] = k == snap::Kind::AxisGreen ? 0.8f : 0.15f, lc[2] = k == snap::Kind::AxisBlue ? 1.0f : 0.15f;
        if (k == snap::Kind::Parallel || k == snap::Kind::Perpendicular) lc[0] = 0.9f, lc[1] = 0.2f, lc[2] = 0.9f;
        if (E.tool == EditTool::Draw && E.drawing) lines({E.drawFrom, E.aim}, along ? 0.005f : 0.003f, lc);
        if (E.tool == EditTool::Rectangle && E.boxing && E.rect.ok()) {
            const vec3* c = E.rect.c;
            const float fill[4] = {0.25f, 0.55f, 1, 0.25f};
            renderer_.overlay({c[0], c[1], c[2], c[0], c[2], c[3]}, fill);
            lines({c[0], c[1], c[1], c[2], c[2], c[3], c[3], c[0]}, 0.003f, lc);
        }
        if (rounds && E.boxing && E.round.ok()) {
            std::vector<vec3> fan, ring;
            for (size_t i = 0; i < E.round.c.size(); ++i) {
                const vec3 a = E.round.c[i], b = E.round.c[(i + 1) % E.round.c.size()];
                fan.insert(fan.end(), {E.boxFrom, a, b}), ring.push_back(a), ring.push_back(b);
            }
            const float fill[4] = {0.25f, 0.55f, 1, 0.25f};
            renderer_.overlay(fan, fill);
            lines(ring, 0.003f, lc), lines({E.boxFrom, E.round.c[0]}, 0.002f, lc);
        }
        if (E.pushProp) lines({E.pushFrom, E.pushFrom + E.pushNormal * E.pushDist}, 0.003f, lc);
        if (E.snap.guide) {   // (level with that corner: dashes to it)
            std::vector<vec3> ls;
            const vec3 to = E.snap.guideFrom - E.aim;
            const int n = std::clamp(int(length(to) / 0.03f), 1, 60);
            for (int i = 0; i < n; ++i) ls.push_back(E.aim + to * (float(i) / float(n))), ls.push_back(E.aim + to * ((float(i) + 0.5f) / float(n)));
            const float gc[4] = {0.35f, 0.9f, 0.95f, 0.9f};
            lines(ls, 0.0025f, gc);
        }
        const bool snapped = k != snap::Kind::None && k != snap::Kind::OnFace;
        const float dc[4] = {snapped ? 0.2f : 0.9f, 0.9f, 0.3f, 1};
        const float far = std::clamp(length(E.aim - eye), 0.4f, 3.0f);
        if (!E.pushProp || snapped) renderer_.box(mat4::translate(E.pushProp ? E.snap.at : E.aim) * mat4::scale((snapped ? 0.012f : 0.007f) * far), dc, 0.6f);
    }
    if (E.tool == EditTool::Erase) {
        std::vector<vec3> ls;
        auto add = [&](const std::pair<uint32_t, forma::Id>& e) {
            if (e.second == forma::kNone) return;
            if (e.first == 0) {
                if (size_t(e.second) >= E.sketch.edges.size() || !E.sketch.edges[size_t(e.second)].alive) return;
                const forma::Edge& ed = E.sketch.edges[size_t(e.second)];
                ls.push_back(toS(E.sketch.vertices[size_t(ed.v[0])].p)), ls.push_back(toS(E.sketch.vertices[size_t(ed.v[1])].p));
                return;
            }
            auto it = session.props.find(e.first);
            auto sh = it == session.props.end() ? E.shapes.end() : E.shapes.find(it->second.hash);
            if (sh == E.shapes.end()) return;
            const mat4 xf = transformMat(it->second.xf);
            for (size_t n = 0; n < sh->second->edgeIds.size(); ++n)
                if (sh->second->edgeIds[n] == e.second) ls.push_back(xf.transformPoint(sh->second->edges[n * 2])), ls.push_back(xf.transformPoint(sh->second->edges[n * 2 + 1]));
        };
        add(E.eraseAt);
        for (const auto& e : E.erasing) add(e);
        const float ec[4] = {1, 0.3f, 0.25f, 1};
        lines(ls, 0.006f, ec);
    }
    // what is written: facing the eye, as big from near as from far, over everything
    glDisable(GL_DEPTH_TEST);
    for (size_t i = 0; i < std::min(E.labels.size(), E.pictures.size()); ++i) {
        const Window* w = E.pictures[i].w.get();
        if (!w || E.pictures[i].text != E.labels[i].text) continue;
        const vec3 at = E.labels[i].at;
        const float far = std::max(0.25f, length(at - eye)), high = 0.05f * far, wide = high * w->w / w->h;
        const vec3 z = normalize(eye - at);
        vec3 x = cross({0, 1, 0}, z);
        x = length(x) < 1e-3f ? vec3(1, 0, 0) : normalize(x);
        const vec3 y = cross(z, x), c = at + y * (high * (0.9f + 1.1f * float(i > 0 && length(at - E.labels[i - 1].at) < high)));
        mat4 m;
        m(0, 0) = x.x, m(1, 0) = x.y, m(2, 0) = x.z, m(0, 1) = y.x, m(1, 1) = y.y, m(2, 1) = y.z;
        m(0, 2) = z.x, m(1, 2) = z.y, m(2, 2) = z.z, m(0, 3) = c.x, m(1, 3) = c.y, m(2, 3) = c.z;
        renderer_.panel(w->texture(), m * mat4::scale(vec3(wide, high, 1)), 1, {wide, high, high * 0.3f, 15});
    }
    glEnable(GL_DEPTH_TEST);
}

void App::drawEditLabels() {
    if (!editorOn || !ed_) return;
    EditorState& E = *ed_;
    if (E.pictures.size() < E.labels.size()) E.pictures.resize(E.labels.size());
    int sw = 1280, sh = 760;
    glfwGetWindowSize(win_, &sw, &sh);
    for (size_t i = 0; i < E.labels.size(); ++i) {
        const EditorState::Label& l = E.labels[i];
        EditorState::LabelPicture& p = E.pictures[i];
        if (p.w && p.text == l.text && p.colour.r == l.colour.r && p.colour.g == l.colour.g && p.colour.b == l.colour.b) continue;
        if (!p.w) p.w = std::make_unique<Window>("editlabel#" + std::to_string(i), "", 100, 30);
        p.text = l.text, p.colour = l.colour;
        p.w->w = std::round(painter_.font().width(l.text) + 20), p.w->h = std::round(painter_.lineH() + 8);
        p.w->bind();
        painter_.begin(int(p.w->w), int(p.w->h));
        painter_.rect(0, 0, p.w->w, p.w->h, {0.07f, 0.08f, 0.10f, 1});
        painter_.text(10, 4, l.text, l.colour);
        painter_.end();
        p.w->unbind(sw, sh);
    }
}

} // namespace spatia
