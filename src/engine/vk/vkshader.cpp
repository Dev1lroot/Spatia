#include "engine/vk/vkshader.hpp"
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>
#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <regex>
#include <set>

namespace spatia::vkgl {

namespace {

// ---- the source, as tokens and statements ----

// the outermost statements: each declaration (to its ';'), each function (to its '}'), as they stand in the text
std::vector<std::string> statements(const std::string& src) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    for (char c : src) {
        cur += c;
        if (c == '{' || c == '(' || c == '[') ++depth;
        else if (c == '}' || c == ')' || c == ']') {
            --depth;
            if (c == '}' && depth == 0) out.push_back(std::move(cur)), cur.clear();
        } else if (c == ';' && depth == 0) out.push_back(std::move(cur)), cur.clear();
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

std::vector<std::string> tokens(const std::string& s) {
    std::vector<std::string> t;
    for (size_t i = 0; i < s.size();) {
        const char c = s[i];
        if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') {
            size_t j = i;
            while (j < s.size() && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_' || s[j] == '.')) ++j;
            t.push_back(s.substr(i, j - i)), i = j;
        } else t.push_back(std::string(1, c)), ++i;
    }
    return t;
}

bool isQualifier(const std::string& t) {
    static const std::set<std::string> q = {"flat", "smooth", "noperspective", "centroid", "invariant", "highp", "mediump", "lowp", "precise"};
    return q.count(t) > 0;
}
bool isPrecision(const std::string& t) { return t == "highp" || t == "mediump" || t == "lowp"; }

// one declaration of a uniform or a shader's in / out
struct Decl {
    std::string layout;        // what was in layout(...)
    std::string storage;       // uniform, in, out
    std::string quals;         // flat, highp ... (as written)
    std::string type;
    struct Name { std::string name; int array; };
    std::vector<Name> names;
};

bool parseDecl(const std::string& stmt, Decl& d) {
    const std::vector<std::string> t = tokens(stmt);
    size_t i = 0;
    auto at = [&](size_t k) -> const std::string& { static const std::string none; return k < t.size() ? t[k] : none; };
    if (at(i) == "layout") {
        if (at(i + 1) != "(") return false;
        i += 2;
        for (; i < t.size() && t[i] != ")"; ++i) d.layout += (d.layout.empty() || t[i] == "," || d.layout.back() == ',' ? "" : " ") + t[i];
        ++i;
    }
    for (; isQualifier(at(i)); ++i) d.quals += t[i] + " ";
    if (at(i) != "uniform" && at(i) != "in" && at(i) != "out") return false;
    d.storage = t[i++];
    for (; isQualifier(at(i)); ++i) d.quals += t[i] + " ";
    if (i >= t.size()) return false;
    d.type = t[i++];
    while (i < t.size()) {
        if (at(i) == "{" || at(i) == "(" || at(i) == "=") return false;   // (an interface block, a function, an initialiser)
        Decl::Name n{at(i++), 0};
        if (at(i) == "[") {
            n.array = std::atoi(at(i + 1).c_str());
            i += 3;
        }
        d.names.push_back(n);
        if (at(i) == ",") ++i;
        else break;
    }
    return !d.names.empty() && at(i) == ";";
}

bool isSampler(const std::string& type) { return type.find("sampler") != std::string::npos; }

// a type's shape: its base, components and columns (matrices)
void shapeOf(const std::string& type, char& base, int& comps, int& cols) {
    base = 'f', comps = 1, cols = 1;
    std::string t = type;
    if (t.rfind("mat", 0) == 0) { comps = cols = t[3] - '0'; return; }
    if (t[0] == 'i' && t != "int") base = 'i', t = t.substr(1);
    else if (t[0] == 'u' && t != "uint") base = 'u', t = t.substr(1);
    else if (t[0] == 'b' && t != "bool") base = 'b', t = t.substr(1);
    if (t == "int") base = 'i';
    else if (t == "uint") base = 'u';
    else if (t == "bool") base = 'b';
    else if (t.rfind("vec", 0) == 0) comps = t[3] - '0';
}

int slotsOf(const std::string& type, int array) {   // (locations a varying takes)
    char base; int comps, cols;
    shapeOf(type, base, comps, cols);
    return (type.rfind("mat", 0) == 0 ? cols : 1) * std::max(array, 1);
}

// ---- glslang ----

bool rayQuery = false;

void initGlslang() {
    static std::once_flag once;
    std::call_once(once, [] { glslang::InitializeProcess(); });
}

bool preprocess(EShLanguage stage, const std::string& src, std::string& out, std::string& log) {
    glslang::TShader sh(stage);
    const char* s = src.c_str();
    sh.setStrings(&s, 1);
    sh.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientNone, 0);
    if (rayQuery) sh.setPreamble("#define SPATIA_RT 1\n");
    glslang::TShader::ForbidIncluder inc;
    if (!sh.preprocess(GetDefaultResources(), 330, ECoreProfile, false, false, EShMsgDefault, &out, inc)) {
        log += sh.getInfoLog();
        return false;
    }
    // (its directives left out: #version, #extension, #line)
    std::string kept;
    size_t i = 0;
    while (i < out.size()) {
        size_t e = out.find('\n', i);
        if (e == std::string::npos) e = out.size();
        size_t k = i;
        while (k < e && (out[k] == ' ' || out[k] == '\t')) ++k;
        if (k >= e || out[k] != '#') kept.append(out, i, e - i), kept += '\n';
        i = e + 1;
    }
    out = std::move(kept);
    return true;
}

bool compile(EShLanguage stage, const std::string& src, glslang::TProgram& prog, std::vector<std::unique_ptr<glslang::TShader>>& keep,
             std::string& log) {
    auto sh = std::make_unique<glslang::TShader>(stage);
    const char* s = src.c_str();
    sh->setStrings(&s, 1);
    sh->setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
    sh->setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_3);
    sh->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_6);
    if (!sh->parse(GetDefaultResources(), 450, false, EShMessages(EShMsgSpvRules | EShMsgVulkanRules))) {
        log += std::string(stage == EShLangVertex ? "vertex" : "fragment") + " shader: " + sh->getInfoLog();
        log += "\n---- as translated ----\n";
        int line = 1;
        size_t i = 0;
        while (i < src.size()) {
            size_t e = src.find('\n', i);
            if (e == std::string::npos) e = src.size();
            log += std::to_string(line++) + ": " + src.substr(i, e - i) + "\n";
            i = e + 1;
        }
        return false;
    }
    prog.addShader(sh.get());
    keep.push_back(std::move(sh));
    return true;
}

}   // namespace

void setRayQuery(bool on) { rayQuery = on; }

bool translateProgram(const std::string& vsIn, const std::string& fsIn, Program& out, std::string& log) {
    initGlslang();
    std::string src[2];
    if (!preprocess(EShLangVertex, vsIn, src[0], log) || !preprocess(EShLangFragment, fsIn, src[1], log)) return false;
    // gl_ClipDistance[0] = x;  ->  only while GL_CLIP_DISTANCE0 is on (a hidden uniform says)
    bool clip = false;
    {
        static const std::regex re(R"(gl_ClipDistance\s*\[\s*0\s*\]\s*=\s*([^;]*);)");
        if (std::regex_search(src[0], re)) {
            src[0] = std::regex_replace(src[0], re, "gl_ClipDistance[0] = (_gbClip0 != 0.0) ? ($1) : 1.0;");
            clip = true;
        }
    }
    for (std::string& s : src) {
        static const std::regex vid(R"(\bgl_VertexID\b)"), iid(R"(\bgl_InstanceID\b)");
        s = std::regex_replace(std::regex_replace(s, vid, "gl_VertexIndex"), iid, "gl_InstanceIndex");
    }

    // what both stages declare: the uniforms (in the order first met), the varyings' locations by name
    std::vector<std::string> stm[2];
    std::vector<int> kind[2];   // per statement: 0 kept as it is, 1 a declaration rewritten
    std::vector<Decl> decls[2];
    std::map<std::string, size_t> uIndex;
    out.uniforms.clear();
    auto addUniform = [&](const std::string& type, const std::string& name, int array) {
        if (uIndex.count(name)) return;
        Uniform u;
        u.name = name, u.type = type, u.array = array, u.sampler = isSampler(type);
        u.shadow = type.find("Shadow") != std::string::npos;
        uIndex[name] = out.uniforms.size();
        out.uniforms.push_back(u);
    };
    for (int s = 0; s < 2; ++s) {
        stm[s] = statements(src[s]);
        for (const std::string& st : stm[s]) {
            Decl d;
            const bool decl = parseDecl(st, d);
            kind[s].push_back(decl ? 1 : 0);
            decls[s].push_back(d);
            if (decl && d.storage == "uniform")
                for (const auto& n : d.names) addUniform(d.type, n.name, n.array);
        }
    }
    if (clip) addUniform("float", "_gbClip0", 0), out.clipUniform = int(uIndex["_gbClip0"]);

    // the block: std140
    uint32_t at = 0;
    int binding = 1;
    for (Uniform& u : out.uniforms) {
        if (u.sampler) { u.binding = binding++; continue; }
        int comps;
        shapeOf(u.type, u.base, comps, u.cols);
        uint32_t size, align;
        if (u.type.rfind("mat", 0) == 0) size = 16 * uint32_t(u.cols), align = 16;
        else size = 4 * uint32_t(comps), align = comps == 1 ? 4 : comps == 2 ? 8 : 16;
        if (u.array) {
            u.stride = (size + 15) & ~15u, align = 16;
            u.offset = (at + align - 1) & ~(align - 1);
            at = u.offset + u.stride * uint32_t(u.array);
        } else {
            u.stride = size;
            u.offset = (at + align - 1) & ~(align - 1);
            at = u.offset + size;
        }
        u.size = size;
    }
    out.blockSize = (at + 15) & ~15u;
    // (rays: the scene and its instances' table, after the samplers)
    const bool rays = src[1].find("rayQueryEXT") != std::string::npos;
    out.rayBinding = rays ? binding : -1;
    std::string block;
    if (out.blockSize) {
        block = "layout(std140, set = 0, binding = 0) uniform _GBUniforms {\n";
        for (const Uniform& u : out.uniforms)
            if (!u.sampler) block += "    " + u.type + " " + u.name + (u.array ? "[" + std::to_string(u.array) + "]" : "") + ";\n";
        block += "};\n";
    }

    // the sources again, their declarations rewritten
    std::map<std::string, int> varying;
    int nextVarying = 0;
    out.inputs.clear();
    out.dualSource = false;
    std::string text[2];
    for (int s = 0; s < 2; ++s) {
        std::string& o = text[s];
        o = rays ? "#version 460\n" : "#version 450\n";   // (ray queries: 4.60's)
        if (s == 1 && rays) {
            o += "#extension GL_EXT_ray_query : require\n#extension GL_EXT_buffer_reference : require\n"
                 "#extension GL_EXT_buffer_reference_uvec2 : require\n";
            o += "layout(set = 0, binding = " + std::to_string(binding) + ") uniform accelerationStructureEXT uRtScene;\n";
            o += "layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer GbRtQuads { uint v[]; };\n";
            o += "layout(set = 0, binding = " + std::to_string(binding + 1) + ", std430) readonly buffer GbRtTable { uvec2 gbRtAddr[]; };\n";
        }
        if (s == 0 && clip) o += "out gl_PerVertex { vec4 gl_Position; float gl_PointSize; float gl_ClipDistance[1]; };\n";
        bool blockDone = false;
        for (size_t k = 0; k < stm[s].size(); ++k) {
            if (!kind[s][k]) { o += stm[s][k]; continue; }
            const Decl& d = decls[s][k];
            o += "\n";
            if (d.storage == "uniform") {
                if (!isSampler(d.type)) {
                    if (!blockDone) o += block, blockDone = true;
                    continue;
                }
                std::string prec;
                for (const std::string& q : tokens(d.quals))
                    if (isPrecision(q)) prec += q + " ";
                for (const auto& n : d.names)
                    o += "layout(set = 0, binding = " + std::to_string(out.uniforms[uIndex[n.name]].binding) + ") uniform " + prec + d.type + " " +
                         n.name + ";\n";
                continue;
            }
            for (const auto& n : d.names) {
                std::string layout = d.layout;
                const std::string arr = n.array ? "[" + std::to_string(n.array) + "]" : "";
                if (s == 0 && d.storage == "in") {   // an attribute: as it was (it says where)
                    static const std::regex loc(R"(location\s*=\s*(\d+))");
                    std::smatch m;
                    int l = int(out.inputs.size());
                    if (std::regex_search(layout, m, loc)) l = std::stoi(m[1]);
                    else layout = "location = " + std::to_string(l);
                    char base; int comps, cols;
                    shapeOf(d.type, base, comps, cols);
                    out.inputs.push_back({l, base, comps});
                } else if ((s == 0 && d.storage == "out") || (s == 1 && d.storage == "in")) {   // between the two: by name
                    auto it = varying.find(n.name);
                    if (it == varying.end()) it = varying.emplace(n.name, nextVarying).first, nextVarying += slotsOf(d.type, n.array);
                    layout = "location = " + std::to_string(it->second);
                } else {   // the fragment shader's colours
                    if (layout.empty()) layout = "location = 0";
                    if (std::regex_search(layout, std::regex(R"(index\s*=\s*1)"))) out.dualSource = true;
                }
                o += "layout(" + layout + ") " + d.quals + d.storage + " " + d.type + " " + n.name + arr + ";\n";
            }
        }
        if (!blockDone && s == 0 && clip) o.insert(o.find('\n') + 1, block);   // (the hidden switch: a block even with nothing else in it)
    }
    if (clip && text[1].find("_GBUniforms") == std::string::npos && text[0].find("_GBUniforms") == std::string::npos)
        text[0].insert(text[0].find('\n') + 1, block);

    glslang::TProgram prog;
    std::vector<std::unique_ptr<glslang::TShader>> keep;
    if (!compile(EShLangVertex, text[0], prog, keep, log) || !compile(EShLangFragment, text[1], prog, keep, log)) return false;
    if (!prog.link(EShMessages(EShMsgSpvRules | EShMsgVulkanRules))) {
        log += std::string("link: ") + prog.getInfoLog();
        return false;
    }
    glslang::SpvOptions opt;
    opt.disableOptimizer = true;
    out.vs.clear(), out.fs.clear();
    glslang::GlslangToSpv(*prog.getIntermediate(EShLangVertex), out.vs, &opt);
    glslang::GlslangToSpv(*prog.getIntermediate(EShLangFragment), out.fs, &opt);
    return true;
}

}   // namespace spatia::vkgl
