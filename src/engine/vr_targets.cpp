// What VR draws each eye into when the game draws through Vulkan: a texture and a depth buffer behind a framebuffer,
// made with the game's own GL calls (engine/gl.hpp: Vulkan's versions of them), then copied into the headset's
// swapchain image (vk/vkgl.hpp copyToExternal). vr.cpp talks to OpenXR and GLX and keeps the game's GL header out
// of its way, so these are here.
#include "engine/gl.hpp"

namespace spatia::vrtargets {

void make(int w, int h, unsigned& tex, unsigned& depth, unsigned& fbo) {
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void drop(unsigned& tex, unsigned& depth, unsigned& fbo) {
    if (fbo) glDeleteFramebuffers(1, &fbo);
    if (depth) glDeleteRenderbuffers(1, &depth);
    if (tex) glDeleteTextures(1, &tex);
    tex = depth = fbo = 0;
}

// one's picture into the other, turned over (OpenGL's first row is the bottom one, the headset's the top)
void turn(unsigned from, unsigned to, int w, int h) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
    glBlitFramebuffer(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

} // namespace spatia::vrtargets
