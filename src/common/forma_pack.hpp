#pragma once
// A .forma as Forma saves it since format version 2: a zip, the model whole in it (Forma/src/io/NativeFormat.h):
//   model.json        the model: as the plain-JSON .forma, but each texture names its file ({"file": "textures/...png",
//                     "mime", "width", "height"} instead of "data"), each custom shader its own ("shaderFile"), and
//                     the baked shadows their maps ("bake": {"pages": ["lightmaps/0.png", ...], ...})
//   textures/ shaders/ lightmaps/   those files
// A .scena (FORMATS.md, the ecosystem's root; what Forma saves now): a zip of scene.json, body.forma (the body),
// skeleton.spina (bones), materials/*.materia (each a zip: material.json and its files), lightmaps/; put back
// together here as the same one JSON. A .forma body alone is binary (version 4: Animus' core/BodyFile.h) or plain JSON
// (version 3): the shape, no materials.
// The plain JSON (version 1) is still read as it was. Spatia's readers read the JSON: a zipped one is unwrapped into
// it, its files written back into it (base64 data, shader text), so every reader of .forma takes both.
#include <nlohmann/json_fwd.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace spatia {

// a Forma model by its name: .scena (a scene), .forma (a body, or an older whole model), .gsketch (Forma's old name)
bool isFormaName(const std::string& path);
bool isFormaBody(const std::vector<uint8_t>& bytes);   // (a .forma of version 4: binary)
bool isFormaPack(const std::vector<uint8_t>& bytes);   // (a zip with scene.json or model.json and no package's manifest)
// the .forma's JSON: as it is, or unwrapped from its zip (limits: a model's own: 512 MB at most all told)
// (parsed: null when it isn't JSON)
bool formaRoot(const std::vector<uint8_t>& bytes, nlohmann::json& root, std::string& error);
bool formaJson(const std::vector<uint8_t>& bytes, std::vector<uint8_t>& json, std::string& error);
// the bytes of a file written into the JSON ("data": base64; what isn't base64 skipped)
std::vector<uint8_t> fromBase64(const std::string& s);

} // namespace spatia
