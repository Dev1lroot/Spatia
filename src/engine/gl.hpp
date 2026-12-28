#pragma once
#include <GL/glcorearb.h>
#include "engine/gl_functions.hpp"   // (the Windows build: the functions through pointers fetched at run time)
#ifdef _WIN32
#undef near   // (left by windows.h, which the GL header brings in there)
#undef far
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY   // (GL 4.6, or the anisotropic filtering extension, which uses the same numbers)
#define GL_TEXTURE_MAX_ANISOTROPY 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY 0x84FF
#endif
#include <string>

struct GLFWwindow;

namespace spatia::gl {

// the frame onto the window, and whether to wait for the screen: Vulkan's (vk/vkgl.hpp) when the game draws through it
void swapBuffers(GLFWwindow* window, bool show = true);   // (!show: the frame ended, the window left as it was)
void swapInterval(int n);
bool vulkan();
bool rayTracing();   // (Vulkan, on a GPU that traces rays: vkgl::rtAvailable)

GLuint compileProgram(const char* vertSrc, const char* fragSrc);   // throws on error

// The block and item pictures (renderer.cpp) are in texture arrays of ARRAY_LAYERS layers each (all a graphics card
// takes in one), as many as there are pictures for, up to TEXTURE_ARRAYS. A shader asks for them with
// SPATIA_TEXTURE_ARRAYS(uTex, texA) in its source (after declaring uTex, the first): that declares uTex2 .. uTex<N> and
// texA(vec3 uv_layer) / texALod(vec3 uv_layer, float lod), which find a layer in whichever array it is in.
constexpr int ARRAY_LAYERS = 2048, TEXTURE_ARRAYS = 14;   // (units 18 .. 29; 30 and 31 are the sea depth's and the shade map's)
int arrayUnit(int k);   // the texture unit the k-th array (from 1: the second) is bound to

struct Shader {
    GLuint id = 0;
    void create(const char* vs, const char* fs) { id = compileProgram(vs, fs); }
    void use() const { glUseProgram(id); }
    GLint loc(const char* name) const { return glGetUniformLocation(id, name); }
};

} // namespace spatia::gl
