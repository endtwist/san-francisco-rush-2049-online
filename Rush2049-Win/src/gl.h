/* Rush2049-Win/src/gl.h — OpenGL 3.3 core entry points for the Windows app.
 *
 * GL 1.1 functions come straight from opengl32 (SDL_opengl.h declares them);
 * everything newer is loaded once through SDL_GL_GetProcAddress by gl_load()
 * after the context is current. Code calls the usual names (glCreateShader,
 * ...): they are macros onto the loaded pointers. Host code, not game logic. */
#ifndef RUSH_GL_H
#define RUSH_GL_H

#include <SDL.h>
#ifdef __EMSCRIPTEN__
/* the web build (web/build.sh): WebGL 2 = OpenGL ES 3.0, linked directly (no loader). GL_DEPTH_CLAMP is EXT_depth_clamp's
 * DEPTH_CLAMP_EXT where the browser has it; without it the shaders clamp the depth themselves (gl_shader_prelude). */
#include <GLES3/gl3.h>
#ifndef GL_DEPTH_CLAMP
#define GL_DEPTH_CLAMP 0x864F
#endif
#define glClearDepth glClearDepthf
#else
#include <SDL_opengl.h>
#endif

#define RUSH_GL_FUNCS(X) \
    X(PFNGLCREATESHADERPROC, glCreateShader) \
    X(PFNGLSHADERSOURCEPROC, glShaderSource) \
    X(PFNGLCOMPILESHADERPROC, glCompileShader) \
    X(PFNGLGETSHADERIVPROC, glGetShaderiv) \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) \
    X(PFNGLDELETESHADERPROC, glDeleteShader) \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram) \
    X(PFNGLATTACHSHADERPROC, glAttachShader) \
    X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) \
    X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog) \
    X(PFNGLDELETEPROGRAMPROC, glDeleteProgram) \
    X(PFNGLUSEPROGRAMPROC, glUseProgram) \
    X(PFNGLBINDATTRIBLOCATIONPROC, glBindAttribLocation) \
    X(PFNGLBINDFRAGDATALOCATIONPROC, glBindFragDataLocation) \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) \
    X(PFNGLUNIFORM1IPROC, glUniform1i) \
    X(PFNGLUNIFORM1FPROC, glUniform1f) \
    X(PFNGLUNIFORM2FPROC, glUniform2f) \
    X(PFNGLUNIFORM3FPROC, glUniform3f) \
    X(PFNGLUNIFORM4FPROC, glUniform4f) \
    X(PFNGLUNIFORM1IVPROC, glUniform1iv) \
    X(PFNGLUNIFORM4FVPROC, glUniform4fv) \
    X(PFNGLUNIFORM4IVPROC, glUniform4iv) \
    X(PFNGLUNIFORMMATRIX4FVPROC, glUniformMatrix4fv) \
    X(PFNGLGETUNIFORMBLOCKINDEXPROC, glGetUniformBlockIndex) \
    X(PFNGLUNIFORMBLOCKBINDINGPROC, glUniformBlockBinding) \
    X(PFNGLBINDBUFFERBASEPROC, glBindBufferBase) \
    X(PFNGLGENBUFFERSPROC, glGenBuffers) \
    X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers) \
    X(PFNGLBINDBUFFERPROC, glBindBuffer) \
    X(PFNGLBUFFERDATAPROC, glBufferData) \
    X(PFNGLBUFFERSUBDATAPROC, glBufferSubData) \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) \
    X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays) \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) \
    X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) \
    X(PFNGLVERTEXATTRIBIPOINTERPROC, glVertexAttribIPointer) \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
    X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray) \
    X(PFNGLACTIVETEXTUREPROC, glActiveTexture) \
    X(PFNGLGENERATEMIPMAPPROC, glGenerateMipmap) \
    X(PFNGLGENSAMPLERSPROC, glGenSamplers) \
    X(PFNGLDELETESAMPLERSPROC, glDeleteSamplers) \
    X(PFNGLBINDSAMPLERPROC, glBindSampler) \
    X(PFNGLSAMPLERPARAMETERIPROC, glSamplerParameteri) \
    X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate) \
    X(PFNGLBLENDEQUATIONPROC, glBlendEquation) \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
    X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) \
    X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) \
    X(PFNGLDELETERENDERBUFFERSPROC, glDeleteRenderbuffers) \
    X(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) \
    X(PFNGLRENDERBUFFERSTORAGEPROC, glRenderbufferStorage) \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) \
    X(PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC, glRenderbufferStorageMultisample) \
    X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer) \
    X(PFNGLSAMPLERPARAMETERFPROC, glSamplerParameterf) \
    X(PFNGLDRAWBUFFERSPROC, glDrawBuffers) \
    X(PFNGLCLEARBUFFERFVPROC, glClearBufferfv) \
    X(PFNGLGENQUERIESPROC, glGenQueries) \
    X(PFNGLDELETEQUERIESPROC, glDeleteQueries) \
    X(PFNGLBEGINQUERYPROC, glBeginQuery) \
    X(PFNGLENDQUERYPROC, glEndQuery) \
    X(PFNGLGETQUERYOBJECTUI64VPROC, glGetQueryObjectui64v)

#ifndef __EMSCRIPTEN__
#define RUSH_GL_DECL(type, name) extern type rgl_##name;
RUSH_GL_FUNCS(RUSH_GL_DECL)
#undef RUSH_GL_DECL
#endif

#if !defined(RUSH_GL_IMPL) && !defined(__EMSCRIPTEN__)
#define glCreateShader rgl_glCreateShader
#define glShaderSource rgl_glShaderSource
#define glCompileShader rgl_glCompileShader
#define glGetShaderiv rgl_glGetShaderiv
#define glGetShaderInfoLog rgl_glGetShaderInfoLog
#define glDeleteShader rgl_glDeleteShader
#define glCreateProgram rgl_glCreateProgram
#define glAttachShader rgl_glAttachShader
#define glLinkProgram rgl_glLinkProgram
#define glGetProgramiv rgl_glGetProgramiv
#define glGetProgramInfoLog rgl_glGetProgramInfoLog
#define glDeleteProgram rgl_glDeleteProgram
#define glUseProgram rgl_glUseProgram
#define glBindAttribLocation rgl_glBindAttribLocation
#define glBindFragDataLocation rgl_glBindFragDataLocation
#define glGetUniformLocation rgl_glGetUniformLocation
#define glUniform1i rgl_glUniform1i
#define glUniform1f rgl_glUniform1f
#define glUniform2f rgl_glUniform2f
#define glUniform3f rgl_glUniform3f
#define glUniform4f rgl_glUniform4f
#define glUniform1iv rgl_glUniform1iv
#define glUniform4fv rgl_glUniform4fv
#define glUniform4iv rgl_glUniform4iv
#define glUniformMatrix4fv rgl_glUniformMatrix4fv
#define glGetUniformBlockIndex rgl_glGetUniformBlockIndex
#define glUniformBlockBinding rgl_glUniformBlockBinding
#define glBindBufferBase rgl_glBindBufferBase
#define glGenBuffers rgl_glGenBuffers
#define glDeleteBuffers rgl_glDeleteBuffers
#define glBindBuffer rgl_glBindBuffer
#define glBufferData rgl_glBufferData
#define glBufferSubData rgl_glBufferSubData
#define glGenVertexArrays rgl_glGenVertexArrays
#define glDeleteVertexArrays rgl_glDeleteVertexArrays
#define glBindVertexArray rgl_glBindVertexArray
#define glVertexAttribPointer rgl_glVertexAttribPointer
#define glVertexAttribIPointer rgl_glVertexAttribIPointer
#define glEnableVertexAttribArray rgl_glEnableVertexAttribArray
#define glDisableVertexAttribArray rgl_glDisableVertexAttribArray
#define glActiveTexture rgl_glActiveTexture
#define glGenerateMipmap rgl_glGenerateMipmap
#define glGenSamplers rgl_glGenSamplers
#define glDeleteSamplers rgl_glDeleteSamplers
#define glBindSampler rgl_glBindSampler
#define glSamplerParameteri rgl_glSamplerParameteri
#define glBlendFuncSeparate rgl_glBlendFuncSeparate
#define glBlendEquation rgl_glBlendEquation
#define glGenFramebuffers rgl_glGenFramebuffers
#define glDeleteFramebuffers rgl_glDeleteFramebuffers
#define glBindFramebuffer rgl_glBindFramebuffer
#define glFramebufferTexture2D rgl_glFramebufferTexture2D
#define glGenRenderbuffers rgl_glGenRenderbuffers
#define glDeleteRenderbuffers rgl_glDeleteRenderbuffers
#define glBindRenderbuffer rgl_glBindRenderbuffer
#define glRenderbufferStorage rgl_glRenderbufferStorage
#define glFramebufferRenderbuffer rgl_glFramebufferRenderbuffer
#define glCheckFramebufferStatus rgl_glCheckFramebufferStatus
#define glRenderbufferStorageMultisample rgl_glRenderbufferStorageMultisample
#define glBlitFramebuffer rgl_glBlitFramebuffer
#define glSamplerParameterf rgl_glSamplerParameterf
#define glDrawBuffers rgl_glDrawBuffers
#define glClearBufferfv rgl_glClearBufferfv
#define glGenQueries rgl_glGenQueries
#define glDeleteQueries rgl_glDeleteQueries
#define glBeginQuery rgl_glBeginQuery
#define glEndQuery rgl_glEndQuery
#define glGetQueryObjectui64v rgl_glGetQueryObjectui64v
#endif

/* Load every entry point above; 0 ok, -1 (and a message on stderr) if any is missing. */
int gl_load(void);

/* The state the renderer's passes save and restore around themselves (the draw framebuffer, the viewport, the clear colour), kept
 * here as it is set: reading it back with glGetIntegerv / glGetFloatv is a synchronous round trip in a browser (WebGL in Chromium
 * waits for the GPU process to run every command before it, which waits for the GPU while it presents: a draw blocked up to a whole
 * GPU frame on each one, every frame). Every glBindFramebuffer, glViewport and glClearColor of the code that includes this header
 * goes through these (the macros below); the first read of a value not set yet asks GL once. */
void gl_state_bind_framebuffer(GLenum target, GLuint framebuffer);
void gl_state_viewport(GLint x, GLint y, GLsizei width, GLsizei height);
void gl_state_clear_color(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
/* GL_DRAW_FRAMEBUFFER_BINDING (= GL_FRAMEBUFFER_BINDING), GL_VIEWPORT, GL_COLOR_CLEAR_VALUE now */
GLint gl_state_framebuffer(void);
void gl_state_viewport_now(GLint out[4]);
void gl_state_clear_color_now(GLfloat out[4]);

#ifndef RUSH_GL_IMPL
#undef glBindFramebuffer
#define glBindFramebuffer(target, framebuffer) gl_state_bind_framebuffer((target), (framebuffer))
#define glViewport(x, y, width, height) gl_state_viewport((x), (y), (width), (height))
#define glClearColor(r, g, b, a) gl_state_clear_color((r), (g), (b), (a))
#endif

/* The lines every shader starts with (the sources have no #version line): GLSL 330 core by default; the web host sets
 * "#version 300 es" with precision qualifiers, plus RUSH_DEPTH_CLAMP_IN_SHADER when the browser lacks EXT_depth_clamp. */
extern const char *gl_shader_prelude;

/* Compile + link a vertex/fragment program (gl_shader_prelude + the sources); 0 on error
 * (log on stderr). `what` names it in the log. */
GLuint gl_program(const char *what, const char *vs, const char *fs);

/* RGBA8 texture from straight-alpha pixels (w*h*4 bytes). */
GLuint gl_texture_rgba(int w, int h, const unsigned char *rgba);

#endif
