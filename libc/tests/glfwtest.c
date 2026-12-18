/* glfwtest: a GLFW program as a game is one (scripts/tests/t_glfw.py).
 *
 * It asks for what Minecraft asks for - a 3.3 core profile, forward
 * compatible - finds OpenGL's functions through glfwGetProcAddress as
 * LWJGL does, and draws a picture whose every pixel t_glfw can work
 * out: the whole window one colour, the quarter that is bottom left
 * in OpenGL's own coordinates another. Upside down, mirrored or with
 * red and blue swapped, the picture on the screen is not that.
 *
 * It writes each callback GLFW makes on its output, which reaches the
 * serial port, with GLFW's own numbers for keys and buttons, and
 * answers a few keys as a game would: C holds the pointer (the cursor
 * disabled), R gives it back, F11 is the whole screen and back. It
 * ends when its window is closed.
 */

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <stdarg.h>
#include <stdio.h>

#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_SCISSOR_TEST     0x0C11
#define GL_RENDERER         0x1F01
#define GL_VERSION          0x1F02

/* t_glfw's colours: no two channels alike, so a swap shows */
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

static int dirty = 1;
static int fullscreen;
static int saved_w = WIDTH, saved_h = HEIGHT;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("[glfwtest] ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static void on_error(int code, const char *text)
{
    say("error 0x%x %s", code, text);
}

static void *gl(const char *name)
{
    void *f = (void *)glfwGetProcAddress(name);
    if (!f)
        say("no %s", name);
    return f;
}

static void draw(GLFWwindow *win)
{
    int w, h;
    glfwGetFramebufferSize(win, &w, &h);
    glViewport_(0, 0, w, h);
    glDisable_(GL_SCISSOR_TEST);
    glClearColor_(GROUND_R / 255.f, GROUND_G / 255.f, GROUND_B / 255.f, 1.f);
    glClear_(GL_COLOR_BUFFER_BIT);
    glEnable_(GL_SCISSOR_TEST);
    glScissor_(0, 0, w / 2, h / 2);
    glClearColor_(CORNER_R / 255.f, CORNER_G / 255.f, CORNER_B / 255.f, 1.f);
    glClear_(GL_COLOR_BUFFER_BIT);
    glfwSwapBuffers(win);
    unsigned err = glGetError_();
    say("drawn %d %d error %u", w, h, err);
}

static void on_key(GLFWwindow *win, int key, int scancode, int action, int mods)
{
    say("key %d %d %d %d", key, scancode, action, mods);
    if (action != GLFW_PRESS)
        return;
    if (key == GLFW_KEY_C) {
        glfwSetInputMode(win, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
        say("cursor disabled %d",
            glfwGetInputMode(win, GLFW_CURSOR) == GLFW_CURSOR_DISABLED);
    } else if (key == GLFW_KEY_R) {
        glfwSetInputMode(win, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
        say("cursor normal");
    } else if (key == GLFW_KEY_F11) {
        if (!fullscreen) {
            GLFWmonitor *mon = glfwGetPrimaryMonitor();
            const GLFWvidmode *mode = glfwGetVideoMode(mon);
            glfwGetWindowSize(win, &saved_w, &saved_h);
            glfwSetWindowMonitor(win, mon, 0, 0, mode->width, mode->height,
                                 mode->refreshRate);
        } else {
            glfwSetWindowMonitor(win, NULL, 0, 0, saved_w, saved_h, 0);
        }
        fullscreen = glfwGetWindowMonitor(win) != NULL;
        say("fullscreen %d", fullscreen);
    }
}

static void on_char(GLFWwindow *win, unsigned cp)
{
    (void)win;
    say("char %u", cp);
}

static void on_cursor(GLFWwindow *win, double x, double y)
{
    (void)win;
    say("cursor %d %d", (int)x, (int)y);
}

static void on_enter(GLFWwindow *win, int entered)
{
    (void)win;
    say("enter %d", entered);
}

static void on_button(GLFWwindow *win, int button, int action, int mods)
{
    double x, y;
    glfwGetCursorPos(win, &x, &y);
    say("button %d %d %d at %d %d", button, action, mods, (int)x, (int)y);
}

static void on_scroll(GLFWwindow *win, double dx, double dy)
{
    (void)win;
    say("scroll %d %d", (int)dx, (int)dy);
}

static void on_focus(GLFWwindow *win, int focused)
{
    (void)win;
    say("focus %d", focused);
}

static void on_size(GLFWwindow *win, int w, int h)
{
    (void)win;
    say("size %d %d", w, h);
    dirty = 1;
}

static void on_close(GLFWwindow *win)
{
    (void)win;
    say("close");
}

int main(void)
{
    glfwSetErrorCallback(on_error);
    if (!glfwInit()) {
        say("done 1 (no glfwInit)");
        return 1;
    }
    say("version %s", glfwGetVersionString());

    GLFWmonitor *mon = glfwGetPrimaryMonitor();
    const GLFWvidmode *mode = mon ? glfwGetVideoMode(mon) : NULL;
    if (!mode) {
        say("done 1 (no monitor)");
        return 1;
    }
    say("monitor %s %dx%d %d-%d-%d %d Hz", glfwGetMonitorName(mon),
        mode->width, mode->height, mode->redBits, mode->greenBits,
        mode->blueBits, mode->refreshRate);

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    GLFWwindow *win = glfwCreateWindow(WIDTH, HEIGHT, "glfwtest", NULL, NULL);
    if (!win) {
        say("done 1 (no window)");
        glfwTerminate();
        return 1;
    }
    glfwMakeContextCurrent(win);
    glfwSwapInterval(1);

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
        glfwTerminate();
        return 1;
    }
    say("renderer %s", glGetString_(GL_RENDERER));
    say("gl %s", glGetString_(GL_VERSION));
    say("context %d.%d profile %s forward %d",
        glfwGetWindowAttrib(win, GLFW_CONTEXT_VERSION_MAJOR),
        glfwGetWindowAttrib(win, GLFW_CONTEXT_VERSION_MINOR),
        glfwGetWindowAttrib(win, GLFW_OPENGL_PROFILE) ==
            GLFW_OPENGL_CORE_PROFILE ? "core" : "other",
        glfwGetWindowAttrib(win, GLFW_OPENGL_FORWARD_COMPAT));

    /* the clipboard is the desktop's: what goes in comes back out */
    glfwSetClipboardString(win, "glfwtest clipboard 42");
    const char *clip = glfwGetClipboardString(win);
    say("clipboard %s", clip ? clip : "(none)");

    glfwSetKeyCallback(win, on_key);
    glfwSetCharCallback(win, on_char);
    glfwSetCursorPosCallback(win, on_cursor);
    glfwSetCursorEnterCallback(win, on_enter);
    glfwSetMouseButtonCallback(win, on_button);
    glfwSetScrollCallback(win, on_scroll);
    glfwSetWindowFocusCallback(win, on_focus);
    glfwSetFramebufferSizeCallback(win, on_size);
    glfwSetWindowCloseCallback(win, on_close);

    int w, h;
    glfwGetWindowSize(win, &w, &h);
    say("ready %d %d focused %d", w, h, glfwGetWindowAttrib(win, GLFW_FOCUSED));

    double start = glfwGetTime();
    long frames = 0;
    while (!glfwWindowShouldClose(win)) {
        if (dirty) {
            dirty = 0;
            draw(win);
            frames++;
        }
        glfwWaitEventsTimeout(0.5);
    }
    say("frames %ld in %.1f s", frames, glfwGetTime() - start);

    glfwDestroyWindow(win);
    glfwTerminate();
    say("done 0");
    return 0;
}
