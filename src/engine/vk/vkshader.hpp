#pragma once
// The game's shaders (GLSL 3.30, as OpenGL takes them) made fit for Vulkan (vkgl.cpp), and compiled to SPIR-V by
// glslang. Each program's vertex and fragment shader are preprocessed, then their outside declarations rewritten:
//   - the loose uniforms (floats, vectors, matrices) gathered into one uniform block (std140, binding 0), the same in
//     both stages; where each lies in it is worked out here, so glUniform* can write it
//   - each sampler a binding of its own (1 ...), the texture unit it reads set by glUniform1i as in OpenGL
//   - what the vertex shader hands the fragment shader given locations by name, so the two match
//   - gl_VertexID / gl_InstanceID as Vulkan names them; gl_ClipDistance[0] honouring glEnable(GL_CLIP_DISTANCE0)
#include <cstdint>
#include <string>
#include <vector>

namespace spatia::vkgl {

struct Uniform {
    std::string name;
    std::string type;   // GLSL type ("vec3", "sampler2DArray" ...)
    int array = 0;      // elements (0: not an array)
    bool sampler = false;
    // the block's (not samplers): where it lies, how far apart its elements are, how big one is
    uint32_t offset = 0, stride = 0, size = 0;
    int cols = 1;          // matrices: columns (each 16 bytes apart in std140)
    int binding = -1;      // samplers: their binding
    char base = 'f';       // f float, i int, u uint, b bool
    bool shadow = false;   // sampler2DShadow
};

struct Program {
    std::vector<uint32_t> vs, fs;   // SPIR-V
    std::vector<Uniform> uniforms;
    uint32_t blockSize = 0;          // 0: no block
    struct Input { int location; char base; int comps; };   // the vertex shader's attributes
    std::vector<Input> inputs;
    bool dualSource = false;         // a second colour output (index 1): dual-source blending
    int clipUniform = -1;            // (the hidden switch for gl_ClipDistance[0], in uniforms)
    int rayBinding = -1;             // traces rays (SPATIA_RT): the scene's binding, its instances' table the next
};

// the GPU can trace rays: shaders are compiled with SPATIA_RT defined (their #ifdef SPATIA_RT parts: OpenGL never sees them)
void setRayQuery(bool on);

// false: the log says why (the translated source with it, to find the line)
bool translateProgram(const std::string& vs, const std::string& fs, Program& out, std::string& log);

}   // namespace spatia::vkgl
