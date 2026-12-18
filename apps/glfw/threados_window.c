/* GLFW on ThreadOS: windows, their events and their pictures
 * (apps/glfw; threados_platform.h says what the platform is)
 */

#include "internal.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "usys64.h"

/* The desktop takes this many pixels in one win_blit32 */
#define BLIT_MAX 1024

/* How long a wait for events sleeps between looks: the desktop's
   events are polled, not waited for */
#define WAIT_NS 4000000L

static int inputFlags(int cursorMode)
{
    int flags = WIN_INPUT_KEYS | WIN_INPUT_POINTER;
    if (cursorMode == GLFW_CURSOR_DISABLED)
        flags |= WIN_INPUT_CAPTURE;
    return flags;
}

static int translateMods(int held)
{
    int mods = 0;
    if (held & WEV_MOD_SHIFT)
        mods |= GLFW_MOD_SHIFT;
    if (held & WEV_MOD_CTRL)
        mods |= GLFW_MOD_CONTROL;
    if (held & WEV_MOD_ALT)
        mods |= GLFW_MOD_ALT;
    return mods;
}

static int translateKey(int usage)
{
    if (usage < 0 || usage >= GLFW_THREADOS_USAGES)
        return GLFW_KEY_UNKNOWN;
    return _glfw.threados.keycodes[usage];
}

static void sleepAWhile(void)
{
    struct timespec ts = { 0, WAIT_NS };
    nanosleep(&ts, NULL);
}

/* A character comes as the bytes of its UTF-8, one WEV_KEY each (the
   Polish letters as two) */
static void inputCharByte(_GLFWwindow* window, unsigned byte, int mods)
{
    _GLFWwindowThreadOS* tw = &window->threados;
    const int plain = !(mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT));

    if (byte < 0x80)
    {
        tw->utf8Left = 0;
        _glfwInputChar(window, byte, mods, plain);
        return;
    }

    if ((byte & 0xC0) == 0x80)
    {
        if (tw->utf8Left <= 0)
            return;
        tw->utf8 = (tw->utf8 << 6) | (byte & 0x3F);
        if (--tw->utf8Left == 0)
            _glfwInputChar(window, tw->utf8, mods, plain);
        return;
    }

    if ((byte & 0xE0) == 0xC0)
    {
        tw->utf8 = byte & 0x1F;
        tw->utf8Left = 1;
    }
    else if ((byte & 0xF0) == 0xE0)
    {
        tw->utf8 = byte & 0x0F;
        tw->utf8Left = 2;
    }
    else if ((byte & 0xF8) == 0xF0)
    {
        tw->utf8 = byte & 0x07;
        tw->utf8Left = 3;
    }
    else
        tw->utf8Left = 0;
}

static void inputSize(_GLFWwindow* window, int width, int height)
{
    if (width <= 0 || height <= 0)
        return;
    if (window->threados.width == width && window->threados.height == height)
        return;

    window->threados.width = width;
    window->threados.height = height;

    /* OSMesa draws into a buffer of the size the window had when the
       context was made current, and makes a new one only then: made
       current again now, the next frame - drawn in the callbacks below
       as often as not - is drawn at the new size. A context current on
       another thread is that thread's to make current; its swap does it
       (swapBuffersThreadOS), a frame late. */
    if (window->context.client != GLFW_NO_API &&
        _glfwPlatformGetTls(&_glfw.contextSlot) == window)
    {
        window->context.makeCurrent(window);
    }

    _glfwInputFramebufferSize(window, width, height);
    _glfwInputWindowSize(window, width, height);
    _glfwInputWindowDamage(window);
}

static void inputCursor(_GLFWwindow* window, double x, double y)
{
    if (!window->threados.hovered)
    {
        window->threados.hovered = GLFW_TRUE;
        _glfwInputCursorEnter(window, GLFW_TRUE);
    }
    window->threados.cursorX = x;
    window->threados.cursorY = y;
    if (window->cursorMode != GLFW_CURSOR_DISABLED)
        _glfwInputCursorPos(window, x, y);
}

/* Returns whether there was an event */
static GLFWbool processEvent(_GLFWwindow* window, const struct win_event* ev)
{
    switch (ev->type)
    {
        case WEV_KEYDOWN:
        case WEV_KEYUP:
        {
            const int key = translateKey(ev->val);
            _glfwInputKey(window, key, ev->val,
                          ev->type == WEV_KEYDOWN ? GLFW_PRESS : GLFW_RELEASE,
                          translateMods(ev->x));
            break;
        }

        case WEV_KEY:
            inputCharByte(window, (unsigned) ev->val & 0xFF,
                          translateMods(ev->x));
            break;

        case WEV_MOVE:
            inputCursor(window, ev->x, ev->y);
            break;

        case WEV_BUTTON:
        {
            int button;
            switch (ev->val & 7)
            {
                case 1: button = GLFW_MOUSE_BUTTON_LEFT; break;
                case 2: button = GLFW_MOUSE_BUTTON_RIGHT; break;
                case 4: button = GLFW_MOUSE_BUTTON_MIDDLE; break;
                default: return GLFW_TRUE;
            }
            /* a held pointer's button is at the window's middle, where
               the pointer is kept: its own place means nothing */
            if (window->cursorMode != GLFW_CURSOR_DISABLED)
                inputCursor(window, ev->x, ev->y);
            _glfwInputMouseClick(window, button,
                                 (ev->val & WEV_BUTTON_DOWN) ? GLFW_PRESS
                                                             : GLFW_RELEASE,
                                 translateMods(ev->val & ~0xFF));
            break;
        }

        case WEV_LEAVE:
            if (window->threados.hovered)
            {
                window->threados.hovered = GLFW_FALSE;
                _glfwInputCursorEnter(window, GLFW_FALSE);
            }
            break;

        case WEV_MOTION:
            /* the held pointer moves the virtual one GLFW keeps for a
               disabled cursor, by what the hand did */
            if (window->cursorMode == GLFW_CURSOR_DISABLED)
            {
                _glfwInputCursorPos(window,
                                    window->virtualCursorPosX + ev->x,
                                    window->virtualCursorPosY + ev->y);
            }
            break;

        case WEV_SCROLL:
            _glfwInputScroll(window, 0.0, (double) ev->val);
            break;

        case WEV_FOCUS:
            if (!!ev->val != window->threados.focused)
            {
                window->threados.focused = !!ev->val;
                _glfwInputWindowFocus(window, window->threados.focused);
            }
            break;

        case WEV_SIZE:
            inputSize(window, ev->x, ev->y);
            break;

        case WEV_CLOSE:
            _glfwInputWindowCloseRequest(window);
            break;

        default:
            /* clicks, drags and the rest are the desktop's way of
               telling a program that knows nothing of WEV_BUTTON */
            break;
    }

    return GLFW_TRUE;
}

/* Returns whether any window had an event */
static GLFWbool pollAll(void)
{
    GLFWbool any = GLFW_FALSE;
    _GLFWwindow* window;

    for (window = _glfw.windowListHead;  window;  )
    {
        /* a callback may destroy the window it was called for */
        _GLFWwindow* next = window->next;
        struct win_event ev;

        while (window->threados.win >= 0 &&
               win_poll(window->threados.win, &ev) == 1)
        {
            any = GLFW_TRUE;
            processEvent(window, &ev);
            if (!_glfw.initialized)
                return any;
        }

        window = next;
    }

    return any;
}

/* The picture OSMesa drew: RGBA bytes, the bottom row first (OSMesa's
   default, GL's own order). The window takes 0x00RRGGBB, the top row
   first, BLIT_MAX pixels at a time. */
static void copyToWindow(_GLFWwindow* window)
{
    _GLFWwindowThreadOS* tw = &window->threados;
    const unsigned char* pixels = window->context.osmesa.buffer;
    const int fbw = window->context.osmesa.width;
    const int fbh = window->context.osmesa.height;
    const int w = _glfw_min(fbw, tw->width);
    const int h = _glfw_min(fbh, tw->height);
    int y;

    if (!pixels || tw->win < 0 || w <= 0 || h <= 0)
        return;

    if (tw->rowLength < w)
    {
        uint32_t* row = _glfw_realloc(tw->row, sizeof(uint32_t) * w);
        if (!row)
            return;
        tw->row = row;
        tw->rowLength = w;
    }

    for (y = 0;  y < h;  y++)
    {
        const unsigned char* src = pixels + (size_t) (fbh - 1 - y) * fbw * 4;
        int x;

        for (x = 0;  x < w;  x++)
        {
            tw->row[x] = ((uint32_t) src[x * 4] << 16) |
                         ((uint32_t) src[x * 4 + 1] << 8) |
                         (uint32_t) src[x * 4 + 2];
        }
        for (x = 0;  x < w;  x += BLIT_MAX)
            win_blit32(tw->win, x, y, _glfw_min(BLIT_MAX, w - x), 1, tw->row + x);
    }
}

static void swapBuffersThreadOS(_GLFWwindow* window)
{
    static void (GLAPIENTRY * finish)(void);

    if (!finish)
        finish = (void (GLAPIENTRY *)(void)) window->context.getProcAddress("glFinish");
    /* OSMesa puts the picture in the program's buffer when GL is done
       with it */
    if (finish)
        finish();

    copyToWindow(window);

    /* The window's size changed under the picture, and the context is
       current here but was not when the size came (inputSize) */
    if ((window->context.osmesa.width != window->threados.width ||
         window->context.osmesa.height != window->threados.height) &&
        _glfwPlatformGetTls(&_glfw.contextSlot) == window)
    {
        window->context.makeCurrent(window);
    }
}

static void swapIntervalThreadOS(int interval)
{
    /* nothing waits for the screen here */
}

static GLFWbool createContext(_GLFWwindow* window,
                              const _GLFWctxconfig* ctxconfig,
                              const _GLFWfbconfig* fbconfig)
{
    _GLFWctxconfig config = *ctxconfig;

    /* OSMesa has no way to ask for a forward-compatible context; a core
       profile is one already - nothing deprecated is left in it - and
       a core profile with the flag is what Minecraft asks for */
    if (config.forward && config.profile == GLFW_OPENGL_CORE_PROFILE)
        config.forward = GLFW_FALSE;

    if (!_glfwInitOSMesa())
        return GLFW_FALSE;
    if (!_glfwCreateContextOSMesa(window, &config, fbconfig))
        return GLFW_FALSE;

    window->context.swapBuffers = swapBuffersThreadOS;
    window->context.swapInterval = swapIntervalThreadOS;
    return GLFW_TRUE;
}


//////////////////////////////////////////////////////////////////////////
//////                       GLFW platform API                      //////
//////////////////////////////////////////////////////////////////////////

GLFWbool _glfwCreateWindowThreadOS(_GLFWwindow* window,
                                   const _GLFWwndconfig* wndconfig,
                                   const _GLFWctxconfig* ctxconfig,
                                   const _GLFWfbconfig* fbconfig)
{
    _GLFWwindowThreadOS* tw = &window->threados;
    int64_t win;

    tw->win = -1;
    tw->width = wndconfig->width;
    tw->height = wndconfig->height;
    tw->cursorMode = GLFW_CURSOR_NORMAL;

    win = win_create(wndconfig->width, wndconfig->height, wndconfig->title);
    if (win < 0)
    {
        _glfwInputError(GLFW_PLATFORM_ERROR,
                        "ThreadOS: The desktop made no window");
        return GLFW_FALSE;
    }
    tw->win = (int) win;
    win_truecolour(tw->win);

    if (ctxconfig->client != GLFW_NO_API)
    {
        if (ctxconfig->source == GLFW_NATIVE_CONTEXT_API ||
            ctxconfig->source == GLFW_OSMESA_CONTEXT_API)
        {
            if (!createContext(window, ctxconfig, fbconfig))
                return GLFW_FALSE;
        }
        else
        {
            _glfwInputError(GLFW_API_UNAVAILABLE,
                            "ThreadOS: Only OSMesa contexts are available");
            return GLFW_FALSE;
        }

        if (!_glfwRefreshContextAttribs(window, ctxconfig))
            return GLFW_FALSE;
    }

    /* Keys as keys, the pointer as it moves: and the desktop tells the
       window at once whether it has the keys (WEV_FOCUS) */
    win_input(tw->win, inputFlags(tw->cursorMode));

    if (window->monitor)
        _glfwSetWindowMonitorThreadOS(window, window->monitor, 0, 0,
                                      wndconfig->width, wndconfig->height,
                                      GLFW_DONT_CARE);

    pollAll();
    return GLFW_TRUE;
}

void _glfwDestroyWindowThreadOS(_GLFWwindow* window)
{
    if (window->monitor && window->monitor->window == window)
        _glfwInputMonitorWindow(window->monitor, NULL);

    if (window->context.destroy)
        window->context.destroy(window);

    /* The desktop has no call that ends a window sooner than its
       program: the window stays until the program ends, and hears no
       more from it */
    if (window->threados.win >= 0)
    {
        win_input(window->threados.win, 0);
        window->threados.win = -1;
    }

    _glfw_free(window->threados.row);
    window->threados.row = NULL;
    window->threados.rowLength = 0;
}

void _glfwSetWindowTitleThreadOS(_GLFWwindow* window, const char* title)
{
    win_title(window->threados.win, title);
}

void _glfwSetWindowIconThreadOS(_GLFWwindow* window,
                                int count, const GLFWimage* images)
{
    /* a window's icon is its program's, from its package */
}

/* The whole screen is the desktop's to give (win_full); the size it
   gives comes as WEV_SIZE, as any other */
void _glfwSetWindowMonitorThreadOS(_GLFWwindow* window,
                                   _GLFWmonitor* monitor,
                                   int xpos, int ypos,
                                   int width, int height,
                                   int refreshRate)
{
    if (window->monitor != monitor)
    {
        if (window->monitor && window->monitor->window == window)
            _glfwInputMonitorWindow(window->monitor, NULL);
        _glfwInputWindowMonitor(window, monitor);
        if (monitor)
            _glfwInputMonitorWindow(monitor, window);
    }

    if (!!monitor != window->threados.fullscreen &&
        win_full(window->threados.win, monitor != NULL) == 0)
    {
        window->threados.fullscreen = monitor != NULL;
    }

    pollAll();
}

/* The desktop places windows; a program does not see where */
void _glfwGetWindowPosThreadOS(_GLFWwindow* window, int* xpos, int* ypos)
{
    if (xpos)
        *xpos = 0;
    if (ypos)
        *ypos = 0;
}

void _glfwSetWindowPosThreadOS(_GLFWwindow* window, int xpos, int ypos)
{
}

void _glfwGetWindowSizeThreadOS(_GLFWwindow* window, int* width, int* height)
{
    if (width)
        *width = window->threados.width;
    if (height)
        *height = window->threados.height;
}

/* The person sizes a window, with its edges and its buttons: a program
   cannot, and is told the size it has */
void _glfwSetWindowSizeThreadOS(_GLFWwindow* window, int width, int height)
{
}

void _glfwSetWindowSizeLimitsThreadOS(_GLFWwindow* window,
                                      int minwidth, int minheight,
                                      int maxwidth, int maxheight)
{
}

void _glfwSetWindowAspectRatioThreadOS(_GLFWwindow* window, int n, int d)
{
}

void _glfwGetFramebufferSizeThreadOS(_GLFWwindow* window, int* width, int* height)
{
    _glfwGetWindowSizeThreadOS(window, width, height);
}

void _glfwGetWindowFrameSizeThreadOS(_GLFWwindow* window,
                                     int* left, int* top,
                                     int* right, int* bottom)
{
    if (left)
        *left = 0;
    if (top)
        *top = 0;
    if (right)
        *right = 0;
    if (bottom)
        *bottom = 0;
}

void _glfwGetWindowContentScaleThreadOS(_GLFWwindow* window,
                                        float* xscale, float* yscale)
{
    if (xscale)
        *xscale = 1.f;
    if (yscale)
        *yscale = 1.f;
}

void _glfwIconifyWindowThreadOS(_GLFWwindow* window)
{
}

void _glfwRestoreWindowThreadOS(_GLFWwindow* window)
{
    if (window->monitor)
        _glfwSetWindowMonitorThreadOS(window, NULL, 0, 0, 0, 0, 0);
}

void _glfwMaximizeWindowThreadOS(_GLFWwindow* window)
{
}

GLFWbool _glfwWindowMaximizedThreadOS(_GLFWwindow* window)
{
    return GLFW_FALSE;
}

GLFWbool _glfwWindowHoveredThreadOS(_GLFWwindow* window)
{
    return window->threados.hovered;
}

GLFWbool _glfwFramebufferTransparentThreadOS(_GLFWwindow* window)
{
    return GLFW_FALSE;
}

void _glfwSetWindowResizableThreadOS(_GLFWwindow* window, GLFWbool enabled)
{
}

void _glfwSetWindowDecoratedThreadOS(_GLFWwindow* window, GLFWbool enabled)
{
}

void _glfwSetWindowFloatingThreadOS(_GLFWwindow* window, GLFWbool enabled)
{
}

void _glfwSetWindowMousePassthroughThreadOS(_GLFWwindow* window, GLFWbool enabled)
{
}

float _glfwGetWindowOpacityThreadOS(_GLFWwindow* window)
{
    return 1.f;
}

void _glfwSetWindowOpacityThreadOS(_GLFWwindow* window, float opacity)
{
}

/* A held pointer's movement is the mouse's own counts, always */
void _glfwSetRawMouseMotionThreadOS(_GLFWwindow *window, GLFWbool enabled)
{
}

GLFWbool _glfwRawMouseMotionSupportedThreadOS(void)
{
    return GLFW_TRUE;
}

/* A window is on the screen from the moment it is made until it ends */
void _glfwShowWindowThreadOS(_GLFWwindow* window)
{
}

void _glfwRequestWindowAttentionThreadOS(_GLFWwindow* window)
{
}

void _glfwHideWindowThreadOS(_GLFWwindow* window)
{
}

void _glfwFocusWindowThreadOS(_GLFWwindow* window)
{
}

GLFWbool _glfwWindowFocusedThreadOS(_GLFWwindow* window)
{
    return window->threados.focused;
}

GLFWbool _glfwWindowIconifiedThreadOS(_GLFWwindow* window)
{
    return GLFW_FALSE;
}

GLFWbool _glfwWindowVisibleThreadOS(_GLFWwindow* window)
{
    return GLFW_TRUE;
}

void _glfwPollEventsThreadOS(void)
{
    pollAll();
}

void _glfwWaitEventsThreadOS(void)
{
    while (!pollAll())
    {
        if (__atomic_exchange_n(&_glfw.threados.emptyEvent, 0, __ATOMIC_ACQ_REL))
            return;
        sleepAWhile();
    }
}

void _glfwWaitEventsTimeoutThreadOS(double timeout)
{
    const double end = _glfwPlatformGetTimerValue() /
                       (double) _glfwPlatformGetTimerFrequency() + timeout;

    while (!pollAll())
    {
        if (__atomic_exchange_n(&_glfw.threados.emptyEvent, 0, __ATOMIC_ACQ_REL))
            return;
        if (_glfwPlatformGetTimerValue() /
            (double) _glfwPlatformGetTimerFrequency() >= end)
            return;
        sleepAWhile();
    }
}

void _glfwPostEmptyEventThreadOS(void)
{
    __atomic_store_n(&_glfw.threados.emptyEvent, 1, __ATOMIC_RELEASE);
}

void _glfwGetCursorPosThreadOS(_GLFWwindow* window, double* xpos, double* ypos)
{
    if (xpos)
        *xpos = window->threados.cursorX;
    if (ypos)
        *ypos = window->threados.cursorY;
}

/* The pointer is the person's: a program does not move it. Where it is
   asked to be is where the program will be told it is until it moves -
   and a held pointer comes back in the window's middle. */
void _glfwSetCursorPosThreadOS(_GLFWwindow* window, double x, double y)
{
    window->threados.cursorX = x;
    window->threados.cursorY = y;
}

/* A disabled cursor is the held pointer: not drawn, kept in the window,
   its movement told as WEV_MOTION while the window has the keys. A
   hidden one is drawn all the same - the desktop draws the one arrow. */
void _glfwSetCursorModeThreadOS(_GLFWwindow* window, int mode)
{
    window->threados.cursorMode = mode;
    if (window->threados.win >= 0)
        win_input(window->threados.win, inputFlags(mode));
}

/* The desktop draws one arrow for every window */
GLFWbool _glfwCreateCursorThreadOS(_GLFWcursor* cursor,
                                   const GLFWimage* image,
                                   int xhot, int yhot)
{
    return GLFW_TRUE;
}

GLFWbool _glfwCreateStandardCursorThreadOS(_GLFWcursor* cursor, int shape)
{
    return GLFW_TRUE;
}

void _glfwDestroyCursorThreadOS(_GLFWcursor* cursor)
{
}

void _glfwSetCursorThreadOS(_GLFWwindow* window, _GLFWcursor* cursor)
{
}
