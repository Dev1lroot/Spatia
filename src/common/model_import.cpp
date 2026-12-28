// Models that aren't Forma's: FBX and OBJ by ufbx, glTF and GLB by cgltf; packages (a model and what lies beside it);
// avatar.json (an avatar's menu and wiring). See model.hpp.
#include "common/forma_pack.hpp"
#include "common/model.hpp"
#include "common/archive.hpp"
#include "engine/identity.hpp"
#include <nlohmann/json.hpp>
#include <ufbx.h>
#include <cgltf.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <unordered_map>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace spatia {

const char* const VISEME_NAMES[VISEME_COUNT] = {"sil", "PP", "FF", "TH", "DD", "kk", "CH", "SS", "nn", "RR", "aa", "E", "ih", "oh", "ou"};

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string baseName(const std::string& p) {
    const size_t k = p.find_last_of("/\\");
    return k == std::string::npos ? p : p.substr(k + 1);
}
// a file named in a model, among those beside it: by its name, else by its name ignoring case
const std::vector<uint8_t>* findFile(const std::map<std::string, std::vector<uint8_t>>& files, const std::string& want) {
    if (want.empty()) return nullptr;
    const std::string b = baseName(want);
    if (auto it = files.find(b); it != files.end()) return &it->second;
    const std::string lb = lower(b);
    for (const auto& [name, data] : files)
        if (lower(baseName(name)) == lb) return &data;
    return nullptr;
}

void bounds(Model& m) {
    bool any = false;
    V3 mn{1e30f, 1e30f, 1e30f}, mx{-1e30f, -1e30f, -1e30f};
    for (const ModelBatch& b : m.batches)
        for (const ModelVertex& v : b.verts) {
            mn = {std::min(mn.x, v.pos[0]), std::min(mn.y, v.pos[1]), std::min(mn.z, v.pos[2])};
            mx = {std::max(mx.x, v.pos[0]), std::max(mx.y, v.pos[1]), std::max(mx.z, v.pos[2])};
            any = true;
        }
    if (!any) return;
    m.min = mn, m.max = mx;
    m.stats.size = {mx.x - mn.x, mx.y - mn.y, mx.z - mn.z};
    m.stats.lo = mn;
}

void countStats(Model& m) {
    size_t tris = 0;
    for (const ModelBatch& b : m.batches) tris += b.indices.size() / 3;
    m.stats.triangles = uint32_t(tris);
    m.stats.bones = uint32_t(m.bones.size());
    m.stats.textures = 0;
    for (const ModelMaterial& mt : m.materials) {
        m.stats.textures += !mt.texture.empty();
        m.stats.customShaders = m.stats.customShaders || mt.shaderOn;
    }
    bounds(m);
}

// the weights kept: the four that weigh most, summing to 1
void normaliseWeights(ModelVertex& v) {
    float s = v.weight[0] + v.weight[1] + v.weight[2] + v.weight[3];
    if (s > 1e-6f)
        for (float& w : v.weight) w /= s;
}
void addWeight(ModelVertex& v, uint16_t bone, float w) {
    int k = 0;
    for (int i = 1; i < 4; ++i)
        if (v.weight[i] < v.weight[k]) k = i;
    if (w > v.weight[k]) v.bone[k] = bone, v.weight[k] = w;
}

// ---------------------------------------------------------------- FBX, OBJ (ufbx)
void m4(const ufbx_matrix& a, float out[16]) {
    const float f[16] = {float(a.m00), float(a.m10), float(a.m20), 0, float(a.m01), float(a.m11), float(a.m21), 0,
                         float(a.m02), float(a.m12), float(a.m22), 0, float(a.m03), float(a.m13), float(a.m23), 1};
    std::copy(f, f + 16, out);
}

std::vector<uint8_t> textureBytes(const ufbx_texture* t, const std::map<std::string, std::vector<uint8_t>>& files) {
    if (!t) return {};
    if (t->content.size > 0) return std::vector<uint8_t>((const uint8_t*)t->content.data, (const uint8_t*)t->content.data + t->content.size);
    for (const ufbx_string* s : {&t->relative_filename, &t->filename, &t->absolute_filename})
        if (const auto* f = findFile(files, std::string(s->data, s->length))) return *f;
    return {};
}

bool loadUfbx(const std::vector<uint8_t>& bytes, const std::string& name, const std::map<std::string, std::vector<uint8_t>>& files,
              Model& out, std::string& error, const ModelLimits& lim) {
    ufbx_load_opts o{};
    o.target_axes = ufbx_axes_right_handed_y_up;
    o.target_unit_meters = 1.0f;
    o.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
    o.ignore_animation = true;
    o.load_external_files = false;
    o.retain_dom = false;
    o.generate_missing_normals = true;   // (an OBJ without them would be lit black)
    o.file_format = lower(name).ends_with(".obj") ? UFBX_FILE_FORMAT_OBJ : UFBX_FILE_FORMAT_FBX;
    for (const auto& [fn, data] : files)   // (an OBJ's materials)
        if (lower(fn).ends_with(".mtl")) {
            o.obj_mtl_data.data = data.data(), o.obj_mtl_data.size = data.size();
            break;
        }
    ufbx_error err;
    ufbx_scene* sc = ufbx_load_memory(bytes.data(), bytes.size(), &o, &err);
    if (!sc) return error = std::string("can't read it: ") + err.description.data, false;
    struct Free {
        ufbx_scene* s;
        ~Free() { ufbx_free_scene(s); }
    } freer{sc};

    // the bones: every node that is a bone or moves a skin, parents first
    std::set<const ufbx_node*> isBone;
    for (const ufbx_bone* b : sc->bones)
        for (const ufbx_node* n : b->instances) isBone.insert(n);
    std::unordered_map<const ufbx_node*, const ufbx_skin_cluster*> clusterOf;
    for (const ufbx_skin_deformer* sk : sc->skin_deformers)
        for (const ufbx_skin_cluster* c : sk->clusters)
            if (c->bone_node) isBone.insert(c->bone_node), clusterOf.emplace(c->bone_node, c);
    std::vector<const ufbx_node*> order;
    for (const ufbx_node* n : sc->nodes)
        if (isBone.count(n)) order.push_back(n);
    std::stable_sort(order.begin(), order.end(), [](const ufbx_node* a, const ufbx_node* b) { return a->node_depth < b->node_depth; });
    if (order.size() > lim.maxBones) return error = "too many bones (" + std::to_string(order.size()) + ")", false;
    std::unordered_map<const ufbx_node*, int> boneIx;
    for (const ufbx_node* n : order) {
        ModelBone b;
        b.name = std::string(n->name.data, n->name.length).substr(0, 64);
        for (const ufbx_node* p = n->parent; p; p = p->parent)
            if (auto it = boneIx.find(p); it != boneIx.end()) {
                b.parent = it->second;
                break;
            }
        // its rest: where it was bound to the skin; a bone that moves none, where its parent's rest puts it
        if (auto c = clusterOf.find(n); c != clusterOf.end()) m4(c->second->bind_to_world, b.rest);
        else if (b.parent >= 0) {
            const ufbx_node* pn = order[size_t(b.parent)];
            const ufbx_matrix pinv = ufbx_matrix_invert(&pn->node_to_world);
            const ufbx_matrix rel = ufbx_matrix_mul(&pinv, &n->node_to_world);
            float relf[16], pr[16];
            m4(rel, relf);
            std::copy(out.bones[size_t(b.parent)].rest, out.bones[size_t(b.parent)].rest + 16, pr);
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r) {
                    float s = 0;
                    for (int k = 0; k < 4; ++k) s += pr[k * 4 + r] * relf[c * 4 + k];
                    b.rest[c * 4 + r] = s;
                }
        } else m4(n->node_to_world, b.rest);
        b.head = {b.rest[12], b.rest[13], b.rest[14]};
        b.tail = b.head;
        boneIx[n] = int(out.bones.size());
        out.bones.push_back(b);
    }
    for (size_t i = 0; i < out.bones.size(); ++i)   // (a bone's tail: its first child's head)
        for (size_t j = i + 1; j < out.bones.size(); ++j)
            if (out.bones[j].parent == int(i)) {
                out.bones[i].tail = out.bones[j].head;
                break;
            }

    // the materials
    std::unordered_map<const ufbx_material*, int> matIx;
    for (const ufbx_material* mt : sc->materials) {
        ModelMaterial m;
        m.name = std::string(mt->name.data, mt->name.length);
        const ufbx_material_map& base = mt->pbr.base_color.has_value ? mt->pbr.base_color : mt->fbx.diffuse_color;
        if (base.has_value)
            for (int i = 0; i < 3; ++i) m.color[i] = float(std::clamp(base.value_vec4.v[i], 0.0, 1.0));
        if (mt->pbr.base_factor.has_value && mt->pbr.base_factor.value_real > 0)
            for (int i = 0; i < 3; ++i) m.color[i] *= float(std::min(1.0, mt->pbr.base_factor.value_real));
        m.texture = textureBytes(mt->pbr.base_color.texture ? mt->pbr.base_color.texture : mt->fbx.diffuse_color.texture, files);
        if (!m.texture.empty()) m.color[0] = m.color[1] = m.color[2] = 1;
        if (mt->pbr.opacity.has_value) m.opacity = float(std::clamp(mt->pbr.opacity.value_real, 0.0, 1.0));
        m.emissionMap = textureBytes(mt->pbr.emission_color.texture, files);
        matIx[mt] = int(out.materials.size());
        out.materials.push_back(std::move(m));
    }

    // the meshes: each node's, by part (its node's name) and material; corners alike made one vertex
    size_t verts = 0, tris = 0;
    std::vector<uint32_t> triIx;
    for (const ufbx_node* node : sc->nodes) {
        const ufbx_mesh* mesh = node->mesh;
        if (!mesh || !node->visible) continue;
        const std::string partName(node->name.data, node->name.length);
        int part = out.part(partName);
        if (part < 0) part = int(out.parts.size()), out.parts.push_back(partName);
        const ufbx_skin_deformer* skin = mesh->skin_deformers.count ? mesh->skin_deformers.data[0] : nullptr;
        // a position index's place in the model: through its weights' binds (skinned), else the node's
        auto place = [&](uint32_t vi, const ufbx_vec3& p, bool dir) {
            ufbx_vec3 r{0, 0, 0};
            if (skin && vi < skin->vertices.count && skin->vertices[vi].num_weights > 0) {
                const ufbx_skin_vertex& sv = skin->vertices[vi];
                double tw = 0;
                for (uint32_t k = 0; k < sv.num_weights; ++k) {
                    const ufbx_skin_weight& w = skin->weights[sv.weight_begin + k];
                    const ufbx_skin_cluster* c = skin->clusters[w.cluster_index];
                    const ufbx_matrix g2w = ufbx_matrix_mul(&c->bind_to_world, &c->geometry_to_bone);
                    const ufbx_vec3 q = dir ? ufbx_transform_direction(&g2w, p) : ufbx_transform_position(&g2w, p);
                    r.x += q.x * w.weight, r.y += q.y * w.weight, r.z += q.z * w.weight, tw += w.weight;
                }
                if (tw > 0) return ufbx_vec3{r.x / tw, r.y / tw, r.z / tw};
            }
            return dir ? ufbx_transform_direction(&node->geometry_to_world, p) : ufbx_transform_position(&node->geometry_to_world, p);
        };
        triIx.resize(mesh->max_face_triangles * 3);
        // one batch per material used
        std::map<int, size_t> batchOf;
        struct Key {
            uint32_t p, n, t;
            bool operator==(const Key& o) const { return p == o.p && n == o.n && t == o.t; }
        };
        struct KeyHash {
            size_t operator()(const Key& k) const { return (size_t(k.p) * 73856093u) ^ (size_t(k.n) * 19349663u) ^ (size_t(k.t) * 83492791u); }
        };
        std::vector<std::unordered_map<Key, uint32_t, KeyHash>> seen;
        std::vector<std::vector<uint32_t>> posUsers;   // per batch: its vertices' position indices
        const size_t firstBatch = out.batches.size();
        for (size_t fi = 0; fi < mesh->faces.count; ++fi) {
            const ufbx_face f = mesh->faces[fi];
            int mat = -1;
            if (mesh->face_material.count && fi < mesh->face_material.count) {
                const uint32_t mi = mesh->face_material[fi];
                if (mi < mesh->materials.count && mesh->materials[mi]) mat = matIx[mesh->materials[mi]];
            }
            auto [it, fresh] = batchOf.try_emplace(mat, out.batches.size());
            if (fresh) {
                out.batches.emplace_back();
                out.batches.back().material = mat, out.batches.back().part = part;
                seen.emplace_back(), posUsers.emplace_back();
            }
            const size_t bi = it->second;
            ModelBatch& b = out.batches[bi];
            const uint32_t n = ufbx_triangulate_face(triIx.data(), triIx.size(), mesh, f);
            tris += n;
            if (tris > lim.maxTriangles) return error = "too many triangles", false;
            for (uint32_t k = 0; k < n * 3; ++k) {
                const uint32_t corner = triIx[k];
                const uint32_t pi = mesh->vertex_indices[corner];
                const uint32_t ni = mesh->vertex_normal.exists ? mesh->vertex_normal.indices[corner] : 0;
                const uint32_t ti = mesh->vertex_uv.exists ? mesh->vertex_uv.indices[corner] : 0;
                auto [vit, isNew] = seen[bi - firstBatch].try_emplace(Key{pi, ni, ti}, uint32_t(b.verts.size()));
                if (isNew) {
                    if (++verts > lim.maxVertices) return error = "too many vertices", false;
                    ModelVertex v{};
                    const ufbx_vec3 p = place(pi, mesh->vertex_position.values[mesh->vertex_position.indices[corner]], false);
                    v.pos[0] = float(p.x), v.pos[1] = float(p.y), v.pos[2] = float(p.z);
                    if (mesh->vertex_normal.exists) {
                        ufbx_vec3 nn = place(pi, mesh->vertex_normal.values[ni], true);
                        const double l = std::sqrt(nn.x * nn.x + nn.y * nn.y + nn.z * nn.z);
                        if (l > 1e-12) v.normal[0] = float(nn.x / l), v.normal[1] = float(nn.y / l), v.normal[2] = float(nn.z / l);
                    }
                    if (mesh->vertex_uv.exists) v.uv[0] = float(mesh->vertex_uv.values[ti].x), v.uv[1] = 1.0f - float(mesh->vertex_uv.values[ti].y);
                    if (skin && pi < skin->vertices.count) {
                        const ufbx_skin_vertex& sv = skin->vertices[pi];
                        for (uint32_t w = 0; w < sv.num_weights; ++w) {
                            const ufbx_skin_weight& sw = skin->weights[sv.weight_begin + w];
                            const ufbx_skin_cluster* c = skin->clusters[sw.cluster_index];
                            auto bit = boneIx.find(c->bone_node);
                            if (bit != boneIx.end() && sw.weight > 0) addWeight(v, uint16_t(bit->second), float(sw.weight));
                        }
                        normaliseWeights(v);
                    } else if (auto bit = boneIx.find(node->parent); bit != boneIx.end() && !skin) {
                        v.bone[0] = uint16_t(bit->second), v.weight[0] = 1;   // (a mesh under a bone: it follows it)
                    }
                    b.verts.push_back(v);
                    posUsers[bi - firstBatch].push_back(pi);
                }
                b.indices.push_back(vit->second);
            }
        }
        // its blend shapes, as morphs: each batch keeps the offsets of those that move it
        for (const ufbx_blend_deformer* bd : mesh->blend_deformers)
            for (const ufbx_blend_channel* ch : bd->channels) {
                if (!ch->keyframes.count) continue;
                const ufbx_blend_shape* shape = ch->keyframes[ch->keyframes.count - 1].shape;
                if (!shape) continue;
                const std::string mname(ch->name.data, ch->name.length);
                int mi = out.morph(mname);
                if (mi < 0) {
                    if (out.morphs.size() >= lim.maxMorphs) continue;
                    mi = int(out.morphs.size()), out.morphs.push_back(mname);
                }
                std::unordered_map<uint32_t, ufbx_vec3> off;
                for (size_t k = 0; k < shape->num_offsets; ++k) off[shape->offset_vertices[k]] = shape->position_offsets[k];
                for (size_t bi = firstBatch; bi < out.batches.size(); ++bi) {
                    ModelMorphDelta d;
                    d.morph = mi;
                    d.delta.assign(out.batches[bi].verts.size() * 3, 0.0f);
                    bool any = false;
                    for (size_t v = 0; v < posUsers[bi - firstBatch].size(); ++v) {
                        auto it = off.find(posUsers[bi - firstBatch][v]);
                        if (it == off.end()) continue;
                        const ufbx_vec3 q = place(it->first, it->second, true);
                        d.delta[v * 3] = float(q.x), d.delta[v * 3 + 1] = float(q.y), d.delta[v * 3 + 2] = float(q.z);
                        any = any || q.x != 0 || q.y != 0 || q.z != 0;
                    }
                    if (any) out.batches[bi].morphs.push_back(std::move(d));
                }
            }
    }
    out.format = o.file_format == UFBX_FILE_FORMAT_OBJ ? "obj" : "fbx";
    return true;
}

// ---------------------------------------------------------------- glTF, GLB (cgltf)
bool loadGltf(const std::vector<uint8_t>& bytes, const std::map<std::string, std::vector<uint8_t>>& files, Model& out, std::string& error,
              const ModelLimits& lim) {
    cgltf_options o{};
    // (its .bin and pictures from beside it, never from the disk)
    o.file.read = [](const cgltf_memory_options*, const cgltf_file_options* fo, const char* path, cgltf_size* size, void** data) {
        const auto* fl = static_cast<const std::map<std::string, std::vector<uint8_t>>*>(fo->user_data);
        const auto* f = findFile(*fl, path);
        if (!f) return cgltf_result_file_not_found;
        void* p = std::malloc(f->size() ? f->size() : 1);
        std::memcpy(p, f->data(), f->size());
        *size = f->size(), *data = p;
        return cgltf_result_success;
    };
    o.file.release = [](const cgltf_memory_options*, const cgltf_file_options*, void* data) { std::free(data); };
    o.file.user_data = const_cast<void*>(static_cast<const void*>(&files));
    cgltf_data* d = nullptr;
    if (cgltf_parse(&o, bytes.data(), bytes.size(), &d) != cgltf_result_success) return error = "can't read the glTF", false;
    struct Free {
        cgltf_data* d;
        ~Free() { cgltf_free(d); }
    } freer{d};
    if (cgltf_load_buffers(&o, d, nullptr) != cgltf_result_success || cgltf_validate(d) != cgltf_result_success)
        return error = "the glTF's data is missing or broken", false;
    auto imageBytes = [&](const cgltf_texture* t) -> std::vector<uint8_t> {
        if (!t || !t->image) return {};
        const cgltf_image* im = t->image;
        if (im->buffer_view && im->buffer_view->buffer->data) {
            const uint8_t* p = (const uint8_t*)im->buffer_view->buffer->data + im->buffer_view->offset;
            return std::vector<uint8_t>(p, p + im->buffer_view->size);
        }
        if (im->uri && std::strncmp(im->uri, "data:", 5) != 0)
            if (const auto* f = findFile(files, im->uri)) return *f;
        return {};
    };
    for (size_t i = 0; i < d->materials_count; ++i) {
        const cgltf_material& gm = d->materials[i];
        ModelMaterial m;
        m.name = gm.name ? gm.name : "";
        if (gm.has_pbr_metallic_roughness) {
            for (int k = 0; k < 4; ++k) m.color[k] = gm.pbr_metallic_roughness.base_color_factor[k];
            m.texture = imageBytes(gm.pbr_metallic_roughness.base_color_texture.texture);
        }
        for (int k = 0; k < 3; ++k) m.emission[k] = gm.emissive_factor[k];
        m.emissionMap = imageBytes(gm.emissive_texture.texture);
        m.blend = gm.alpha_mode == cgltf_alpha_mode_blend;
        m.cutout = gm.alpha_mode == cgltf_alpha_mode_mask;
        out.materials.push_back(std::move(m));
    }
    // the bones: every skin's joints, parents first
    std::vector<const cgltf_node*> order;
    std::unordered_map<const cgltf_node*, int> boneIx;
    std::unordered_map<const cgltf_node*, std::array<float, 16>> bindOf;
    for (size_t s = 0; s < d->skins_count; ++s) {
        const cgltf_skin& sk = d->skins[s];
        for (size_t j = 0; j < sk.joints_count; ++j) {
            std::array<float, 16> ibm;
            if (sk.inverse_bind_matrices) cgltf_accessor_read_float(sk.inverse_bind_matrices, j, ibm.data(), 16);
            else ibm = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            if (!bindOf.count(sk.joints[j])) order.push_back(sk.joints[j]), bindOf[sk.joints[j]] = ibm;
        }
    }
    auto depth = [](const cgltf_node* n) {
        int k = 0;
        for (; n->parent; n = n->parent) ++k;
        return k;
    };
    std::stable_sort(order.begin(), order.end(), [&](const cgltf_node* a, const cgltf_node* b) { return depth(a) < depth(b); });
    if (order.size() > lim.maxBones) return error = "too many bones", false;
    auto invert = [](const float* m, float* r) {   // (a bind: rigid, maybe scaled; general inverse to be safe)
        float inv[16];
        inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
        inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
        inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
        inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
        inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
        inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
        inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
        inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
        inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
        inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
        inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
        inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
        inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
        inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
        inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
        inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
        float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
        det = std::fabs(det) > 1e-20f ? 1 / det : 0;
        for (int i = 0; i < 16; ++i) r[i] = inv[i] * det;
    };
    for (const cgltf_node* n : order) {
        ModelBone b;
        b.name = n->name ? std::string(n->name).substr(0, 64) : "bone" + std::to_string(out.bones.size());
        for (const cgltf_node* p = n->parent; p; p = p->parent)
            if (auto it = boneIx.find(p); it != boneIx.end()) {
                b.parent = it->second;
                break;
            }
        invert(bindOf[n].data(), b.rest);
        b.head = b.tail = {b.rest[12], b.rest[13], b.rest[14]};
        boneIx[n] = int(out.bones.size());
        out.bones.push_back(b);
    }
    for (size_t i = 0; i < out.bones.size(); ++i)
        for (size_t j = i + 1; j < out.bones.size(); ++j)
            if (out.bones[j].parent == int(i)) {
                out.bones[i].tail = out.bones[j].head;
                break;
            }
    // the meshes, each node's
    size_t verts = 0, tris = 0;
    for (size_t ni = 0; ni < d->nodes_count; ++ni) {
        const cgltf_node& node = d->nodes[ni];
        if (!node.mesh) continue;
        const std::string partName = node.name ? node.name : (node.mesh->name ? node.mesh->name : "mesh");
        int part = out.part(partName);
        if (part < 0) part = int(out.parts.size()), out.parts.push_back(partName);
        float world[16];
        cgltf_node_transform_world(&node, world);
        const bool skinned = node.skin != nullptr;
        for (size_t pi = 0; pi < node.mesh->primitives_count; ++pi) {
            const cgltf_primitive& pr = node.mesh->primitives[pi];
            if (pr.type != cgltf_primitive_type_triangles) continue;
            const cgltf_accessor *pos = nullptr, *nrm = nullptr, *uv = nullptr, *jnt = nullptr, *wgt = nullptr;
            for (size_t a = 0; a < pr.attributes_count; ++a) {
                const cgltf_attribute& at = pr.attributes[a];
                if (at.type == cgltf_attribute_type_position) pos = at.data;
                else if (at.type == cgltf_attribute_type_normal) nrm = at.data;
                else if (at.type == cgltf_attribute_type_texcoord && at.index == 0) uv = at.data;
                else if (at.type == cgltf_attribute_type_joints && at.index == 0) jnt = at.data;
                else if (at.type == cgltf_attribute_type_weights && at.index == 0) wgt = at.data;
            }
            if (!pos) continue;
            if ((verts += pos->count) > lim.maxVertices) return error = "too many vertices", false;
            ModelBatch b;
            b.part = part;
            b.material = pr.material ? int(pr.material - d->materials) : -1;
            b.verts.resize(pos->count);
            auto xf = [&](const float* m, const float* p, bool dir, float* o) {
                for (int r = 0; r < 3; ++r) o[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + (dir ? 0 : m[12 + r]);
            };
            for (size_t v = 0; v < pos->count; ++v) {
                ModelVertex& mv = b.verts[v];
                float p[3] = {0, 0, 0}, n[3] = {0, 1, 0};
                cgltf_accessor_read_float(pos, v, p, 3);
                if (nrm) cgltf_accessor_read_float(nrm, v, n, 3);
                if (skinned) std::copy(p, p + 3, mv.pos), std::copy(n, n + 3, mv.normal);
                else xf(world, p, false, mv.pos), xf(world, n, true, mv.normal);
                if (uv) cgltf_accessor_read_float(uv, v, mv.uv, 2);
                if (skinned && jnt && wgt) {
                    cgltf_uint j[4] = {0, 0, 0, 0};
                    float w[4] = {0, 0, 0, 0};
                    cgltf_accessor_read_uint(jnt, v, j, 4);
                    cgltf_accessor_read_float(wgt, v, w, 4);
                    for (int k = 0; k < 4; ++k) {
                        if (j[k] >= node.skin->joints_count || !(w[k] > 0)) continue;
                        auto it = boneIx.find(node.skin->joints[j[k]]);
                        if (it != boneIx.end()) mv.bone[k] = uint16_t(it->second), mv.weight[k] = w[k];
                    }
                    normaliseWeights(mv);
                }
            }
            if (pr.indices) {
                b.indices.resize(pr.indices->count);
                for (size_t k = 0; k < pr.indices->count; ++k) {
                    const size_t ix = cgltf_accessor_read_index(pr.indices, k);
                    b.indices[k] = uint32_t(ix < pos->count ? ix : 0);
                }
            } else {
                for (uint32_t k = 0; k < pos->count; ++k) b.indices.push_back(k);
            }
            b.indices.resize(b.indices.size() / 3 * 3);
            if ((tris += b.indices.size() / 3) > lim.maxTriangles) return error = "too many triangles", false;
            for (size_t t = 0; t < pr.targets_count; ++t) {   // its morph targets (names from the mesh's extras)
                const cgltf_morph_target& mt = pr.targets[t];
                std::string mname = t < node.mesh->target_names_count ? node.mesh->target_names[t] : "morph" + std::to_string(t);
                int mi = out.morph(mname);
                if (mi < 0) {
                    if (out.morphs.size() >= lim.maxMorphs) continue;
                    mi = int(out.morphs.size()), out.morphs.push_back(mname);
                }
                for (size_t a = 0; a < mt.attributes_count; ++a) {
                    if (mt.attributes[a].type != cgltf_attribute_type_position || mt.attributes[a].data->count != pos->count) continue;
                    ModelMorphDelta md;
                    md.morph = mi;
                    md.delta.resize(pos->count * 3);
                    for (size_t v = 0; v < pos->count; ++v) {
                        float q[3];
                        cgltf_accessor_read_float(mt.attributes[a].data, v, q, 3);
                        if (skinned) std::copy(q, q + 3, &md.delta[v * 3]);
                        else xf(world, q, true, &md.delta[v * 3]);
                    }
                    b.morphs.push_back(std::move(md));
                }
            }
            out.batches.push_back(std::move(b));
        }
    }
    out.format = "gltf";
    return true;
}

bool isGltf(const std::vector<uint8_t>& b) {
    if (b.size() >= 4 && std::memcmp(b.data(), "glTF", 4) == 0) return true;
    size_t i = 0;
    while (i < b.size() && std::isspace(b[i])) ++i;
    if (i >= b.size() || b[i] != '{') return false;
    const std::string head(b.begin(), b.begin() + long(std::min<size_t>(b.size(), 4096)));
    return head.find("\"asset\"") != std::string::npos && head.find("\"format\"") == std::string::npos;
}

bool isForma(const std::vector<uint8_t>& b) {
    if (isFormaPack(b) || isFormaBody(b)) return true;   // (Forma's own zip; a binary body)
    size_t i = 0;
    while (i < b.size() && std::isspace(b[i])) ++i;
    if (i >= b.size() || b[i] != '{') return false;
    const std::string head(b.begin(), b.begin() + long(std::min<size_t>(b.size(), 1u << 20)));
    return head.find("\"Forma\"") != std::string::npos || head.find("\"GNUSketch\"") != std::string::npos ||
           head.find("\"format\"") != std::string::npos;
}

} // namespace

// ---------------------------------------------------------------- loading, by what it is
bool loadForeign(const std::vector<uint8_t>& bytes, const std::string& name, const std::map<std::string, std::vector<uint8_t>>& files,
                 Model& out, std::string& error, const ModelLimits& lim, bool statsOnly) {
    out = Model();
    const std::string ln = lower(name);
    bool ok;
    // (the geometry is always built: what a model costs is counted from it; statsOnly drops it after)
    if (isFormaName(ln)) ok = loadForma(bytes, out, error, lim, false);
    else if (ln.ends_with(".gltf") || ln.ends_with(".glb") || isGltf(bytes)) ok = loadGltf(bytes, files, out, error, lim);
    else if (ln.ends_with(".fbx") || ln.ends_with(".obj") || (bytes.size() > 18 && std::memcmp(bytes.data(), "Kaydara FBX Binary", 18) == 0))
        ok = loadUfbx(bytes, name, files, out, error, lim);
    else if (isForma(bytes)) ok = loadForma(bytes, out, error, lim, false);
    else return error = "not a model Spatia knows (.forma, .fbx, .obj, .gltf, .glb)", false;
    if (!ok) return false;
    if (out.format != "forma") findVisemes(out);
    countStats(out);
    (void)statsOnly;
    return true;
}

static void dropGeometry(Model& m) {
    for (ModelBatch& b : m.batches) std::vector<ModelVertex>().swap(b.verts), std::vector<uint32_t>().swap(b.indices), b.morphs.clear();
    for (ModelMaterial& mt : m.materials) dropPictures(mt);
}

bool placeWorldObjects(const std::map<std::string, std::vector<uint8_t>>& files, Model& out, std::string& error, const ModelLimits& lim) {
    auto w = files.find("world.json");
    if (w == files.end()) return true;
    const json wj = json::parse(w->second.begin(), w->second.end(), nullptr, false);
    if (!wj.is_object() || !wj.contains("objects") || !wj["objects"].is_array()) return true;
    for (const json& o : wj["objects"]) {
        if (!o.is_object() || !o.contains("model") || !o["model"].is_string()) continue;
        const std::string mp = cleanPath(o["model"].get<std::string>());
        auto mf = files.find(mp);
        if (mf == files.end()) return error = "world.json places " + mp + ", which isn't in it", false;
        Model part;
        if (!loadForeign(mf->second, mp, files, part, error, lim, false)) return error = mp + ": " + error, false;
        // placed in Forma's coordinates (Z up): its position, a turn about the up axis, a size
        std::vector<float> at{0, 0, 0};
        if (o.contains("position") && o["position"].is_array())
            for (size_t k = 0; k < 3 && k < o["position"].size(); ++k) at[k] = o["position"][k].is_number() ? o["position"][k].get<float>() : 0;
        const float turn = (o.contains("turn") && o["turn"].is_number() ? o["turn"].get<float>() : 0) * float(M_PI) / 180;
        const float k = std::clamp(o.contains("scale") && o["scale"].is_number() ? o["scale"].get<float>() : 1.0f, 0.001f, 1000.0f);
        const float c = std::cos(turn) * k, sn = std::sin(turn) * k;
        const float M[16] = {c, 0, -sn, 0, 0, k, 0, 0, sn, 0, c, 0, at[0], at[2], -at[1], 1};
        transformModel(part, M);
        const int mo = int(out.materials.size()), po = int(out.parts.size());
        for (ModelMaterial& mt : part.materials) out.materials.push_back(std::move(mt));
        for (std::string& pn : part.parts) out.parts.push_back(pn);
        for (ModelBatch& b : part.batches) {
            if (b.material >= 0) b.material += mo;
            if (b.part >= 0) b.part += po;
            b.morphs.clear();
            for (ModelVertex& v : b.verts) std::fill(v.weight, v.weight + 4, 0.0f);
            out.batches.push_back(std::move(b));
        }
        for (const ModelLight& l : part.lights) out.lights.push_back(l);
    }
    countStats(out);
    return true;
}

// an avatar's attachments (avatar.json "attachments"), once it stands as it will be shown: each model read, turned and
// scaled, put at its bone (plus its offset, in the avatar's own frame), and skinned to that bone alone
static void attach(Model& m, const std::map<std::string, std::vector<uint8_t>>& files, const ModelLimits& lim) {
    std::vector<AvatarAttachment> list;
    list.swap(m.avatar.attachments);
    for (const AvatarAttachment& at : list) {
        const auto* bytes = findFile(files, at.model);
        const int b = m.bone(at.bone), part = m.part(at.name);
        if (!bytes || b < 0 || part < 0) continue;
        Model sub;
        std::string err;
        if (!loadForeign(*bytes, at.model, files, sub, err, lim, false)) {
            std::fprintf(stderr, "attachment %s: %s\n", at.name.c_str(), err.c_str());
            continue;
        }
        if (!at.json.empty()) applyAvatarJson(at.json, files, sub);
        if (at.center) {   // (its box's middle to its origin)
            V3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
            for (const ModelBatch& bt : sub.batches)
                for (const ModelVertex& v : bt.verts)
                    lo = {std::min(lo.x, v.pos[0]), std::min(lo.y, v.pos[1]), std::min(lo.z, v.pos[2])},
                    hi = {std::max(hi.x, v.pos[0]), std::max(hi.y, v.pos[1]), std::max(hi.z, v.pos[2])};
            if (lo.x <= hi.x) {
                const float T[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -(lo.x + hi.x) / 2, -(lo.y + hi.y) / 2, -(lo.z + hi.z) / 2, 1};
                transformModel(sub, T);
            }
        }
        const float* r = m.bones[size_t(b)].rest;
        const float o[3] = {r[12] + at.offset.x, r[13] + at.offset.y, r[14] + at.offset.z};
        const float rx = at.rotate.x * float(M_PI) / 180, ry = at.rotate.y * float(M_PI) / 180, rz = at.rotate.z * float(M_PI) / 180;
        const float cx = std::cos(rx), sx = std::sin(rx), cy = std::cos(ry), sy = std::sin(ry), cz = std::cos(rz), sz = std::sin(rz);
        const float k = at.scale;
        // R = Rz Ry Rx, scaled, then moved (column-major)
        const float M[16] = {k * (cz * cy), k * (sz * cy), k * (-sy), 0,
                             k * (cz * sy * sx - sz * cx), k * (sz * sy * sx + cz * cx), k * (cy * sx), 0,
                             k * (cz * sy * cx + sz * sx), k * (sz * sy * cx - cz * sx), k * (cy * cx), 0, o[0], o[1], o[2], 1};
        transformModel(sub, M);
        const int mo = int(m.materials.size());
        for (ModelMaterial& mt : sub.materials) m.materials.push_back(std::move(mt));
        for (ModelBatch& bt : sub.batches) {
            bt.part = part;
            bt.material = bt.material >= 0 ? bt.material + mo : -1;
            bt.morphs.clear();
            for (ModelVertex& v : bt.verts) {
                std::fill(v.weight, v.weight + 4, 0.0f);
                std::fill(v.bone, v.bone + 4, uint16_t(0));
                v.bone[0] = uint16_t(b), v.weight[0] = 1;
            }
            m.batches.push_back(std::move(bt));
        }
    }
}

bool loadModel(const std::vector<uint8_t>& bytes, Model& out, std::string& error, const ModelLimits& lim, bool statsOnly) {
    if (bytes.size() > lim.maxBytes) return error = "the file is too big", false;
    if (isPackage(bytes)) {
        std::map<std::string, std::vector<uint8_t>> files;
        std::string model;
        if (!readPackage(bytes, files, model, error)) return false;
        auto it = files.find(model);
        if (it == files.end()) return error = "the package has no model", false;
        if (!loadForeign(it->second, model, files, out, error, lim, statsOnly)) return false;
        if (auto cfg = files.find("avatar.json"); cfg != files.end())
            applyAvatarJson(std::string(cfg->second.begin(), cfg->second.end()), files, out);
        if (auto cfg = files.find("prop.json"); cfg != files.end())   // (as an avatar's: its scale, its turn, its materials)
            applyAvatarJson(std::string(cfg->second.begin(), cfg->second.end()), files, out);
        if (files.count("world.json") && !placeWorldObjects(files, out, error, lim)) return false;
        if (!files.count("world.json")) standUp(out);
        if (out.avatar.scale != 1 || out.avatar.rotate.x != 0 || out.avatar.rotate.y != 0 || out.avatar.rotate.z != 0) {
            const float k = out.avatar.scale, rx = out.avatar.rotate.x * float(M_PI) / 180, ry = out.avatar.rotate.y * float(M_PI) / 180,
                        rz = out.avatar.rotate.z * float(M_PI) / 180;
            const float cx = std::cos(rx), sx = std::sin(rx), cy = std::cos(ry), sy = std::sin(ry), cz = std::cos(rz), sz = std::sin(rz);
            // R = Rz Ry Rx, then scaled (column-major)
            const float M[16] = {k * (cz * cy), k * (sz * cy), k * (-sy), 0,
                                 k * (cz * sy * sx - sz * cx), k * (sz * sy * sx + cz * cx), k * (cy * sx), 0,
                                 k * (cz * sy * cx + sz * sx), k * (sz * sy * cx - cz * sx), k * (cy * cx), 0, 0, 0, 0, 1};
            transformModel(out, M);
            const float lift[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -out.min.y, 0, 1};
            transformModel(out, lift);
        }
        if (!files.count("world.json")) faceForward(out);
        attach(out, files, lim);
        countStats(out);
        if (statsOnly) dropGeometry(out);
        out.stats.bytes = bytes.size();
        out.format = files.count("world.json") ? "world" : files.count("prop.json") ? "prop" : "avatar";
        return true;
    }
    if (!loadForeign(bytes, isForma(bytes) ? "model.forma" : isGltf(bytes) ? "model.glb" : "model.fbx", {}, out, error, lim, statsOnly)) return false;
    if (out.format != "forma") standUp(out), faceForward(out);
    if (statsOnly) dropGeometry(out);
    out.stats.bytes = bytes.size();
    return true;
}

bool loadModelFile(const std::string& path, Model& out, std::string& error, const ModelLimits& lim) {
    std::vector<uint8_t> bytes;
    if (!packModelFile(path, bytes, error)) return false;
    return loadModel(bytes, out, error, lim);
}

bool modelStats(const std::vector<uint8_t>& bytes, ModelStats& out, std::string& error, const ModelLimits& lim) {
    Model m;
    if (!loadModel(bytes, m, error, lim, true)) return false;
    out = m.stats;
    return true;
}

// ---------------------------------------------------------------- packages: zip archives (.avatar, .world)
bool isPackage(const std::vector<uint8_t>& b) { return isZip(b) && !isFormaPack(b); }   // (a zipped .forma is a model)

static bool isModelName(const std::string& n) {
    const std::string l = lower(n);
    for (const char* e : {".scena", ".forma", ".fbx", ".obj", ".gltf", ".glb"})
        if (l.ends_with(e)) return true;
    return false;
}

bool readPackage(const std::vector<uint8_t>& b, std::map<std::string, std::vector<uint8_t>>& files, std::string& model, std::string& error) {
    if (!readZip(b, files, error)) return false;
    model.clear();
    for (const char* manifest : {"avatar.json", "prop.json", "world.json"})   // (its manifest names its model: "model", or a world's "level")
        if (auto it = files.find(manifest); it != files.end()) {
            const json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
            if (!j.is_object()) return error = std::string(manifest) + " isn't valid JSON", false;
            const char* key = std::string(manifest) == "world.json" ? "level" : "model";
            if (j.contains(key) && j[key].is_string()) model = cleanPath(j[key].get<std::string>());
            if (!model.empty() && !files.count(model)) return error = std::string(manifest) + " names " + model + ", which isn't in it", false;
        }
    if (model.empty())   // (else the one model in it)
        for (const auto& [name, data] : files)
            if (isModelName(name)) {
                if (!model.empty()) return error = "more than one model, and no avatar.json, prop.json or world.json saying which", false;
                model = name;
            }
    if (model.empty()) return error = "no model in the archive", false;
    return true;
}

std::vector<uint8_t> writePackage(const std::map<std::string, std::vector<uint8_t>>& files, const std::string& model) {
    Files f = files;
    // its manifest says which model it is
    json cfg = json::object();
    if (auto it = f.find("avatar.json"); it != f.end()) cfg = json::parse(it->second.begin(), it->second.end(), nullptr, false);
    if (!cfg.is_object()) cfg = json::object();
    if (!f.count("world.json")) {
        cfg["model"] = model;
        const std::string s = cfg.dump(2);
        f["avatar.json"].assign(s.begin(), s.end());
    }
    return writeZip(f);
}

std::vector<std::pair<std::string, std::string>> modelFileRefs(const std::vector<uint8_t>& bytes, const std::string& name) {
    std::vector<std::pair<std::string, std::string>> out;
    const std::string ln = lower(name);
    if (ln.ends_with(".fbx") || ln.ends_with(".obj")) {
        ufbx_load_opts o{};
        o.ignore_geometry = true, o.ignore_animation = true;
        o.file_format = ln.ends_with(".obj") ? UFBX_FILE_FORMAT_OBJ : UFBX_FILE_FORMAT_FBX;
        ufbx_error err;
        if (ufbx_scene* sc = ufbx_load_memory(bytes.data(), bytes.size(), &o, &err)) {
            for (const ufbx_material* m : sc->materials)
                for (const ufbx_material_map* mm : {&m->pbr.base_color, &m->fbx.diffuse_color, &m->pbr.emission_color}) {
                    const ufbx_texture* t = mm->texture;
                    if (!t || t->content.size) continue;   // (none, or inside the model)
                    std::string f(t->relative_filename.data, t->relative_filename.length);
                    if (f.empty()) f.assign(t->filename.data, t->filename.length);
                    const std::pair<std::string, std::string> ref{std::string(m->name.data, m->name.length), f};
                    if (!f.empty() && std::find(out.begin(), out.end(), ref) == out.end()) out.push_back(ref);
                }
            ufbx_free_scene(sc);
        }
        if (ln.ends_with(".obj")) {
            const std::string text(bytes.begin(), bytes.end());
            for (size_t at = text.find("mtllib "); at != std::string::npos; at = text.find("mtllib ", at + 1)) {
                const size_t e = text.find_first_of("\r\n", at);
                out.push_back({"", text.substr(at + 7, e == std::string::npos ? std::string::npos : e - at - 7)});
            }
        }
    } else if (ln.ends_with(".gltf")) {
        const json g = json::parse(bytes.begin(), bytes.end(), nullptr, false);
        for (const char* arr : {"buffers", "images"})
            if (g.is_object() && g.contains(arr) && g[arr].is_array())
                for (const json& e : g[arr])
                    if (e.is_object() && e.contains("uri") && e["uri"].is_string() && e["uri"].get<std::string>().rfind("data:", 0) != 0)
                        out.push_back({"", e["uri"].get<std::string>()});
    }
    return out;
}

bool packModelFile(const std::string& path, std::vector<uint8_t>& out, std::string& error) {
    std::vector<uint8_t> bytes;
    if (!readFileBytes(path, bytes)) return error = "can't read " + path, false;
    if (isPackage(bytes)) return out = std::move(bytes), true;   // (.avatar, .world: as they are)
    const fs::path p(path);
    const std::string ext = lower(p.extension().string());
    std::map<std::string, std::vector<uint8_t>> files;
    std::error_code ec;
    // its avatar.json: <name>.json, <name>.avatar.json or avatar.json beside it
    std::string cfgText;
    for (const fs::path& c : {fs::path(path + ".json"), p.parent_path() / (p.stem().string() + ".json"), p.parent_path() / (p.stem().string() + ".avatar.json"),
                              p.parent_path() / "avatar.json"})
        if (fs::is_regular_file(c, ec)) {
            std::vector<uint8_t> j;
            if (readFileBytes(c.string(), j, 1u << 20)) cfgText.assign(j.begin(), j.end());
            break;
        }
    if ((ext == ".forma" || ext == ".scena") && cfgText.empty()) return out = std::move(bytes), true;   // (as it is)
    // what it names: textures, its .mtl, its .bin; looked for beside it, in its folder's Textures, and the avatar.json's
    std::set<std::string> want;
    if (!cfgText.empty()) {
        const json c = json::parse(cfgText, nullptr, false);
        if (c.is_object()) {
            if (c.contains("materials") && c["materials"].is_object())
                for (auto& [k, v] : c["materials"].items())
                    for (const char* key : {"texture", "emission"})
                        if (v.is_object() && v.contains(key) && v[key].is_string()) want.insert(v[key].get<std::string>());
            if (c.contains("scripts") && c["scripts"].is_array())
                for (const json& s : c["scripts"])
                    if (s.is_string()) want.insert(s.get<std::string>());
            // and every other file it names (its choices' pictures, its icons, the models it wears): by their kind
            std::vector<const json*> todo{&c};
            for (size_t k = 0; k < todo.size() && k < 20000; ++k) {
                const json& j = *todo[k];
                if (j.is_object() || j.is_array())
                    for (const json& v : j) todo.push_back(&v);
                else if (j.is_string() && &j != &c["model"]) {
                    const std::string v = lower(j.get<std::string>());
                    for (const char* e : {".png", ".jpg", ".jpeg", ".tga", ".bmp", ".webp", ".obj", ".mtl", ".fbx", ".glb", ".gltf", ".bin", ".js"})
                        if (v.ends_with(e) && v.size() < 512) want.insert(j.get<std::string>());
                }
            }
            if (c.contains("attachments") && c["attachments"].is_array())   // (an OBJ worn: its .mtl)
                for (const json& a : c["attachments"])
                    if (a.is_object() && a.contains("model") && a["model"].is_string()) {
                        std::ifstream f((p.parent_path() / a["model"].get<std::string>()).string());
                        std::string line;
                        for (int k = 0; k < 2000 && std::getline(f, line); ++k)
                            if (line.rfind("mtllib ", 0) == 0) want.insert(line.substr(7));
                    }
        }
    }
    if (ext == ".fbx" || ext == ".obj") {
        ufbx_load_opts o{};
        o.ignore_geometry = true, o.ignore_animation = true;
        o.load_external_files = true;   // (an OBJ's .mtl)
        ufbx_error err;
        if (ufbx_scene* sc = ufbx_load_file(path.c_str(), &o, &err)) {
            for (const ufbx_texture* t : sc->textures)
                if (!t->content.size) want.insert(std::string(t->relative_filename.data, t->relative_filename.length).empty()
                                                      ? std::string(t->filename.data, t->filename.length)
                                                      : std::string(t->relative_filename.data, t->relative_filename.length));
            ufbx_free_scene(sc);
        }
        if (ext == ".obj") want.insert(p.stem().string() + ".mtl");
        std::ifstream f(path);   // (an OBJ's mtllib)
        std::string line;
        for (int k = 0; ext == ".obj" && k < 2000 && std::getline(f, line); ++k)
            if (line.rfind("mtllib ", 0) == 0) want.insert(line.substr(7));
    } else if (ext == ".gltf") {
        const json g = json::parse(bytes.begin(), bytes.end(), nullptr, false);
        for (const char* arr : {"buffers", "images"})
            if (g.is_object() && g.contains(arr) && g[arr].is_array())
                for (const json& e : g[arr])
                    if (e.is_object() && e.contains("uri") && e["uri"].is_string() && e["uri"].get<std::string>().rfind("data:", 0) != 0)
                        want.insert(e["uri"].get<std::string>());
    }
    const std::vector<fs::path> dirs = {p.parent_path(), p.parent_path() / "Textures", p.parent_path() / "textures", p.parent_path().parent_path() / "Textures",
                                        p.parent_path().parent_path() / "textures"};
    for (std::string w : want) {
        // a texture named with a path (from where it was made): by its name, in the folders it could be in
        std::replace(w.begin(), w.end(), '\\', '/');
        const std::string bn = baseName(w);
        bool found = false;
        for (const fs::path& d : dirs) {
            for (const fs::path& c : {d / w, d / bn}) {
                std::vector<uint8_t> data;
                if (fs::is_regular_file(c, ec) && readFileBytes(c.string(), data, 64u << 20)) {
                    files[bn] = std::move(data);
                    found = true;
                    break;
                }
            }
            if (found) break;
            for (const auto& e : fs::recursive_directory_iterator(d, fs::directory_options::skip_permission_denied, ec)) {   // (one folder down)
                if (e.is_regular_file(ec) && lower(e.path().filename().string()) == lower(bn)) {
                    std::vector<uint8_t> data;
                    if (readFileBytes(e.path().string(), data, 64u << 20)) files[bn] = std::move(data), found = true;
                    break;
                }
            }
            if (found) break;
        }
    }
    if (!cfgText.empty()) files["avatar.json"].assign(cfgText.begin(), cfgText.end());
    const std::string name = p.filename().string();
    files[name] = std::move(bytes);
    out = writePackage(files, name);
    return true;
}

// ---------------------------------------------------------------- avatar.json
void applyAvatarJson(const std::string& text, const std::map<std::string, std::vector<uint8_t>>& files, Model& m) {
    const json c = json::parse(text, nullptr, false);
    if (!c.is_object()) return;
    AvatarConfig& a = m.avatar;
    auto str = [](const json& j) { return j.is_string() ? j.get<std::string>() : std::string(); };
    // (a value of the kind wanted, else the default: the file is someone else's, never trusted to be right)
    auto num = [](const json& o, const char* k, float d) {
        auto it = o.find(k);
        return it != o.end() && it->is_number() ? float(std::clamp(it->get<double>(), -1e6, 1e6)) : d;
    };
    auto flag = [](const json& o, const char* k, bool d) {
        auto it = o.find(k);
        return it != o.end() && it->is_boolean() ? it->get<bool>() : d;
    };
    auto v3 = [](const json& j, V3 d) {
        if (!j.is_array() || j.size() != 3) return d;
        for (const json& x : j)
            if (!x.is_number()) return d;
        return V3{j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
    };
    // what it wears that isn't in the model: its part named now (toggles name it), put on once the model stands
    if (c.contains("attachments") && c["attachments"].is_array())
        for (const json& t : c["attachments"]) {
            if (!t.is_object() || a.attachments.size() >= 8) continue;
            AvatarAttachment at;
            at.name = str(t.value("name", json())).substr(0, 48);
            at.model = str(t.value("model", json()));
            at.bone = str(t.value("bone", json()));
            at.offset = v3(t.value("offset", json()), {});
            at.rotate = v3(t.value("rotate", json()), {});
            at.scale = std::clamp(num(t, "scale", 1.0f), 0.00001f, 1000.0f);
            at.center = flag(t, "center", false);
            if (t.contains("materials") && t["materials"].is_object()) at.json = json{{"materials", t["materials"]}}.dump();
            if (at.name.empty() || !findFile(files, at.model) || m.bone(at.bone) < 0) continue;
            if (m.part(at.name) < 0) m.parts.push_back(at.name);
            a.attachments.push_back(at);
        }
    if (c.contains("lights") && c["lights"].is_array())
        for (const json& t : c["lights"]) {
            if (!t.is_object() || a.lights.size() >= 8) continue;
            AvatarLight l;
            l.name = str(t.value("name", json())).substr(0, 48);
            l.bone = m.bone(str(t.value("bone", json())));
            l.offset = v3(t.value("offset", json()), {});
            const V3 col = v3(t.value("color", json()), {1, 1, 1});
            l.color[0] = std::clamp(col.x, 0.0f, 1.0f), l.color[1] = std::clamp(col.y, 0.0f, 1.0f), l.color[2] = std::clamp(col.z, 0.0f, 1.0f);
            l.intensity = std::clamp(num(t, "intensity", 1.0f), 0.0f, 10.0f);
            l.range = std::clamp(num(t, "range", 8.0f), 0.1f, 50.0f);
            l.cone = std::clamp(num(t, "cone", 0.0f), 0.0f, 179.0f);
            l.on = flag(t, "default", false);
            l.own = flag(t, "switch", true);
            if (!l.name.empty()) a.lights.push_back(l);
        }
    std::map<std::string, int> extraByFile;
    auto icon = [&](const json& j) {
        const std::string f = str(j);
        if (const auto* d = findFile(files, f); d && d->size() < (1u << 20) && a.icons.size() < 128) return a.icons[f] = *d, f;
        return std::string();
    };
    // an effect: what a control does
    auto effect = [&](const json& t, AvatarEffect& fx, bool withPartsAndShapes) {
        if (!t.is_object()) return;
        auto names = [&](const char* key, std::vector<int>& out, auto find) {
            if (t.contains(key) && t[key].is_array())
                for (const json& p : t[key])
                    if (const int k = find(str(p)); k >= 0) out.push_back(k);
        };
        if (withPartsAndShapes) {
            names("parts", fx.parts, [&](const std::string& n) { return m.part(n); });
            if (t.contains("shapes") && t["shapes"].is_object())
                for (auto& [k, v] : t["shapes"].items())
                    if (const int sh = m.morph(k); sh >= 0 && v.is_number()) fx.shapes.push_back({sh, std::clamp(v.get<float>(), -1.0f, 1.0f)});
        }
        names("hide", fx.hide, [&](const std::string& n) { return m.part(n); });
        names("lights", fx.lights, [&](const std::string& n) {
            for (size_t i = 0; i < a.lights.size(); ++i)
                if (a.lights[i].name == n) return int(i);
            return -1;
        });
        if (t.contains("textures") && t["textures"].is_object())
            for (auto& [mat, f] : t["textures"].items()) {
                int mi = -1;
                for (size_t i = 0; i < m.materials.size(); ++i)
                    if (m.materials[i].name == mat) mi = int(i);
                const std::string file = str(f);
                const auto* d = findFile(files, file);
                if (mi < 0 || !d) continue;
                auto it = extraByFile.find(file);
                if (it == extraByFile.end()) {
                    if (m.extraTextures.size() >= 64) continue;
                    it = extraByFile.emplace(file, int(m.extraTextures.size())).first;
                    m.extraTextures.push_back(*d);
                }
                fx.textures.push_back({mi, it->second});
            }
        if (t.contains("bones") && t["bones"].is_object())
            for (auto& [bn, r] : t["bones"].items())
                if (const int b = m.bone(bn); b >= 0) fx.bones.push_back({b, v3(r, {})});
    };
    if (c.contains("visemes") && c["visemes"].is_object())
        for (int v = 0; v < VISEME_COUNT; ++v)
            for (auto& [k, val] : c["visemes"].items())
                if (lower(k) == lower(VISEME_NAMES[v])) a.visemes[v] = m.morph(str(val));
    if (c.contains("blink")) a.blink = m.morph(str(c["blink"]));
    if (c.contains("shapes") && c["shapes"].is_object())
        for (auto& [k, v] : c["shapes"].items())
            if (const int sh = m.morph(k); sh >= 0 && v.is_number()) a.shapes.push_back({sh, std::clamp(v.get<float>(), 0.0f, 1.0f)});
    if (c.contains("scale") && c["scale"].is_number()) a.scale = std::clamp(c["scale"].get<float>(), 0.001f, 1000.0f);
    if (c.contains("rotate") && c["rotate"].is_array() && c["rotate"].size() == 3)
        a.rotate = {c["rotate"][0].is_number() ? c["rotate"][0].get<float>() : 0, c["rotate"][1].is_number() ? c["rotate"][1].get<float>() : 0,
                    c["rotate"][2].is_number() ? c["rotate"][2].get<float>() : 0};
    if (c.contains("bones") && c["bones"].is_object())
        for (auto& [k, v] : c["bones"].items()) a.humanoid[k] = str(v);
    if (c.contains("physics") && c["physics"].is_object())
        for (auto& [k, v] : c["physics"].items()) {
            const int b = m.bone(k);
            if (b < 0 || !v.is_object()) continue;
            BonePhysics ph;
            ph.on = true;
            ph.stiffness = std::clamp(num(v, "stiffness", 0.35f), 0.0f, 1.0f);
            ph.damping = std::clamp(num(v, "damping", 0.25f), 0.0f, 1.0f);
            ph.gravity = std::clamp(num(v, "gravity", 0.3f), -1.0f, 1.0f);
            m.bones[size_t(b)].physics = ph;
            if (flag(v, "chain", true))   // (and every bone under it, the same)
                for (size_t i = size_t(b) + 1; i < m.bones.size(); ++i)
                    for (int p = m.bones[i].parent; p >= 0; p = m.bones[size_t(p)].parent)
                        if (p == b) {
                            m.bones[i].physics = ph;
                            break;
                        }
        }
    if (c.contains("toggles") && c["toggles"].is_array())
        for (const json& t : c["toggles"]) {
            if (!t.is_object() || a.toggles.size() >= 64) continue;
            AvatarToggle at;
            at.name = str(t.value("name", json())).substr(0, 48);
            at.group = str(t.value("group", json())).substr(0, 48);
            at.on = flag(t, "default", false);
            if (t.contains("parts") && t["parts"].is_array())
                for (const json& p : t["parts"])
                    if (const int k = m.part(str(p)); k >= 0) at.parts.push_back(k);
            if (t.contains("shapes") && t["shapes"].is_object())
                for (auto& [k, v] : t["shapes"].items())
                    if (const int s = m.morph(k); s >= 0 && v.is_number()) at.shapes.push_back({s, v.get<float>()});
            effect(t, at.fx, false);
            at.expression = flag(t, "expression", false);
            at.icon = icon(t.value("icon", json()));
            if (!at.name.empty()) a.toggles.push_back(at);
        }
    if (c.contains("sliders") && c["sliders"].is_array())
        for (const json& s : c["sliders"]) {
            if (!s.is_object() || a.sliders.size() >= 64) continue;
            AvatarSlider sl;
            sl.name = str(s.value("name", json())).substr(0, 48);
            sl.morph = m.morph(str(s.value("shape", json())));
            if (s.contains("hue") && s["hue"].is_array())
                for (const json& h : s["hue"])
                    for (size_t i = 0; i < m.materials.size(); ++i)
                        if (m.materials[i].name == str(h)) sl.hue.push_back(int(i));
            sl.value = std::clamp(num(s, "default", 0.0f), 0.0f, 1.0f);
            if (sl.morph >= 0 || !sl.hue.empty()) a.sliders.push_back(sl);
        }
    if (c.contains("poses") && c["poses"].is_array())   // (its own poses: the pose menu's, after the built-in ones)
        for (const json& t : c["poses"]) {
            AvatarPose po;
            if (a.poses.size() >= 32 || !poseFromJson(t.dump(), po)) continue;
            po.icon = icon(t.value("icon", json()));   // (its picture kept with the others: "" if it isn't there)
            a.poses.push_back(std::move(po));
        }
    if (c.contains("params") && c["params"].is_array())
        for (const json& t : c["params"]) {
            if (!t.is_object() || a.params.size() >= 32) continue;
            AvatarParam pa;
            pa.name = str(t.value("name", json())).substr(0, 48);
            pa.value = std::clamp(num(t, "default", 0.0f), 0.0f, 1.0f);
            if (!pa.name.empty()) a.params.push_back(pa);
        }
    if (c.contains("choices") && c["choices"].is_array())
        for (const json& t : c["choices"]) {
            if (!t.is_object() || a.choices.size() >= 32 || !t.contains("options") || !t["options"].is_array()) continue;
            AvatarChoice ch;
            ch.name = str(t.value("name", json())).substr(0, 48);
            for (const json& o : t["options"]) {
                if (!o.is_object() || ch.options.size() >= 64) continue;
                ch.options.push_back(str(o.value("name", json())).substr(0, 48));
                ch.fx.emplace_back();
                effect(o, ch.fx.back(), true);
            }
            ch.value = int(std::clamp(num(t, "default", 0), 0.0f, float(std::max(0, int(ch.options.size()) - 1))));
            if (!ch.name.empty() && !ch.options.empty()) a.choices.push_back(ch);
        }
    if (c.contains("puppets") && c["puppets"].is_array())
        for (const json& t : c["puppets"]) {
            if (!t.is_object() || a.puppets.size() >= 16) continue;
            AvatarPuppet pu;
            pu.name = str(t.value("name", json())).substr(0, 48);
            const char* dirs[4] = {"right", "left", "up", "down"};
            for (int d = 0; d < 4; ++d)
                if (t.contains(dirs[d]) && t[dirs[d]].is_object()) {
                    pu.labels[d] = str(t[dirs[d]].value("name", json())).substr(0, 48);
                    effect(t[dirs[d]], pu.fx[d], true);
                }
            if (!pu.name.empty()) a.puppets.push_back(pu);
        }
    if (c.contains("materials") && c["materials"].is_object())
        for (auto& [k, v] : c["materials"].items()) {
            if (!v.is_object()) continue;
            for (ModelMaterial& mt : m.materials) {
                if (mt.name != k) continue;
                if (const auto* f = findFile(files, str(v.value("texture", json())))) mt.texture = *f, std::fill(mt.color, mt.color + 3, 1.0f);
                if (const auto* f = findFile(files, str(v.value("emission", json())))) mt.emissionMap = *f;
                if (v.contains("color") && v["color"].is_array())
                    for (size_t i = 0; i < std::min<size_t>(4, v["color"].size()); ++i)
                        if (v["color"][i].is_number()) mt.color[i] = v["color"][i].get<float>();
                if (v.contains("cutout")) mt.cutout = v["cutout"].is_boolean() && v["cutout"].get<bool>();
                if (v.contains("doubleSided")) mt.doubleSided = v["doubleSided"].is_boolean() && v["doubleSided"].get<bool>();
                if (v.contains("blend")) mt.blend = v["blend"].is_boolean() && v["blend"].get<bool>();
            }
        }
    if (c.contains("scripts") && c["scripts"].is_array())
        for (const json& s : c["scripts"])
            if (const auto* f = findFile(files, str(s)); f && a.scripts.size() < 8 && f->size() < (256u << 10))
                a.scripts.push_back({baseName(str(s)), std::string(f->begin(), f->end())});
}

void findVisemes(Model& m) {
    AvatarConfig& a = m.avatar;
    for (int v = 0; v < VISEME_COUNT; ++v) {
        if (a.visemes[v] >= 0) continue;
        const std::string n = lower(VISEME_NAMES[v]);
        for (const std::string& cand : {"vrc.v_" + n, "v_" + n, "viseme_" + n, "viseme." + n, "mouth_" + n, n == "aa" ? std::string("a") : n})
            if (const int k = [&] {
                    for (size_t i = 0; i < m.morphs.size(); ++i)
                        if (lower(m.morphs[i]) == cand) return int(i);
                    return -1;
                }();
                k >= 0) {
                a.visemes[v] = k;
                break;
            }
    }
    if (a.blink < 0)
        for (size_t i = 0; i < m.morphs.size(); ++i) {
            const std::string l = lower(m.morphs[i]);
            if (l == "vrc.blink" || l == "blink" || l == "eyes_closed" || l == "eyeblink" || l == "blink_both") {
                a.blink = int(i);
                break;
            }
        }
}

void transformModel(Model& m, const float M[16]) {
    auto pt = [&](float* p) {
        const float x = p[0], y = p[1], z = p[2];
        for (int r = 0; r < 3; ++r) p[r] = M[r] * x + M[4 + r] * y + M[8 + r] * z + M[12 + r];
    };
    auto dir = [&](float* p) {
        const float x = p[0], y = p[1], z = p[2];
        for (int r = 0; r < 3; ++r) p[r] = M[r] * x + M[4 + r] * y + M[8 + r] * z;
    };
    for (ModelBatch& b : m.batches) {
        for (ModelVertex& v : b.verts) {
            pt(v.pos), dir(v.normal);
            const float l = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
            if (l > 1e-12f)
                for (float& c : v.normal) c /= l;
        }
        for (ModelMorphDelta& d : b.morphs)
            for (size_t i = 0; i + 2 < d.delta.size(); i += 3) dir(&d.delta[i]);
    }
    for (ModelBone& b : m.bones) {
        float r[16];
        for (int c = 0; c < 4; ++c)
            for (int row = 0; row < 4; ++row) {
                float sum = 0;
                for (int k = 0; k < 4; ++k) sum += M[k * 4 + row] * b.rest[c * 4 + k];
                r[c * 4 + row] = sum;
            }
        std::copy(r, r + 16, b.rest);
        float h[3] = {b.head.x, b.head.y, b.head.z}, t[3] = {b.tail.x, b.tail.y, b.tail.z};
        pt(h), pt(t);
        b.head = {h[0], h[1], h[2]}, b.tail = {t[0], t[1], t[2]};
    }
    for (ModelLight& l : m.lights) {
        float p[3] = {l.pos.x, l.pos.y, l.pos.z}, q[3] = {l.target.x, l.target.y, l.target.z};
        pt(p), pt(q);
        l.pos = {p[0], p[1], p[2]}, l.target = {q[0], q[1], q[2]};
    }
    for (ModelSpawn& sp : m.spawns) {   // (its place, and the way it faces turned too)
        float p[3] = {sp.pos.x, sp.pos.y, sp.pos.z}, q[3] = {sp.pos.x - std::sin(sp.yaw), sp.pos.y, sp.pos.z - std::cos(sp.yaw)};
        pt(p), pt(q);
        sp.pos = {p[0], p[1], p[2]};
        const float dx = q[0] - p[0], dz = q[2] - p[2];
        if (dx * dx + dz * dz > 1e-12f) sp.yaw = std::atan2(-dx, -dz);
    }
    bounds(m);
}

bool standUp(Model& m) {
    auto find = [&](std::initializer_list<const char*> names) {
        for (const char* n : names)
            for (size_t i = 0; i < m.bones.size(); ++i)
                if (lower(m.bones[i].name) == n) return int(i);
        return -1;
    };
    const int head = find({"head", "mixamorig:head", "j_bip_c_head"}), hips = find({"hips", "pelvis", "mixamorig:hips", "j_bip_c_hips"});
    if (head < 0 || hips < 0) return false;
    const float d[3] = {m.bones[size_t(head)].rest[12] - m.bones[size_t(hips)].rest[12], m.bones[size_t(head)].rest[13] - m.bones[size_t(hips)].rest[13],
                        m.bones[size_t(head)].rest[14] - m.bones[size_t(hips)].rest[14]};
    const float ax = std::fabs(d[0]), ay = std::fabs(d[1]), az = std::fabs(d[2]);
    if (ay >= ax && ay >= az && d[1] > 0) return false;   // (standing)
    // the turn that takes its up (the head's way from the hips) to +Y
    float M[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (az >= ax && az >= ay) {
        if (d[2] < 0) M[5] = 0, M[6] = 1, M[9] = -1, M[10] = 0;   // (-Z up: about X +90: z -> y)
        else M[5] = 0, M[6] = -1, M[9] = 1, M[10] = 0;            // (+Z up: about X -90; Blender's front, -Y, becomes +Z)
    } else if (ax >= ay) {
        if (d[0] > 0) M[0] = 0, M[1] = 1, M[4] = -1, M[5] = 0;
        else M[0] = 0, M[1] = -1, M[4] = 1, M[5] = 0;
    } else {
        M[5] = -1, M[10] = -1;   // (upside down)
    }
    transformModel(m, M);
    // its feet on the ground (y 0)
    const float lift[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -m.min.y, 0, 1};
    transformModel(m, lift);
    return true;
}

bool faceForward(Model& m) {
    // which way it faces: its left hand (or arm, or eye) on the +X side means it faces +Z
    auto find = [&](std::initializer_list<const char*> names) {
        for (const char* n : names)
            for (size_t i = 0; i < m.bones.size(); ++i)
                if (lower(m.bones[i].name) == n) return int(i);
        return -1;
    };
    const int l = find({"hand.l", "lefthand", "hand_l", "left_hand", "mixamorig:lefthand", "upperarm.l", "leftarm", "upper_arm.l", "lefteye", "eye.l"});
    const int r = find({"hand.r", "righthand", "hand_r", "right_hand", "mixamorig:righthand", "upperarm.r", "rightarm", "upper_arm.r", "righteye", "eye.r"});
    if (l < 0 || r < 0 || m.bones[size_t(l)].rest[12] <= m.bones[size_t(r)].rest[12]) return false;
    // turned half round about Y: x, z negated, everywhere
    for (ModelBatch& b : m.batches) {
        for (ModelVertex& v : b.verts) v.pos[0] = -v.pos[0], v.pos[2] = -v.pos[2], v.normal[0] = -v.normal[0], v.normal[2] = -v.normal[2];
        for (ModelMorphDelta& d : b.morphs)
            for (size_t i = 0; i + 2 < d.delta.size(); i += 3) d.delta[i] = -d.delta[i], d.delta[i + 2] = -d.delta[i + 2];
    }
    for (ModelBone& b : m.bones) {
        for (int c = 0; c < 4; ++c) b.rest[c * 4] = -b.rest[c * 4], b.rest[c * 4 + 2] = -b.rest[c * 4 + 2];   // (rows x, z: R * M)
        b.head = {-b.head.x, b.head.y, -b.head.z}, b.tail = {-b.tail.x, b.tail.y, -b.tail.z};
    }
    bounds(m);
    return true;
}

} // namespace spatia
