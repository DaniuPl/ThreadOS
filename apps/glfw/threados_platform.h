/* GLFW on ThreadOS: the platform's state (apps/glfw)
 *
 * A window is a ThreadOS desktop window; its pixels come from OSMesa,
 * which is linked into the program (Mesa, apps/mesa), and are copied
 * into the window when the program swaps buffers. Keys, the pointer
 * and the held pointer of a disabled cursor are the window's own input
 * (win_input: WEV_KEYDOWN to WEV_FOCUS).
 *
 * GLFW knows a platform by state macros (platform.h) and by an entry in
 * its table of platforms (platform.c); apps/glfw/patches adds this one
 * to both, under _GLFW_THREADOS.
 */

#define GLFW_THREADOS_WINDOW_STATE          _GLFWwindowThreadOS threados;
#define GLFW_THREADOS_LIBRARY_WINDOW_STATE  _GLFWlibraryThreadOS threados;
#define GLFW_THREADOS_MONITOR_STATE         _GLFWmonitorThreadOS threados;
#define GLFW_THREADOS_CURSOR_STATE

/* The keys a ThreadOS window is told of are HID usages (the keyboard
   page of the USB HID Usage Tables), from every keyboard alike; GLFW's
   scancodes here are those usages */
#define GLFW_THREADOS_USAGES 256

typedef struct _GLFWwindowThreadOS
{
    int         win;            /* the desktop's window number, or -1 */
    int         width, height;  /* the content area, as the desktop says */
    int         fullscreen;
    int         focused;
    int         hovered;
    int         cursorMode;
    double      cursorX, cursorY;
    /* a character's UTF-8 bytes come one WEV_KEY at a time */
    unsigned    utf8;
    int         utf8Left;
    /* a row of the picture in the window's pixels, for the copy */
    uint32_t*   row;
    int         rowLength;
} _GLFWwindowThreadOS;

typedef struct _GLFWmonitorThreadOS
{
    GLFWvidmode mode;
} _GLFWmonitorThreadOS;

typedef struct _GLFWlibraryThreadOS
{
    short       keycodes[GLFW_THREADOS_USAGES];
    short       scancodes[GLFW_KEY_LAST + 1];
    char*       clipboardString;
    /* glfwPostEmptyEvent, from any thread, ends a wait */
    volatile int emptyEvent;
} _GLFWlibraryThreadOS;

GLFWbool _glfwConnectThreadOS(int platformID, _GLFWplatform* platform);
int _glfwInitThreadOS(void);
void _glfwTerminateThreadOS(void);

void _glfwPollMonitorsThreadOS(void);
void _glfwFreeMonitorThreadOS(_GLFWmonitor* monitor);
void _glfwGetMonitorPosThreadOS(_GLFWmonitor* monitor, int* xpos, int* ypos);
void _glfwGetMonitorContentScaleThreadOS(_GLFWmonitor* monitor, float* xscale, float* yscale);
void _glfwGetMonitorWorkareaThreadOS(_GLFWmonitor* monitor, int* xpos, int* ypos, int* width, int* height);
GLFWvidmode* _glfwGetVideoModesThreadOS(_GLFWmonitor* monitor, int* found);
GLFWbool _glfwGetVideoModeThreadOS(_GLFWmonitor* monitor, GLFWvidmode* mode);
GLFWbool _glfwGetGammaRampThreadOS(_GLFWmonitor* monitor, GLFWgammaramp* ramp);
void _glfwSetGammaRampThreadOS(_GLFWmonitor* monitor, const GLFWgammaramp* ramp);

GLFWbool _glfwCreateWindowThreadOS(_GLFWwindow* window, const _GLFWwndconfig* wndconfig, const _GLFWctxconfig* ctxconfig, const _GLFWfbconfig* fbconfig);
void _glfwDestroyWindowThreadOS(_GLFWwindow* window);
void _glfwSetWindowTitleThreadOS(_GLFWwindow* window, const char* title);
void _glfwSetWindowIconThreadOS(_GLFWwindow* window, int count, const GLFWimage* images);
void _glfwSetWindowMonitorThreadOS(_GLFWwindow* window, _GLFWmonitor* monitor, int xpos, int ypos, int width, int height, int refreshRate);
void _glfwGetWindowPosThreadOS(_GLFWwindow* window, int* xpos, int* ypos);
void _glfwSetWindowPosThreadOS(_GLFWwindow* window, int xpos, int ypos);
void _glfwGetWindowSizeThreadOS(_GLFWwindow* window, int* width, int* height);
void _glfwSetWindowSizeThreadOS(_GLFWwindow* window, int width, int height);
void _glfwSetWindowSizeLimitsThreadOS(_GLFWwindow* window, int minwidth, int minheight, int maxwidth, int maxheight);
void _glfwSetWindowAspectRatioThreadOS(_GLFWwindow* window, int n, int d);
void _glfwGetFramebufferSizeThreadOS(_GLFWwindow* window, int* width, int* height);
void _glfwGetWindowFrameSizeThreadOS(_GLFWwindow* window, int* left, int* top, int* right, int* bottom);
void _glfwGetWindowContentScaleThreadOS(_GLFWwindow* window, float* xscale, float* yscale);
void _glfwIconifyWindowThreadOS(_GLFWwindow* window);
void _glfwRestoreWindowThreadOS(_GLFWwindow* window);
void _glfwMaximizeWindowThreadOS(_GLFWwindow* window);
GLFWbool _glfwWindowMaximizedThreadOS(_GLFWwindow* window);
GLFWbool _glfwWindowHoveredThreadOS(_GLFWwindow* window);
GLFWbool _glfwFramebufferTransparentThreadOS(_GLFWwindow* window);
void _glfwSetWindowResizableThreadOS(_GLFWwindow* window, GLFWbool enabled);
void _glfwSetWindowDecoratedThreadOS(_GLFWwindow* window, GLFWbool enabled);
void _glfwSetWindowFloatingThreadOS(_GLFWwindow* window, GLFWbool enabled);
void _glfwSetWindowMousePassthroughThreadOS(_GLFWwindow* window, GLFWbool enabled);
float _glfwGetWindowOpacityThreadOS(_GLFWwindow* window);
void _glfwSetWindowOpacityThreadOS(_GLFWwindow* window, float opacity);
void _glfwSetRawMouseMotionThreadOS(_GLFWwindow *window, GLFWbool enabled);
GLFWbool _glfwRawMouseMotionSupportedThreadOS(void);
void _glfwShowWindowThreadOS(_GLFWwindow* window);
void _glfwRequestWindowAttentionThreadOS(_GLFWwindow* window);
void _glfwHideWindowThreadOS(_GLFWwindow* window);
void _glfwFocusWindowThreadOS(_GLFWwindow* window);
GLFWbool _glfwWindowFocusedThreadOS(_GLFWwindow* window);
GLFWbool _glfwWindowIconifiedThreadOS(_GLFWwindow* window);
GLFWbool _glfwWindowVisibleThreadOS(_GLFWwindow* window);
void _glfwPollEventsThreadOS(void);
void _glfwWaitEventsThreadOS(void);
void _glfwWaitEventsTimeoutThreadOS(double timeout);
void _glfwPostEmptyEventThreadOS(void);
void _glfwGetCursorPosThreadOS(_GLFWwindow* window, double* xpos, double* ypos);
void _glfwSetCursorPosThreadOS(_GLFWwindow* window, double x, double y);
void _glfwSetCursorModeThreadOS(_GLFWwindow* window, int mode);
GLFWbool _glfwCreateCursorThreadOS(_GLFWcursor* cursor, const GLFWimage* image, int xhot, int yhot);
GLFWbool _glfwCreateStandardCursorThreadOS(_GLFWcursor* cursor, int shape);
void _glfwDestroyCursorThreadOS(_GLFWcursor* cursor);
void _glfwSetCursorThreadOS(_GLFWwindow* window, _GLFWcursor* cursor);
void _glfwSetClipboardStringThreadOS(const char* string);
const char* _glfwGetClipboardStringThreadOS(void);
const char* _glfwGetScancodeNameThreadOS(int scancode);
int _glfwGetKeyScancodeThreadOS(int key);
