#include "engine/gl.hpp"
#ifdef SPATIA_VULKAN
#include "engine/vk/vkgl.hpp"
#endif
#include <GLFW/glfw3.h>
#include <stdexcept>

namespace spatia::gl {

#ifdef SPATIA_VULKAN
bool vulkan() { return vkgl::active(); }
bool rayTracing() { return vkgl::rtAvailable(); }
void swapBuffers(GLFWwindow* window, bool show) {
    if (vkgl::active()) vkgl::present(show);
    else glfwSwapBuffers(window);   // (shown or not: without it OpenGL's frames pile up, and it stalls)
}
void swapInterval(int n) { if (vkgl::active()) vkgl::setVsync(n != 0); else glfwSwapInterval(n); }
#else
bool vulkan() { return false; }
bool rayTracing() { return false; }
void swapBuffers(GLFWwindow* window, bool show) {
    (void)show;
    glfwSwapBuffers(window);
}
void swapInterval(int n) { glfwSwapInterval(n); }
#endif

// The units the block pictures' arrays past the first are on: the second on 14 (as it always was), the rest on 18 up
// (0 .. 17 are the renderer's other textures); 32 units in all, as Vulkan's (vk/vkgl.cpp) and every GL 3.3 card has.
int arrayUnit(int k) { return k == 1 ? 14 : 16 + k; }

// SPATIA_TEXTURE_ARRAYS(base, fn) in a shader's source: the other arrays' samplers and the functions finding a layer in
// them (a fragment shader's with the derivatives taken once, before choosing, so filtering is as with one array)
static std::string expandArrays(GLenum type, std::string src) {
    static const std::string macro = "SPATIA_TEXTURE_ARRAYS(";
    for (size_t at; (at = src.find(macro)) != std::string::npos;) {
        const size_t close = src.find(')', at);
        const std::string args = src.substr(at + macro.size(), close - at - macro.size());
        const size_t comma = args.find(',');
        auto trim = [](std::string v) {
            v.erase(0, v.find_first_not_of(' '));
            v.erase(v.find_last_not_of(' ') + 1);
            return v;
        };
        const std::string base = trim(args.substr(0, comma)), fn = trim(args.substr(comma + 1));
        auto name = [&](int k) { return k == 0 ? base : base + std::to_string(k + 1); };
        std::string out;
        for (int k = 1; k < TEXTURE_ARRAYS; ++k) out += "uniform sampler2DArray " + name(k) + ";";
        out += "\n";
        const std::string pick = "int a_ = clamp(int(c.z + 0.5) / " + std::to_string(ARRAY_LAYERS) + ", 0, " + std::to_string(TEXTURE_ARRAYS - 1) +
                                 "); vec3 l_ = vec3(c.xy, c.z - float(a_ * " + std::to_string(ARRAY_LAYERS) + "));";
        auto chain = [&](const std::string& call) {   // call: what samples, with S for the sampler
            std::string body;
            for (int k = 0; k < TEXTURE_ARRAYS; ++k) {
                std::string c = call;
                c.replace(c.find('S'), 1, name(k));
                body += (k + 1 < TEXTURE_ARRAYS ? "if (a_ == " + std::to_string(k) + ") " : "") + std::string("return ") + c + ";";
            }
            return body;
        };
        out += "vec4 " + fn + "Lod(vec3 c, float lod) { " + pick + chain("textureLod(S, l_, lod)") + " }\n";
        if (type == GL_FRAGMENT_SHADER)
            out += "vec4 " + fn + "(vec3 c) { vec2 dx_ = dFdx(c.xy), dy_ = dFdy(c.xy); " + pick + chain("textureGrad(S, l_, dx_, dy_)") + " }\n";
        else
            out += "vec4 " + fn + "(vec3 c) { return " + fn + "Lod(c, 0.0); }\n";
        src.replace(at, close + 1 - at, out);
    }
    return src;
}

static GLuint compile(GLenum type, const char* source) {
    const std::string expanded = expandArrays(type, source);
    const char* src = expanded.c_str();
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        throw std::runtime_error(std::string("shader compile error: ") + log);
    }
    return s;
}

GLuint compileProgram(const char* vertSrc, const char* fragSrc) {
    GLuint vs = compile(GL_VERTEX_SHADER, vertSrc), fs = compile(GL_FRAGMENT_SHADER, fragSrc);
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        throw std::runtime_error(std::string("shader link error: ") + log);
    }
    // the block pictures past the first array's layers: in the arrays after it, each on its own unit (renderer.cpp)
    for (const char* base : {"uTex", "uBlocks"})
        for (int k = 1; k < TEXTURE_ARRAYS; ++k)
            if (const GLint loc = glGetUniformLocation(p, (base + std::to_string(k + 1)).c_str()); loc >= 0) {
                glUseProgram(p);
                glUniform1i(loc, arrayUnit(k));
            }
    return p;
}

} // namespace spatia::gl
