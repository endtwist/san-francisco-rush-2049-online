/* Rush2049-Win/src/gl.c — GL 3.3 loader + small helpers (host code); the web build (WebGL 2) compiles it too. */
#define RUSH_GL_IMPL
#include "gl.h"
#include <stdio.h>

const char *gl_shader_prelude = "#version 330 core\n";

#ifdef __EMSCRIPTEN__
/* WebGL 2: the entry points are linked, nothing to load */
#define rgl_glCreateShader glCreateShader
#define rgl_glShaderSource glShaderSource
#define rgl_glCompileShader glCompileShader
#define rgl_glGetShaderiv glGetShaderiv
#define rgl_glGetShaderInfoLog glGetShaderInfoLog
#define rgl_glDeleteShader glDeleteShader
#define rgl_glCreateProgram glCreateProgram
#define rgl_glAttachShader glAttachShader
#define rgl_glLinkProgram glLinkProgram
#define rgl_glGetProgramiv glGetProgramiv
#define rgl_glGetProgramInfoLog glGetProgramInfoLog
#define rgl_glDeleteProgram glDeleteProgram
int gl_load(void) { return 0; }
#else
#define RUSH_GL_DEF(type, name) type rgl_##name;
RUSH_GL_FUNCS(RUSH_GL_DEF)
#undef RUSH_GL_DEF

int gl_load(void)
{
    int missing = 0;
#define RUSH_GL_LOAD(type, name) \
    rgl_##name = (type)SDL_GL_GetProcAddress(#name); \
    if (!rgl_##name) { fprintf(stderr, "[gl] missing entry point %s\n", #name); missing++; }
    RUSH_GL_FUNCS(RUSH_GL_LOAD)
#undef RUSH_GL_LOAD
    return missing ? -1 : 0;
}
#endif

/* ---- the state the passes save and restore (gl.h gl_state_*) ---- */
static struct {
    int haveFramebuffer, haveViewport, haveClear;
    GLint framebuffer;
    GLint viewport[4];
    GLfloat clear[4];
} g_state;

void gl_state_bind_framebuffer(GLenum target, GLuint framebuffer)
{
#ifdef __EMSCRIPTEN__
    glBindFramebuffer(target, framebuffer);
#else
    rgl_glBindFramebuffer(target, framebuffer);
#endif
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) {
        g_state.framebuffer = (GLint)framebuffer;
        g_state.haveFramebuffer = 1;
    }
}

void gl_state_viewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    glViewport(x, y, width, height);
    g_state.viewport[0] = x;
    g_state.viewport[1] = y;
    g_state.viewport[2] = width;
    g_state.viewport[3] = height;
    g_state.haveViewport = 1;
}

void gl_state_clear_color(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    glClearColor(r, g, b, a);
    g_state.clear[0] = r;
    g_state.clear[1] = g;
    g_state.clear[2] = b;
    g_state.clear[3] = a;
    g_state.haveClear = 1;
}

GLint gl_state_framebuffer(void)
{
    if (!g_state.haveFramebuffer) {
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &g_state.framebuffer);
        g_state.haveFramebuffer = 1;
    }
    return g_state.framebuffer;
}

void gl_state_viewport_now(GLint out[4])
{
    if (!g_state.haveViewport) {
        glGetIntegerv(GL_VIEWPORT, g_state.viewport);
        g_state.haveViewport = 1;
    }
    for (int i = 0; i < 4; i++) out[i] = g_state.viewport[i];
}

void gl_state_clear_color_now(GLfloat out[4])
{
    if (!g_state.haveClear) {
        glGetFloatv(GL_COLOR_CLEAR_VALUE, g_state.clear);
        g_state.haveClear = 1;
    }
    for (int i = 0; i < 4; i++) out[i] = g_state.clear[i];
}

static GLuint compile(const char *what, GLenum type, const char *src)
{
    GLuint s = rgl_glCreateShader(type);
    const char *parts[2] = { gl_shader_prelude, src };
    rgl_glShaderSource(s, 2, parts, NULL);
    rgl_glCompileShader(s);
    GLint ok = 0;
    rgl_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        rgl_glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "[gl] %s: %s shader compile failed:\n%s\n", what, type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
        rgl_glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint gl_program(const char *what, const char *vs, const char *fs)
{
    GLuint v = compile(what, GL_VERTEX_SHADER, vs);
    GLuint f = v ? compile(what, GL_FRAGMENT_SHADER, fs) : 0;
    if (!v || !f) { if (v) rgl_glDeleteShader(v); return 0; }
    GLuint p = rgl_glCreateProgram();
    rgl_glAttachShader(p, v);
    rgl_glAttachShader(p, f);
    rgl_glLinkProgram(p);
    rgl_glDeleteShader(v);
    rgl_glDeleteShader(f);
    GLint ok = 0;
    rgl_glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        rgl_glGetProgramInfoLog(p, sizeof log, NULL, log);
        fprintf(stderr, "[gl] %s: link failed:\n%s\n", what, log);
        rgl_glDeleteProgram(p);
        return 0;
    }
    return p;
}

GLuint gl_texture_rgba(int w, int h, const unsigned char *rgba)
{
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    return t;
}
