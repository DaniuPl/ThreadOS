/* sdltest: an SDL2 program as a game is one (scripts/tests/t_sdl.py).
 *
 * It asks for what Luanti asks for - OpenGL 2.1, or 3.2 with the
 * compatibility profile - finds OpenGL's functions through
 * SDL_GL_GetProcAddress, as Luanti's Irrlicht does, and draws a picture
 * whose every pixel t_sdl can work out: the whole window one colour,
 * the quarter that is bottom left in OpenGL's own coordinates another.
 * Upside down, mirrored or with red and blue swapped, the picture on
 * the screen is not that. Started as "sdltest surface" it draws the
 * same picture without OpenGL, into the window's surface, as a 2D game
 * does with SDL_FillRect.
 *
 * It writes each event SDL gives it on its output, which reaches the
 * serial port, with SDL's own names for keys, and answers a few keys
 * as a game would: C holds the pointer (relative mouse mode), R gives
 * it back, F11 is the whole screen and back. F2 opens a chat box as
 * Luanti's does: SDL's text is off while the game is played, the box
 * turns it on after the first event that reaches it, and until then a
 * key is a character by its key code; the box is opened in a slow
 * frame - the keys typed meanwhile all come in the next one. Enter
 * says what the box got. It ends when its window
 * is closed - three seconds after, as a game that saves its world
 * first, longer than the desktop waits for a program that does not
 * answer.
 */

#include <SDL.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_SCISSOR_TEST     0x0C11
#define GL_RENDERER         0x1F01
#define GL_VERSION          0x1F02

/* t_sdl's colours: no two channels alike, so a swap shows */
#define GROUND_R 0x20
#define GROUND_G 0x60
#define GROUND_B 0xA0
#define CORNER_R 0xE0
#define CORNER_G 0x40
#define CORNER_B 0x10

#define WIDTH  320
#define HEIGHT 200

typedef void (*CLEARCOLOR)(float, float, float, float);
typedef void (*CLEAR)(unsigned);
typedef void (*SCISSOR)(int, int, int, int);
typedef void (*ENABLE)(unsigned);
typedef void (*VIEWPORT)(int, int, int, int);
typedef const unsigned char *(*GETSTRING)(unsigned);
typedef unsigned (*GETERROR)(void);

static CLEARCOLOR glClearColor_;
static CLEAR glClear_;
static SCISSOR glScissor_;
static ENABLE glEnable_, glDisable_;
static VIEWPORT glViewport_;
static GETSTRING glGetString_;
static GETERROR glGetError_;

static int surface_mode;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("[sdltest] ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static void *gl(const char *name)
{
    void *f = SDL_GL_GetProcAddress(name);
    if (!f)
        say("no %s", name);
    return f;
}

static void draw_gl(SDL_Window *win)
{
    int w, h;
    SDL_GL_GetDrawableSize(win, &w, &h);
    glViewport_(0, 0, w, h);
    glDisable_(GL_SCISSOR_TEST);
    glClearColor_(GROUND_R / 255.f, GROUND_G / 255.f, GROUND_B / 255.f, 1.f);
    glClear_(GL_COLOR_BUFFER_BIT);
    glEnable_(GL_SCISSOR_TEST);
    glScissor_(0, 0, w / 2, h / 2);
    glClearColor_(CORNER_R / 255.f, CORNER_G / 255.f, CORNER_B / 255.f, 1.f);
    glClear_(GL_COLOR_BUFFER_BIT);
    SDL_GL_SwapWindow(win);
    say("drawn %d %d error %u", w, h, glGetError_());
}

/* The same picture without OpenGL: the bottom left quarter is the
   surface's bottom left, its rows counted from the top */
static void draw_surface(SDL_Window *win)
{
    SDL_Surface *s = SDL_GetWindowSurface(win);
    if (!s) {
        say("no surface: %s", SDL_GetError());
        return;
    }
    SDL_Rect corner = { 0, s->h - s->h / 2, s->w / 2, s->h / 2 };
    int bad = SDL_FillRect(s, NULL, SDL_MapRGB(s->format, GROUND_R, GROUND_G, GROUND_B));
    bad |= SDL_FillRect(s, &corner, SDL_MapRGB(s->format, CORNER_R, CORNER_G, CORNER_B));
    bad |= SDL_UpdateWindowSurface(win);
    say("drawn %d %d error %u", s->w, s->h, bad ? 1u : 0u);
}

static void draw(SDL_Window *win)
{
    if (surface_mode)
        draw_surface(win);
    else
        draw_gl(win);
}

static const char *window_event(Uint8 e)
{
    switch (e) {
    case SDL_WINDOWEVENT_ENTER: return "enter";
    case SDL_WINDOWEVENT_LEAVE: return "leave";
    case SDL_WINDOWEVENT_FOCUS_GAINED: return "focus 1";
    case SDL_WINDOWEVENT_FOCUS_LOST: return "focus 0";
    case SDL_WINDOWEVENT_CLOSE: return "close";
    default: return NULL;
    }
}

int main(int argc, char **argv)
{
    surface_mode = argc > 1 && strcmp(argv[1], "surface") == 0;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_EVENTS |
                 SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER) != 0) {
        say("done 1 (no SDL_Init: %s)", SDL_GetError());
        return 1;
    }
    SDL_version v;
    SDL_GetVersion(&v);
    say("version %d.%d.%d driver %s", v.major, v.minor, v.patch,
        SDL_GetCurrentVideoDriver());

    SDL_DisplayMode mode;
    if (SDL_GetDesktopDisplayMode(0, &mode) != 0) {
        say("done 1 (no display: %s)", SDL_GetError());
        return 1;
    }
    say("display %dx%d %s", mode.w, mode.h, SDL_GetPixelFormatName(mode.format));

    Uint32 flags = SDL_WINDOW_RESIZABLE;
    if (!surface_mode) {
        /* Luanti's "opengl3": 3.2 with the compatibility profile */
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                            SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        flags |= SDL_WINDOW_OPENGL;
    }
    SDL_Window *win = SDL_CreateWindow("sdltest", SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED, WIDTH, HEIGHT,
                                       flags);
    if (!win) {
        say("done 1 (no window: %s)", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    if (!surface_mode) {
        SDL_GLContext ctx = SDL_GL_CreateContext(win);
        if (!ctx) {
            say("done 1 (no context: %s)", SDL_GetError());
            SDL_Quit();
            return 1;
        }
        SDL_GL_SetSwapInterval(1);
        glClearColor_ = (CLEARCOLOR)gl("glClearColor");
        glClear_ = (CLEAR)gl("glClear");
        glScissor_ = (SCISSOR)gl("glScissor");
        glEnable_ = (ENABLE)gl("glEnable");
        glDisable_ = (ENABLE)gl("glDisable");
        glViewport_ = (VIEWPORT)gl("glViewport");
        glGetString_ = (GETSTRING)gl("glGetString");
        glGetError_ = (GETERROR)gl("glGetError");
        if (!glClearColor_ || !glClear_ || !glScissor_ || !glEnable_ ||
            !glDisable_ || !glViewport_ || !glGetString_ || !glGetError_) {
            say("done 1 (no OpenGL functions)");
            SDL_Quit();
            return 1;
        }
        say("renderer %s", glGetString_(GL_RENDERER));
        say("gl %s", glGetString_(GL_VERSION));
        int major = 0, minor = 0, profile = 0, depth = 0, stencil = 0;
        SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &major);
        SDL_GL_GetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, &minor);
        SDL_GL_GetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, &profile);
        SDL_GL_GetAttribute(SDL_GL_DEPTH_SIZE, &depth);
        SDL_GL_GetAttribute(SDL_GL_STENCIL_SIZE, &stencil);
        say("context %d.%d profile %s depth %d stencil %d", major, minor,
            profile == SDL_GL_CONTEXT_PROFILE_COMPATIBILITY ? "compatibility" :
            profile == SDL_GL_CONTEXT_PROFILE_CORE ? "core" : "other",
            depth, stencil);
    }

    /* the clipboard is the desktop's: what goes in comes back out */
    SDL_SetClipboardText("sdltest clipboard 42");
    char *clip = SDL_GetClipboardText();
    say("clipboard %s", clip && clip[0] ? clip : "(none)");
    SDL_free(clip);

    SDL_StartTextInput();
    int w, h;
    SDL_GetWindowSize(win, &w, &h);
    SDL_PumpEvents();
    say("ready %d %d focused %d", w, h,
        (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS) ? 1 : 0);
    draw(win);

    Uint32 start = SDL_GetTicks();
    long frames = 1;
    int dirty = 0, running = 1;
    char box[64];
    int box_open = 0, box_len = 0;
    while (running) {
        SDL_Event e;
        if (!SDL_WaitEventTimeout(&e, 500))
            continue;
        do {
            int box_was_open = box_open;
            switch (e.type) {
            case SDL_KEYDOWN:
            case SDL_KEYUP:
                say("key %s %d %s %s mod 0x%x", e.type == SDL_KEYDOWN ? "down" : "up",
                    e.key.keysym.scancode, SDL_GetKeyName(e.key.keysym.sym),
                    e.key.repeat ? "again" : "first", e.key.keysym.mod);
                if (e.type == SDL_KEYUP && e.key.keysym.sym == SDLK_F2 && !box_open) {
                    /* the game's frame that draws the box, slow as one
                       drawn by llvmpipe can be */
                    SDL_StopTextInput();
                    box_open = 1;
                    box_len = 0;
                    say("box open");
                    SDL_Delay(3000);
                    break;
                }
                if (e.type != SDL_KEYDOWN || e.key.repeat)
                    break;
                if (box_open) {
                    if (e.key.keysym.sym == SDLK_RETURN) {
                        box[box_len] = '\0';
                        say("box: %s", box);
                        box_open = 0;
                        SDL_StartTextInput();
                    } else if (!SDL_IsTextInputActive() &&
                               e.key.keysym.sym >= ' ' && e.key.keysym.sym < 0x7F &&
                               box_len < (int)sizeof box - 1) {
                        box[box_len++] = (char)e.key.keysym.sym;
                    }
                    break;
                }
                if (e.key.keysym.sym == SDLK_c) {
                    int r = SDL_SetRelativeMouseMode(SDL_TRUE);
                    say("relative %d %d", r, SDL_GetRelativeMouseMode());
                } else if (e.key.keysym.sym == SDLK_r) {
                    SDL_SetRelativeMouseMode(SDL_FALSE);
                    say("relative off %d", SDL_GetRelativeMouseMode());
                } else if (e.key.keysym.sym == SDLK_F11) {
                    int full = !(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN_DESKTOP);
                    SDL_SetWindowFullscreen(win, full ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                    say("fullscreen %d", (SDL_GetWindowFlags(win) &
                                          SDL_WINDOW_FULLSCREEN_DESKTOP) ? 1 : 0);
                }
                break;
            case SDL_TEXTINPUT:
                say("text %s", e.text.text);
                if (box_open) {
                    size_t n = strlen(e.text.text);
                    if (box_len + n < sizeof box) {
                        memcpy(box + box_len, e.text.text, n);
                        box_len += (int)n;
                    }
                }
                break;
            case SDL_MOUSEMOTION:
                if (SDL_GetRelativeMouseMode())
                    say("moved %d %d", e.motion.xrel, e.motion.yrel);
                else
                    say("motion %d %d", e.motion.x, e.motion.y);
                break;
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP:
                say("button %d %s at %d %d", e.button.button,
                    e.type == SDL_MOUSEBUTTONDOWN ? "down" : "up",
                    e.button.x, e.button.y);
                break;
            case SDL_MOUSEWHEEL:
                say("wheel %d %d", e.wheel.x, e.wheel.y);
                break;
            case SDL_WINDOWEVENT:
                if (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                    say("size %d %d", e.window.data1, e.window.data2);
                    dirty = 1;
                } else if (window_event(e.window.event)) {
                    say("%s", window_event(e.window.event));
                }
                break;
            case SDL_QUIT:
                say("quit");
                running = 0;
                break;
            }
            /* as Irrlicht does after each event: a box that has the
               keys gets SDL's text */
            if (box_was_open && box_open && !SDL_IsTextInputActive())
                SDL_StartTextInput();
        } while (SDL_PollEvent(&e));
        if (dirty && running) {
            dirty = 0;
            draw(win);
            frames++;
        }
    }
    say("frames %ld in %.1f s", frames, (SDL_GetTicks() - start) / 1000.0);
    say("saving");
    SDL_Delay(3000);
    say("saved");

    SDL_DestroyWindow(win);
    SDL_Quit();
    say("done 0");
    return 0;
}
