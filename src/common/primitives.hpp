#pragma once
// The quick ring's Place > Primitives: Forma's own (core/Primitives.h: a box, spheres, a cylinder, a spike, a torus,
// the Platonic solids) built at a size to hold in the hand, each made a .prop whose model is a .forma body (plain
// JSON, Z up, metres), so its faces stay Forma's n-gons for the editor (union, split, push/pull) to work on.
// Any Forma mesh is made a prop the same way (meshProp): what the editor makes goes up as one.
#include <cstdint>
#include <string>
#include <vector>

#include "core/Animus.h"
namespace animus {
class Mesh;   // (core/Mesh.h)
}

namespace spatia {

int primitiveCount();
const char* primitiveId(int i);      // "box", "sphere" ... (a file's name: lower case, no spaces)
const char* primitiveLabel(int i);   // "Box", "Sphere" ... (as the ring shows it)
// primitive i, standing on the ground (z = 0), about the Z axis, Forma's coordinates; false: no such primitive
bool primitiveMesh(int i, forma::Mesh& out);
// a Forma mesh as a .forma body (the plain JSON a .forma holds: "format": "Forma", one material of colour rgb)
std::string formaBodyJson(const forma::Mesh& m, const float rgb[3]);
// a Forma mesh made a .prop (prop.json, model.forma); empty if the mesh has no faces
std::vector<uint8_t> meshProp(const forma::Mesh& m, const std::string& name, const float rgb[3]);
std::vector<uint8_t> primitiveProp(int i);

} // namespace spatia
