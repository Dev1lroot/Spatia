// Makes assets/worlds/test/ (the test world's .forma files) with Forma's own kernel and file writer, so they are
// exactly what Forma would save: a floor, a room with a doorway, a door (func_door "door") that slides aside when the
// button beside it (func_button "button", targeting "door") is pressed, a lift (func_actor "lift") going up and down
// by itself, a light; and a pillar (pillar.forma) for world.json to place.
//
// Built against Forma's build (Qt), not part of Spatia's:
//   g++ -std=c++20 -fPIC -I../Forma/src -I../Animus/src $(pkg-config --cflags Qt6Core Qt6Gui) tools/make_test_world.cpp \
//       -L../Forma/build -L../Forma/build/animus -lforma_io -lanimus $(pkg-config --libs Qt6Core Qt6Gui) \
//       -Wl,-rpath,../Forma/build:../Forma/build/animus -o /tmp/mtw
//   /tmp/mtw assets/worlds/test assets/props/buttonbox
// (the second: the button box, a .prop's model: press its red button and its flag goes up)
#include "core/Document.h"
#include "core/Primitives.h"
#include "io/NativeFormat.h"
#include <QJsonObject>
#include <cstdio>
#include <string>

using namespace forma;

static Mesh box(double w, double d, double h, Id material) {
    PrimitiveParams p;
    p.kind = PrimitiveKind::Box;
    p.width = w, p.depth = d, p.height = h;
    Mesh m;
    buildPrimitive(p, m);
    for (Face& f : m.faces) f.front.material = material;
    return m;
}

// a component placed at `at` (its box stands on z = 0 there); with states (name, how far its vertices move) it is an entity
static Id place(ModelState& st, const std::string& name, Mesh mesh, const Vec3& at, const char* cls = nullptr, const std::string& target = {},
                std::vector<std::pair<std::string, Vec3>> states = {}, const std::string& targetname = {}) {
    ComponentDef def;
    def.name = name;
    def.uid = "test-" + name + "-" + std::to_string(st.defs.size());
    def.mesh = std::move(mesh);
    for (const auto& [sn, moved] : states) {
        AnimState s;
        s.name = sn;
        for (Id v = 0; v < Id(def.mesh.vertices.size()); ++v)
            if (def.mesh.vertices[v].alive) s.verts.push_back(v), s.pos.push_back(def.mesh.vertices[v].p + moved);
        def.states.push_back(s);
    }
    st.defs.push_back(std::move(def));
    Instance in;
    in.def = Id(st.defs.size()) - 1;
    in.xf = Mat4::translation(at);
    if (cls) {
        in.entity.classname = cls;
        in.entity.targetname = targetname.empty() ? name : targetname;
        if (!target.empty()) in.entity.targets.push_back({target, 0});
    }
    st.instances.push_back(in);
    return Id(st.instances.size()) - 1;
}

int main(int argc, char** argv) {
    if (argc < 2) return std::fprintf(stderr, "make_test_world <folder>\n"), 2;
    const std::string dir = argv[1];
    Document doc;
    ModelState& st = doc.state;
    auto material = [&](const char* name, int r, int g, int b) {
        Material m;
        m.name = name;
        m.color = Color::rgb8(r, g, b);
        st.materials.push_back(m);
        return Id(st.materials.size()) - 1;
    };
    const Id floor = material("Floor", 120, 126, 132), wall = material("Wall", 222, 210, 186), wood = material("Door", 150, 96, 52),
             red = material("Button", 220, 40, 40), blue = material("Lift", 60, 130, 220);
    place(st, "floor", box(24, 24, 0.2, floor), Vec3(0, 0, -0.2));
    // a room 8 x 8, 3 m high, its doorway (1.2 m wide) in the wall towards -Y (towards where you start)
    place(st, "wall_back", box(8, 0.2, 3, wall), Vec3(0, 8, 0));
    place(st, "wall_left", box(0.2, 8, 3, wall), Vec3(-4, 4, 0));
    place(st, "wall_right", box(0.2, 8, 3, wall), Vec3(4, 4, 0));
    place(st, "wall_front_l", box(3.4, 0.2, 3, wall), Vec3(-2.3, 0, 0));
    place(st, "wall_front_r", box(3.4, 0.2, 3, wall), Vec3(2.3, 0, 0));
    place(st, "wall_front_top", box(1.2, 0.2, 0.8, wall), Vec3(0, 0, 2.2));
    // the door before the doorway: "closed", then "open" (slid 1.35 m aside, along the wall); the button on the
    // doorway's other side opens it
    place(st, "door", box(1.3, 0.08, 2.25, wood), Vec3(0, -0.15, 0), "func_door", {}, {{"closed", Vec3()}, {"open", Vec3(1.35, 0, 0)}});
    place(st, "button", box(0.18, 0.08, 0.18, red), Vec3(-1.0, -0.14, 1.1), "func_button", "door", {{"out", Vec3()}, {"in", Vec3(0, 0.05, 0)}});
    // inside: a lift going up and down by itself
    place(st, "lift", box(1.6, 1.6, 0.2, blue), Vec3(0, 5, 0), "func_actor", {}, {{"low", Vec3()}, {"high", Vec3(0, 0, 1.5)}});
    SceneObject light;
    light.kind = SceneObject::PointLight;
    light.name = "lamp";
    light.pos = Vec3(0, 4, 2.7);
    light.intensity = 4;
    light.range = 10;
    doc.addObject(light);
    QString err;
    if (!saveNative(doc, QString::fromStdString(dir + "/world.forma"), QJsonObject(), &err)) return std::fprintf(stderr, "%s\n", qPrintable(err)), 1;
    // a pillar, for world.json to place (twice)
    Document p;
    p.state.materials.push_back(st.materials[size_t(wall)]);
    PrimitiveParams cp;
    cp.kind = PrimitiveKind::Cylinder;
    cp.radius = 0.3, cp.height = 3, cp.segments = 20;
    ComponentDef def;
    def.name = "pillar";
    def.uid = "test-pillar";
    buildPrimitive(cp, p.state.mesh);
    for (Face& f : p.state.mesh.faces) f.front.material = 0;
    if (!saveNative(p, QString::fromStdString(dir + "/meshes/pillar.forma"), QJsonObject(), &err)) return std::fprintf(stderr, "%s\n", qPrintable(err)), 1;
    std::printf("wrote %s/world.forma and meshes/pillar.forma\n", dir.c_str());
    if (argc > 2) {   // the button box: a box, a button on it (func_button "button", targeting "flag"), a flag (func_door "flag")
        const std::string pdir = argv[2];
        Document b;
        ModelState& bs = b.state;
        auto mat = [&](const char* name, int r, int g, int bl) {
            Material m;
            m.name = name;
            m.color = Color::rgb8(r, g, bl);
            bs.materials.push_back(m);
            return Id(bs.materials.size()) - 1;
        };
        const Id body = mat("Box", 70, 90, 120), knob = mat("Button", 220, 40, 40), cloth = mat("Flag", 250, 200, 40);
        place(bs, "box", box(0.4, 0.4, 0.25, body), Vec3(0, 0, 0));
        place(bs, "button", box(0.12, 0.12, 0.04, knob), Vec3(-0.08, 0, 0.25), "func_button", "flag", {{"out", Vec3()}, {"in", Vec3(0, 0, -0.025)}});
        // the flag: its pole and its pennant, two entities named alike ("flag"), so the button's trigger moves both
        const std::vector<std::pair<std::string, Vec3>> updown = {{"down", Vec3()}, {"up", Vec3(0, 0, 0.32)}};
        // (down: inside the box, out of sight; up: 32 cm out of its top)
        place(bs, "pole", box(0.025, 0.025, 0.24, cloth), Vec3(0.02, 0.1, 0.0), "func_door", {}, updown, "flag");
        place(bs, "pennant", box(0.16, 0.01, 0.1, cloth), Vec3(0.11, 0.1, 0.13), "func_door", {}, updown, "flag");
        if (!saveNative(b, QString::fromStdString(pdir + "/buttonbox.forma"), QJsonObject(), &err)) return std::fprintf(stderr, "%s\n", qPrintable(err)), 1;
        std::printf("wrote %s/buttonbox.forma\n", pdir.c_str());
    }
    return 0;
}
