// Depth buffer test. Copies the depth of the busiest render pass of each frame and draws it over the screen.
//
// The import patching helpers (writeSlot, protectionAt, findModuleBase, patchImport) come from Custom Buffers
// by chr (chromehaert), MIT License, https://github.com/fairytail-s/custombuffer

#include "DepthDebug.hpp"

#include <pl/memory/Hook.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>

namespace visuals {
namespace {

using GLenum = unsigned;
using GLuint = unsigned;
using GLint = int;
using GLsizei = int;
using GLbitfield = unsigned;
using GLboolean = unsigned char;

constexpr GLenum kReadFbo = 0x8CA8, kDrawFbo = 0x8CA9, kFbo = 0x8D40;
constexpr GLenum kDrawFboBinding = 0x8CA6, kReadFboBinding = 0x8CAA;
constexpr GLenum kTex2D = 0x0DE1, kTexture = 0x1702, kRenderbuffer = 0x8D41;
constexpr GLenum kDepthAtt = 0x8D00, kDepthStencilAtt = 0x821A, kDefaultDepth = 0x1801, kDefaultStencil = 0x1802;
constexpr GLbitfield kDepthBit = 0x100;
constexpr GLenum kUnit = 15;

#define GL_FUNCS(X) \
    X(void, BindFramebuffer, GLenum, GLuint) \
    X(void, Clear, GLbitfield) \
    X(void, DrawElements, GLenum, GLsizei, GLenum, const void*) \
    X(void, DrawArrays, GLenum, GLint, GLsizei) \
    X(void, DrawElementsInstanced, GLenum, GLsizei, GLenum, const void*, GLsizei) \
    X(void, DrawArraysInstanced, GLenum, GLint, GLsizei, GLsizei) \
    X(void, DrawElementsBaseVertex, GLenum, GLsizei, GLenum, const void*, GLint) \
    X(void, InvalidateFramebuffer, GLenum, GLsizei, const GLenum*) \
    X(void, GetIntegerv, GLenum, GLint*) \
    X(GLenum, GetError) \
    X(void, GetFramebufferAttachmentParameteriv, GLenum, GLenum, GLenum, GLint*) \
    X(void, GetTexLevelParameteriv, GLenum, GLint, GLenum, GLint*) \
    X(void, GetRenderbufferParameteriv, GLenum, GLenum, GLint*) \
    X(void, BindRenderbuffer, GLenum, GLuint) \
    X(void, GenTextures, GLsizei, GLuint*) \
    X(void, DeleteTextures, GLsizei, const GLuint*) \
    X(void, BindTexture, GLenum, GLuint) \
    X(void, ActiveTexture, GLenum) \
    X(void, TexStorage2D, GLenum, GLsizei, GLenum, GLsizei, GLsizei) \
    X(void, TexParameteri, GLenum, GLenum, GLint) \
    X(void, GenFramebuffers, GLsizei, GLuint*) \
    X(void, DeleteFramebuffers, GLsizei, const GLuint*) \
    X(void, FramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint) \
    X(void, BlitFramebuffer, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) \
    X(GLboolean, IsEnabled, GLenum) \
    X(void, Enable, GLenum) \
    X(void, Disable, GLenum) \
    X(void, Viewport, GLint, GLint, GLsizei, GLsizei) \
    X(void, ColorMask, GLboolean, GLboolean, GLboolean, GLboolean) \
    X(void, GetBooleanv, GLenum, GLboolean*) \
    X(GLuint, CreateShader, GLenum) \
    X(void, ShaderSource, GLuint, GLsizei, const char* const*, const GLint*) \
    X(void, CompileShader, GLuint) \
    X(GLuint, CreateProgram) \
    X(void, AttachShader, GLuint, GLuint) \
    X(void, LinkProgram, GLuint) \
    X(void, UseProgram, GLuint) \
    X(GLint, GetUniformLocation, GLuint, const char*) \
    X(void, Uniform1i, GLint, GLint) \
    X(void, GenVertexArrays, GLsizei, GLuint*) \
    X(void, BindVertexArray, GLuint) \
    X(void, BindSampler, GLuint, GLuint)

struct Gl {
#define DECLARE(ret, name, ...) ret (*name)(__VA_ARGS__);
    GL_FUNCS(DECLARE)
#undef DECLARE
} g{};

enum Slot { kBind, kClear, kElements, kArrays, kElementsInst, kArraysInst, kElementsBase, kInvalidate, kSlotCount };
std::atomic<void*> gOrig[kSlotCount];
std::atomic<void*> gSwapOrig{nullptr};
std::atomic<void*> gEglOrig{nullptr};
std::atomic_bool gActive{false};
bool gInstalled = false;

void* (*getContext)() = nullptr;
void* (*getDisplay)() = nullptr;
void* (*getSurface)(int) = nullptr;
unsigned (*querySurface)(void*, void*, int, int*) = nullptr;

struct State {
    void* ctx = nullptr;
    unsigned draws = 0, best = 0;
    bool captured = false, blitFailed = false;
    GLuint tex = 0, fbo = 0, prog = 0, vao = 0;
    GLenum format = 0;
    int w = 0, h = 0;
};
thread_local State st;

template <class F>
F real(Slot slot, F fallback) {
    void* p = gOrig[slot].load(std::memory_order_acquire);
    return p ? reinterpret_cast<F>(p) : fallback;
}

bool ready() {
    if (!gActive.load(std::memory_order_relaxed) || !getContext) return false;
    void* ctx = getContext();
    if (!ctx) return false;
    if (ctx != st.ctx) {
        st = State{};
        st.ctx = ctx;
    }
    return true;
}

void surfaceSize(int& w, int& h) {
    w = h = 0;
    if (!getDisplay || !getSurface || !querySurface) return;
    querySurface(getDisplay(), getSurface(0x3059), 0x3057, &w);
    querySurface(getDisplay(), getSurface(0x3059), 0x3056, &h);
}

bool depthInfo(GLuint fbo, GLenum& format, int& w, int& h) {
    GLint type = 0;
    if (fbo == 0) {
        GLint depth = 0, stencilType = 0, stencil = 0;
        g.GetFramebufferAttachmentParameteriv(kDrawFbo, kDefaultDepth, 0x8CD0, &type);
        if (!type) return false;
        g.GetFramebufferAttachmentParameteriv(kDrawFbo, kDefaultDepth, 0x8216, &depth);
        g.GetFramebufferAttachmentParameteriv(kDrawFbo, kDefaultStencil, 0x8CD0, &stencilType);
        if (stencilType) g.GetFramebufferAttachmentParameteriv(kDrawFbo, kDefaultStencil, 0x8217, &stencil);
        if (depth == 24) format = stencil ? 0x88F0 : 0x81A6;
        else if (depth == 32) format = stencil ? 0x8CAD : 0x8CAC;
        else if (depth == 16) format = 0x81A5;
        else return false;
        surfaceSize(w, h);
    } else {
        GLint name = 0, fmt = 0;
        g.GetFramebufferAttachmentParameteriv(kDrawFbo, kDepthAtt, 0x8CD0, &type);
        if (type != static_cast<GLint>(kTexture) && type != static_cast<GLint>(kRenderbuffer)) return false;
        g.GetFramebufferAttachmentParameteriv(kDrawFbo, kDepthAtt, 0x8CD1, &name);
        if (type == static_cast<GLint>(kTexture)) {
            GLint old = 0;
            g.BindTexture(kTex2D, static_cast<GLuint>(name));
            g.GetTexLevelParameteriv(kTex2D, 0, 0x1000, &w);
            g.GetTexLevelParameteriv(kTex2D, 0, 0x1001, &h);
            g.GetTexLevelParameteriv(kTex2D, 0, 0x1003, &fmt);
            g.BindTexture(kTex2D, static_cast<GLuint>(old));
        } else {
            GLint old = 0;
            g.GetIntegerv(0x8CA7, &old);
            g.BindRenderbuffer(kRenderbuffer, static_cast<GLuint>(name));
            g.GetRenderbufferParameteriv(kRenderbuffer, 0x8D42, &w);
            g.GetRenderbufferParameteriv(kRenderbuffer, 0x8D43, &h);
            g.GetRenderbufferParameteriv(kRenderbuffer, 0x8D44, &fmt);
            g.BindRenderbuffer(kRenderbuffer, static_cast<GLuint>(old));
        }
        format = static_cast<GLenum>(fmt);
    }
    return w >= 256 && h >= 256;
}

// Copies the depth of the current draw framebuffer if this pass is the busiest one of the frame so far.
void capture() {
    if (st.draws < 10 || st.draws <= st.best) return;
    while (g.GetError()) {}
    GLint drawFbo = 0, readFbo = 0, active = 0, texture = 0;
    g.GetIntegerv(kDrawFboBinding, &drawFbo);
    g.GetIntegerv(kReadFboBinding, &readFbo);
    g.GetIntegerv(0x84E0, &active);
    g.ActiveTexture(0x84C0 + kUnit);
    g.GetIntegerv(0x8069, &texture);
    const GLboolean scissor = g.IsEnabled(0x0C11);

    GLenum format = 0;
    int w = 0, h = 0;
    if (depthInfo(static_cast<GLuint>(drawFbo), format, w, h)) {
        st.best = st.draws;
        if (!st.tex || st.format != format || st.w != w || st.h != h) {
            if (st.tex) g.DeleteTextures(1, &st.tex);
            if (st.fbo) g.DeleteFramebuffers(1, &st.fbo);
            g.GenTextures(1, &st.tex);
            g.BindTexture(kTex2D, st.tex);
            g.TexStorage2D(kTex2D, 1, format, w, h);
            g.TexParameteri(kTex2D, 0x2801, 0x2600);
            g.TexParameteri(kTex2D, 0x2800, 0x2600);
            g.TexParameteri(kTex2D, 0x2802, 0x812F);
            g.TexParameteri(kTex2D, 0x2803, 0x812F);
            g.GenFramebuffers(1, &st.fbo);
            real(kBind, g.BindFramebuffer)(kDrawFbo, st.fbo);
            const bool stencil = format == 0x88F0 || format == 0x8CAD;
            g.FramebufferTexture2D(kDrawFbo, stencil ? kDepthStencilAtt : kDepthAtt, kTex2D, st.tex, 0);
            st.format = format;
            st.w = w;
            st.h = h;
        }
        g.Disable(0x0C11);
        real(kBind, g.BindFramebuffer)(kReadFbo, static_cast<GLuint>(drawFbo));
        real(kBind, g.BindFramebuffer)(kDrawFbo, st.fbo);
        g.BlitFramebuffer(0, 0, w, h, 0, 0, w, h, kDepthBit, 0x2600);
        if (g.GetError()) st.blitFailed = true;
        else st.captured = true;
    }

    real(kBind, g.BindFramebuffer)(kReadFbo, static_cast<GLuint>(readFbo));
    real(kBind, g.BindFramebuffer)(kDrawFbo, static_cast<GLuint>(drawFbo));
    g.BindTexture(kTex2D, static_cast<GLuint>(texture));
    g.ActiveTexture(static_cast<GLenum>(active));
    if (scissor) g.Enable(0x0C11);
    while (g.GetError()) {}
}

constexpr const char* kVertex =
    "#version 300 es\n"
    "out vec2 uv;\n"
    "void main() {\n"
    "  uv = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "  gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

// mode: 0 = show depth, 1 = nothing captured (magenta), 2 = copy failed (red)
constexpr const char* kFragment =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform highp sampler2D depthTex;\n"
    "uniform int mode;\n"
    "in vec2 uv;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "  if (mode == 1) { color = vec4(1.0, 0.0, 1.0, 1.0); return; }\n"
    "  if (mode == 2) { color = vec4(1.0, 0.0, 0.0, 1.0); return; }\n"
    "  float d = texture(depthTex, uv).r;\n"
    "  float dist = 0.05 / max(1.0 - d, 0.00001);\n"
    "  color = vec4(vec3(clamp(log2(dist / 0.25) / 9.0, 0.0, 1.0)), 1.0);\n"
    "}\n";

void buildProgram() {
    const GLuint vs = g.CreateShader(0x8B31), fs = g.CreateShader(0x8B30);
    g.ShaderSource(vs, 1, &kVertex, nullptr);
    g.ShaderSource(fs, 1, &kFragment, nullptr);
    g.CompileShader(vs);
    g.CompileShader(fs);
    st.prog = g.CreateProgram();
    g.AttachShader(st.prog, vs);
    g.AttachShader(st.prog, fs);
    g.LinkProgram(st.prog);
    g.GenVertexArrays(1, &st.vao);
}

void present() {
    int w = 0, h = 0;
    surfaceSize(w, h);
    if (w <= 0 || h <= 0) return;

    GLint drawFbo = 0, program = 0, vao = 0, active = 0, texture = 0, sampler = 0, viewport[4] = {};
    GLboolean mask[4] = {1, 1, 1, 1};
    g.GetIntegerv(kDrawFboBinding, &drawFbo);
    g.GetIntegerv(0x8B8D, &program);
    g.GetIntegerv(0x85B5, &vao);
    g.GetIntegerv(0x84E0, &active);
    g.ActiveTexture(0x84C0 + kUnit);
    g.GetIntegerv(0x8069, &texture);
    g.GetIntegerv(0x8919, &sampler);
    g.GetIntegerv(0x0BA2, viewport);
    g.GetBooleanv(0x0C23, mask);
    // blend, depth test, cull, scissor, stencil, rasterizer discard
    const GLenum caps[6] = {0x0BE2, 0x0B71, 0x0B44, 0x0C11, 0x0B90, 0x8C89};
    GLboolean was[6];
    for (int i = 0; i < 6; ++i) {
        was[i] = g.IsEnabled(caps[i]);
        g.Disable(caps[i]);
    }

    if (!st.prog) buildProgram();
    real(kBind, g.BindFramebuffer)(kDrawFbo, 0);
    g.Viewport(0, 0, w, h);
    g.ColorMask(1, 1, 1, 1);
    g.UseProgram(st.prog);
    g.BindTexture(kTex2D, st.captured ? st.tex : 0);
    g.BindSampler(kUnit, 0);
    g.Uniform1i(g.GetUniformLocation(st.prog, "depthTex"), kUnit);
    g.Uniform1i(g.GetUniformLocation(st.prog, "mode"), st.captured ? 0 : (st.blitFailed ? 2 : 1));
    g.BindVertexArray(st.vao);
    real(kArrays, g.DrawArrays)(0x0004, 0, 3);

    for (int i = 0; i < 6; ++i)
        if (was[i]) g.Enable(caps[i]);
    g.ColorMask(mask[0], mask[1], mask[2], mask[3]);
    g.Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    g.BindSampler(kUnit, static_cast<GLuint>(sampler));
    g.BindTexture(kTex2D, static_cast<GLuint>(texture));
    g.ActiveTexture(static_cast<GLenum>(active));
    g.BindVertexArray(static_cast<GLuint>(vao));
    g.UseProgram(static_cast<GLuint>(program));
    real(kBind, g.BindFramebuffer)(kDrawFbo, static_cast<GLuint>(drawFbo));
    while (g.GetError()) {}
}

void bindDetour(GLenum target, GLuint fbo) {
    if (ready() && (target == kDrawFbo || target == kFbo)) {
        GLint current = 0;
        g.GetIntegerv(kDrawFboBinding, &current);
        if (static_cast<GLuint>(current) != fbo) {
            capture();
            st.draws = 0;
        }
    }
    real(kBind, g.BindFramebuffer)(target, fbo);
}
void clearDetour(GLbitfield mask) {
    if ((mask & kDepthBit) && ready()) {
        capture();
        st.draws = 0;
    }
    real(kClear, g.Clear)(mask);
}
void invalidateDetour(GLenum target, GLsizei n, const GLenum* list) {
    if (ready() && target != kReadFbo) capture();
    real(kInvalidate, g.InvalidateFramebuffer)(target, n, list);
}
void elementsDetour(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    if (ready()) ++st.draws;
    real(kElements, g.DrawElements)(mode, count, type, indices);
}
void arraysDetour(GLenum mode, GLint first, GLsizei count) {
    if (ready()) ++st.draws;
    real(kArrays, g.DrawArrays)(mode, first, count);
}
void elementsInstDetour(GLenum mode, GLsizei count, GLenum type, const void* indices, GLsizei instances) {
    if (ready()) ++st.draws;
    real(kElementsInst, g.DrawElementsInstanced)(mode, count, type, indices, instances);
}
void arraysInstDetour(GLenum mode, GLint first, GLsizei count, GLsizei instances) {
    if (ready()) ++st.draws;
    real(kArraysInst, g.DrawArraysInstanced)(mode, first, count, instances);
}
void elementsBaseDetour(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint base) {
    if (ready()) ++st.draws;
    real(kElementsBase, g.DrawElementsBaseVertex)(mode, count, type, indices, base);
}

using SwapFn = unsigned (*)(void*, void*);
unsigned swapDetour(void* display, void* surface) {
    if (ready()) {
        capture();
        present();
        st.draws = st.best = 0;
        st.captured = st.blitFailed = false;
    }
    auto original = reinterpret_cast<SwapFn>(gSwapOrig.load(std::memory_order_acquire));
    return original ? original(display, surface) : 0;
}

struct HookName {
    const char* name;
    void* detour;
};
const HookName kHooks[kSlotCount] = {
    {"glBindFramebuffer", reinterpret_cast<void*>(&bindDetour)},
    {"glClear", reinterpret_cast<void*>(&clearDetour)},
    {"glDrawElements", reinterpret_cast<void*>(&elementsDetour)},
    {"glDrawArrays", reinterpret_cast<void*>(&arraysDetour)},
    {"glDrawElementsInstanced", reinterpret_cast<void*>(&elementsInstDetour)},
    {"glDrawArraysInstanced", reinterpret_cast<void*>(&arraysInstDetour)},
    {"glDrawElementsBaseVertex", reinterpret_cast<void*>(&elementsBaseDetour)},
    {"glInvalidateFramebuffer", reinterpret_cast<void*>(&invalidateDetour)},
};

using GetProcFn = void* (*)(const char*);
void* getProcDetour(const char* name) {
    auto original = reinterpret_cast<GetProcFn>(gEglOrig.load(std::memory_order_acquire));
    if (!original) return nullptr;
    void* address = original(name);
    if (!address || !name) return address;
    for (int i = 0; i < kSlotCount; ++i) {
        if (std::strcmp(name, kHooks[i].name) != 0) continue;
        void* expected = nullptr;
        gOrig[i].compare_exchange_strong(expected, address);
        return kHooks[i].detour;
    }
    if (!std::strcmp(name, "eglSwapBuffers")) {
        void* expected = nullptr;
        gSwapOrig.compare_exchange_strong(expected, address);
        return reinterpret_cast<void*>(&swapDetour);
    }
    return address;
}

int protectionAt(std::uintptr_t address) {
    std::FILE* f = std::fopen("/proc/self/maps", "r");
    if (!f) return PROT_READ;
    char line[4096];
    int prot = 0;
    while (std::fgets(line, sizeof(line), f)) {
        unsigned long long start = 0, end = 0;
        char perms[8] = {};
        if (std::sscanf(line, "%llx-%llx %7s", &start, &end, perms) != 3) continue;
        if (address >= start && address < end) {
            if (perms[0] == 'r') prot |= PROT_READ;
            if (perms[1] == 'w') prot |= PROT_WRITE;
            if (perms[2] == 'x') prot |= PROT_EXEC;
            break;
        }
    }
    std::fclose(f);
    return prot ? prot : PROT_READ;
}

bool writeSlot(void** slot, void* value) {
    const auto page = static_cast<std::uintptr_t>(::sysconf(_SC_PAGESIZE));
    const auto start = reinterpret_cast<std::uintptr_t>(slot) & ~(page - 1);
    const int old = protectionAt(reinterpret_cast<std::uintptr_t>(slot));
    if (::mprotect(reinterpret_cast<void*>(start), page, PROT_READ | PROT_WRITE) != 0) return false;
    __atomic_store_n(slot, value, __ATOMIC_RELEASE);
    ::mprotect(reinterpret_cast<void*>(start), page, old);
    return true;
}

std::uintptr_t findModuleBase(const char* soName) {
    std::FILE* f = std::fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[4096];
    std::uintptr_t best = 0;
    while (std::fgets(line, sizeof(line), f)) {
        unsigned long long start = 0, end = 0, offset = 0;
        char perms[8] = {};
        if (std::sscanf(line, "%llx-%llx %7s %llx", &start, &end, perms, &offset) != 4) continue;
        char* path = std::strchr(line, '/');
        if (!path) continue;
        char* newline = std::strpbrk(path, "\r\n");
        if (newline) *newline = '\0';
        const char* slash = std::strrchr(path, '/');
        if (!slash || std::strcmp(slash + 1, soName) != 0) continue;
        if (offset == 0 && (best == 0 || start < best)) best = static_cast<std::uintptr_t>(start);
    }
    std::fclose(f);
    return best;
}

int patchImport(std::uintptr_t base, const char* name, void* detour, std::atomic<void*>& originalOut) {
    const auto* header = reinterpret_cast<const ElfW(Ehdr)*>(base);
    if (std::memcmp(header->e_ident, ELFMAG, SELFMAG) != 0) return 0;
    const auto* phdr = reinterpret_cast<const ElfW(Phdr)*>(base + header->e_phoff);
    std::uintptr_t span = 0;
    const ElfW(Dyn)* dynamic = nullptr;
    for (unsigned i = 0; i < header->e_phnum; ++i) {
        if (phdr[i].p_type == PT_LOAD) span = std::max<std::uintptr_t>(span, phdr[i].p_vaddr + phdr[i].p_memsz);
        if (phdr[i].p_type == PT_DYNAMIC) dynamic = reinterpret_cast<const ElfW(Dyn)*>(base + phdr[i].p_vaddr);
    }
    if (!dynamic) return 0;
    auto absolute = [&](std::uintptr_t v) { return (v >= base && v < base + span) ? v : base + v; };

    std::uintptr_t jmprel = 0, rela = 0, symtab = 0, strtab = 0;
    std::size_t jmprelSize = 0, relaSize = 0;
    for (const ElfW(Dyn)* d = dynamic; d->d_tag != DT_NULL; ++d) {
        switch (d->d_tag) {
            case DT_JMPREL: jmprel = absolute(d->d_un.d_ptr); break;
            case DT_PLTRELSZ: jmprelSize = d->d_un.d_val; break;
            case DT_RELA: rela = absolute(d->d_un.d_ptr); break;
            case DT_RELASZ: relaSize = d->d_un.d_val; break;
            case DT_SYMTAB: symtab = absolute(d->d_un.d_ptr); break;
            case DT_STRTAB: strtab = absolute(d->d_un.d_ptr); break;
            default: break;
        }
    }
    if (!symtab || !strtab) return 0;

    int patched = 0;
    auto scan = [&](std::uintptr_t table, std::size_t bytes) {
        if (!table || !bytes) return;
        const auto* entries = reinterpret_cast<const ElfW(Rela)*>(table);
        for (std::size_t i = 0; i < bytes / sizeof(ElfW(Rela)); ++i) {
            const unsigned type = ELF64_R_TYPE(entries[i].r_info);
            if (type != 1025 && type != 1026) continue;  // AArch64 GLOB_DAT / JUMP_SLOT
            const auto* symbol = reinterpret_cast<const ElfW(Sym)*>(symtab) + ELF64_R_SYM(entries[i].r_info);
            if (std::strcmp(reinterpret_cast<const char*>(strtab) + symbol->st_name, name) != 0) continue;
            void** slot = reinterpret_cast<void**>(base + entries[i].r_offset);
            void* current = *slot;
            if (current == detour) continue;
            void* expected = nullptr;
            originalOut.compare_exchange_strong(expected, current);
            if (writeSlot(slot, detour)) ++patched;
        }
    };
    scan(jmprel, jmprelSize);
    scan(rela, relaSize);
    return patched;
}

}

void setActive(bool on) { gActive.store(on); }

bool install() {
    if (gInstalled) {
        setActive(true);
        return true;
    }
    void* gles = ::dlopen("libGLESv3.so", RTLD_NOW);
    if (!gles) gles = ::dlopen("libGLESv2.so", RTLD_NOW);
    if (!gles) return false;
    bool complete = true;
#define LOAD(ret, name, ...) \
    g.name = reinterpret_cast<decltype(g.name)>(::dlsym(gles, "gl" #name)); \
    if (!g.name && std::strcmp(#name, "DrawElementsBaseVertex") != 0) complete = false;
    GL_FUNCS(LOAD)
#undef LOAD
    if (!complete) return false;

    getContext = reinterpret_cast<decltype(getContext)>(::dlsym(RTLD_DEFAULT, "eglGetCurrentContext"));
    getDisplay = reinterpret_cast<decltype(getDisplay)>(::dlsym(RTLD_DEFAULT, "eglGetCurrentDisplay"));
    getSurface = reinterpret_cast<decltype(getSurface)>(::dlsym(RTLD_DEFAULT, "eglGetCurrentSurface"));
    querySurface = reinterpret_cast<decltype(querySurface)>(::dlsym(RTLD_DEFAULT, "eglQuerySurface"));

    bool swap = false, getProc = false;
    const std::uintptr_t base = findModuleBase("libminecraftpe.so");
    if (base) {
        for (int i = 0; i < kSlotCount; ++i) patchImport(base, kHooks[i].name, kHooks[i].detour, gOrig[i]);
        swap = patchImport(base, "eglSwapBuffers", reinterpret_cast<void*>(&swapDetour), gSwapOrig) > 0;
        getProc = patchImport(base, "eglGetProcAddress", reinterpret_cast<void*>(&getProcDetour), gEglOrig) > 0;
    }
    auto inlineHook = [](const char* name, void* detour, std::atomic<void*>& out) {
        void* target = ::dlsym(RTLD_DEFAULT, name);
        void* original = nullptr;
        if (!target || pl::memory::hook(target, detour, &original) != 0 || !original) return false;
        out.store(original);
        return true;
    };
    if (!getProc) inlineHook("eglGetProcAddress", reinterpret_cast<void*>(&getProcDetour), gEglOrig);
    if (!swap) swap = inlineHook("eglSwapBuffers", reinterpret_cast<void*>(&swapDetour), gSwapOrig);
    if (!swap) return false;

    gInstalled = true;
    setActive(true);
    return true;
}

}
