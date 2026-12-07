/*
 * sdl3_window.c — SDL3 platform backend: window, OpenGL core context (4.6; 4.1 forward-
 *                 compatible on macOS, and as a fallback anywhere 4.6 is refused), glad
 *                 loading, KHR_debug output to the log, vsync, relative mouse, filesystem
 *                 paths. Event pumping lives in sdl3_input.c.
 *
 * Owner: engine-core (src/platform/).
 * Thread-safety: main thread only. The GL context is current on the main thread only.
 * Runtime headless: sc_platform_init_ex(desc, true) initialises no SDL video at all (used
 *   by `--headless` in windowed builds); everything then behaves like headless.c.
 */
#include "sdl3_internal.h"
#include "core/core_private.h"

#include <glad/gl.h>
#include <string.h>

SDL_Window *g_sdl_window;
bool        g_sdl_headless;
bool        g_sdl_focused = true;

static SDL_GLContext  g_gl;
static sc_window_desc g_desc;
static bool           g_inited;
static bool           g_gl_debug;
static char           g_base_path[1024] = "./";
static char           g_pref_path[1024] = "./";

static const char *gl_enum_name(GLenum e)
{
    switch (e) {
    case GL_DEBUG_SOURCE_API: return "api";
    case GL_DEBUG_SOURCE_WINDOW_SYSTEM: return "window";
    case GL_DEBUG_SOURCE_SHADER_COMPILER: return "shader";
    case GL_DEBUG_SOURCE_THIRD_PARTY: return "3rdparty";
    case GL_DEBUG_SOURCE_APPLICATION: return "app";
    case GL_DEBUG_TYPE_ERROR: return "error";
    case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR: return "deprecated";
    case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR: return "undefined";
    case GL_DEBUG_TYPE_PORTABILITY: return "portability";
    case GL_DEBUG_TYPE_PERFORMANCE: return "performance";
    default: return "other";
    }
}

static void GLAD_API_PTR gl_debug_cb(GLenum source, GLenum type, GLuint id, GLenum severity,
                                     GLsizei length, const GLchar *message, const void *user)
{
    (void)length; (void)user;
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) return;
    sc_log_level lvl = severity == GL_DEBUG_SEVERITY_HIGH ? SC_LOG_ERROR
                     : severity == GL_DEBUG_SEVERITY_MEDIUM ? SC_LOG_WARN : SC_LOG_DEBUG;
    sc_log(lvl, "gl", "[%s/%s #%u] %s", gl_enum_name(source), gl_enum_name(type), (unsigned)id, message);
}

static bool create_window_and_context(int major, int minor)
{
    SDL_GL_ResetAttributes();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    int flags = 0;
#if defined(__APPLE__)
    flags |= SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG;
#endif
    if (g_desc.gl_debug) flags |= SDL_GL_CONTEXT_DEBUG_FLAG;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, flags);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 1);

    SDL_WindowFlags wf = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (g_desc.fullscreen) wf |= SDL_WINDOW_FULLSCREEN;
    g_sdl_window = SDL_CreateWindow(g_desc.title ? g_desc.title : "Shitcraft 2.0",
                                    g_desc.width, g_desc.height, wf);
    if (!g_sdl_window) {
        sc_log(SC_LOG_ERROR, "platform", "SDL_CreateWindow failed: %s", SDL_GetError());
        return false;
    }
    g_gl = SDL_GL_CreateContext(g_sdl_window);
    if (!g_gl) {
        sc_log(SC_LOG_WARN, "platform", "GL %d.%d core context failed: %s", major, minor, SDL_GetError());
        SDL_DestroyWindow(g_sdl_window);
        g_sdl_window = NULL;
        return false;
    }
    return true;
}

bool sc_platform_init_ex(const sc_window_desc *desc, bool headless)
{
    memset(&g_desc, 0, sizeof(g_desc));
    if (desc) g_desc = *desc;
    if (g_desc.width <= 0) g_desc.width = 1280;
    if (g_desc.height <= 0) g_desc.height = 720;
    if (g_desc.gl_major <= 0) { g_desc.gl_major = 4; g_desc.gl_minor = 6; }
#if defined(__APPLE__)
    g_desc.gl_major = 4;   /* macOS tops out at 4.1 core (docs/contracts/MACOS_FALLBACK.md) */
    g_desc.gl_minor = 1;
#endif
    g_sdl_headless = headless;
    sc_input_init();
    if (headless) {
        g_inited = true;
        sc_log(SC_LOG_INFO, "platform", "SDL3 backend in headless mode (no window, no GL)");
        return true;
    }

    SDL_SetAppMetadata("Shitcraft 2.0", "0.1.0", "invalid.shitcraft.sc2");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        sc_log(SC_LOG_ERROR, "platform", "SDL_Init failed: %s", SDL_GetError());
        sc_input_shutdown();
        return false;
    }
    int ver = SDL_GetVersion();
    sc_log(SC_LOG_INFO, "platform", "SDL %d.%d.%d, video driver '%s'", SDL_VERSIONNUM_MAJOR(ver),
           SDL_VERSIONNUM_MINOR(ver), SDL_VERSIONNUM_MICRO(ver),
           SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");
    const char *base = SDL_GetBasePath();
    if (base) SDL_strlcpy(g_base_path, base, sizeof(g_base_path));
    char *pref = SDL_GetPrefPath("shitcraft", "shitcraft2");
    if (pref) { SDL_strlcpy(g_pref_path, pref, sizeof(g_pref_path)); SDL_free(pref); }

    bool ok = create_window_and_context(g_desc.gl_major, g_desc.gl_minor);
    if (!ok && !(g_desc.gl_major == 4 && g_desc.gl_minor == 1)) {
        sc_log(SC_LOG_WARN, "platform", "falling back to a GL 4.1 core context (reduced feature set)");
        ok = create_window_and_context(4, 1);
    }
    if (!ok) { SDL_Quit(); sc_input_shutdown(); return false; }
    SDL_GL_MakeCurrent(g_sdl_window, g_gl);

    int glver = gladLoadGL((GLADloadfunc)SDL_GL_GetProcAddress);
    if (!glver) {
        sc_log(SC_LOG_ERROR, "platform", "gladLoadGL failed");
        sc_platform_shutdown();
        return false;
    }
    sc_log(SC_LOG_INFO, "platform", "GL_VERSION  %s", (const char *)glGetString(GL_VERSION));
    sc_log(SC_LOG_INFO, "platform", "GL_RENDERER %s", (const char *)glGetString(GL_RENDERER));
    sc_log(SC_LOG_INFO, "platform", "GL_VENDOR   %s", (const char *)glGetString(GL_VENDOR));
    sc_log(SC_LOG_INFO, "platform", "GLSL        %s", (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));
    sc_log(SC_LOG_INFO, "platform", "glad loaded GL %d.%d", GLAD_VERSION_MAJOR(glver), GLAD_VERSION_MINOR(glver));

    g_gl_debug = false;
    if (g_desc.gl_debug && GLAD_GL_KHR_debug) {
        glEnable(GL_DEBUG_OUTPUT);
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback(gl_debug_cb, NULL);
        g_gl_debug = true;
        sc_log(SC_LOG_INFO, "platform", "KHR_debug output enabled");
    }
    sc_platform_set_vsync(g_desc.vsync);
    SDL_StopTextInput(g_sdl_window);
    sc_sdl3_input_init();
    g_sdl_focused = true;
    g_inited = true;
    int w, h;
    sc_platform_get_drawable_size(&w, &h);
    sc_log(SC_LOG_INFO, "platform", "window %dx%d (drawable %dx%d), base '%s', pref '%s'",
           (int)g_desc.width, (int)g_desc.height, w, h, g_base_path, g_pref_path);
    return true;
}

bool sc_platform_init(const sc_window_desc *desc) { return sc_platform_init_ex(desc, false); }

void sc_platform_shutdown(void)
{
    if (!g_inited && !g_sdl_window) return;
    if (!g_sdl_headless) {
        sc_sdl3_input_shutdown();
        if (g_gl) { SDL_GL_DestroyContext(g_gl); g_gl = NULL; }
        if (g_sdl_window) { SDL_DestroyWindow(g_sdl_window); g_sdl_window = NULL; }
        SDL_Quit();
    }
    sc_input_shutdown();
    g_inited = false;
}

void sc_platform_swap(void)
{
    if (g_sdl_window) SDL_GL_SwapWindow(g_sdl_window);
}

void sc_platform_get_drawable_size(int32_t *w, int32_t *h)
{
    int iw = g_desc.width, ih = g_desc.height;
    if (g_sdl_window) SDL_GetWindowSizeInPixels(g_sdl_window, &iw, &ih);
    if (w) *w = iw;
    if (h) *h = ih;
}

void sc_platform_set_relative_mouse(bool enabled)
{
    if (g_sdl_window) SDL_SetWindowRelativeMouseMode(g_sdl_window, enabled);
}

void sc_platform_set_vsync(bool enabled)
{
    if (!g_sdl_window) return;
    /* Prefer adaptive vsync (-1) when available; fall back to classic vsync. */
    if (enabled) {
        if (!SDL_GL_SetSwapInterval(-1)) SDL_GL_SetSwapInterval(1);
    } else {
        SDL_GL_SetSwapInterval(0);
    }
}

void *sc_platform_gl_get_proc(const char *name)
{
    if (!g_sdl_window) return NULL;
    SDL_FunctionPointer fp = SDL_GL_GetProcAddress(name);
    void *p;
    /* ISO C has no function->object pointer conversion; copy the representation (POSIX
     * guarantees they are the same size, as does every platform SDL supports). */
    SC_STATIC_ASSERT(sizeof(fp) == sizeof(p), "function pointers must fit in void*");
    memcpy(&p, &fp, sizeof(p));
    return p;
}

bool sc_platform_is_headless(void) { return g_sdl_headless; }
bool sc_platform_has_window_backend(void) { return true; }
const char *sc_platform_backend_name(void) { return g_sdl_headless ? "sdl3-headless" : "sdl3"; }
bool sc_platform_window_focused(void) { return g_sdl_window ? g_sdl_focused : true; }
void sc_platform_set_title(const char *title)
{
    if (g_sdl_window && title) SDL_SetWindowTitle(g_sdl_window, title);
}
bool sc_platform_gl_debug_active(void) { return g_gl_debug; }
const char *sc_platform_base_path(void) { return g_base_path; }
const char *sc_platform_pref_path(void) { return g_pref_path; }

void sc_platform__text_input(bool enabled)
{
    if (!g_sdl_window) return;
    if (enabled) SDL_StartTextInput(g_sdl_window);
    else SDL_StopTextInput(g_sdl_window);
}
