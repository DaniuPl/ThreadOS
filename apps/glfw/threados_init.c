/* GLFW on ThreadOS: the platform, its keys and its clipboard
 * (apps/glfw; threados_platform.h says what the platform is)
 */

#include "internal.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

#include "usys64.h"

/* OSMesa is not a library GLFW can load here: nothing on ThreadOS loads
   one, and Mesa is linked into the program (-lOSMesa). GLFW reaches
   OSMesa through function pointers it fills from the library it
   loaded; they are filled here instead, from the program, before GLFW
   would look - and the handle GLFW keeps for the library is the
   program's own, which dlclose accepts. */
#undef OSMesaCreateContextExt
#undef OSMesaCreateContextAttribs
#undef OSMesaDestroyContext
#undef OSMesaMakeCurrent
#undef OSMesaGetColorBuffer
#undef OSMesaGetDepthBuffer
#undef OSMesaGetProcAddress
extern OSMesaContext GLAPIENTRY OSMesaCreateContextExt(GLenum, GLint, GLint, GLint, OSMesaContext);
extern OSMesaContext GLAPIENTRY OSMesaCreateContextAttribs(const int*, OSMesaContext);
extern void GLAPIENTRY OSMesaDestroyContext(OSMesaContext);
extern int GLAPIENTRY OSMesaMakeCurrent(OSMesaContext, void*, int, int, int);
extern int GLAPIENTRY OSMesaGetColorBuffer(OSMesaContext, int*, int*, int*, void**);
extern int GLAPIENTRY OSMesaGetDepthBuffer(OSMesaContext, int*, int*, int*, void**);
extern GLFWglproc GLAPIENTRY OSMesaGetProcAddress(const char*);

static void useLinkedOSMesa(void)
{
    _glfw.osmesa.handle = dlopen(NULL, RTLD_LAZY);
    _glfw.osmesa.CreateContextExt = OSMesaCreateContextExt;
    _glfw.osmesa.CreateContextAttribs = OSMesaCreateContextAttribs;
    _glfw.osmesa.DestroyContext = OSMesaDestroyContext;
    _glfw.osmesa.MakeCurrent = OSMesaMakeCurrent;
    _glfw.osmesa.GetColorBuffer = OSMesaGetColorBuffer;
    _glfw.osmesa.GetDepthBuffer = OSMesaGetDepthBuffer;
    _glfw.osmesa.GetProcAddress = OSMesaGetProcAddress;
}

/* HID usages, as the USB HID Usage Tables number the keyboard page */
static void createKeyTables(void)
{
    static const struct { short usage, key; } keys[] =
    {
        { 0x28, GLFW_KEY_ENTER },         { 0x29, GLFW_KEY_ESCAPE },
        { 0x2A, GLFW_KEY_BACKSPACE },     { 0x2B, GLFW_KEY_TAB },
        { 0x2C, GLFW_KEY_SPACE },         { 0x2D, GLFW_KEY_MINUS },
        { 0x2E, GLFW_KEY_EQUAL },         { 0x2F, GLFW_KEY_LEFT_BRACKET },
        { 0x30, GLFW_KEY_RIGHT_BRACKET }, { 0x31, GLFW_KEY_BACKSLASH },
        /* the ISO keyboard's key by Enter is where the US backslash
           is, and Linux gives it the same code */
        { 0x32, GLFW_KEY_BACKSLASH },     { 0x33, GLFW_KEY_SEMICOLON },
        { 0x34, GLFW_KEY_APOSTROPHE },    { 0x35, GLFW_KEY_GRAVE_ACCENT },
        { 0x36, GLFW_KEY_COMMA },         { 0x37, GLFW_KEY_PERIOD },
        { 0x38, GLFW_KEY_SLASH },         { 0x39, GLFW_KEY_CAPS_LOCK },
        { 0x46, GLFW_KEY_PRINT_SCREEN },  { 0x47, GLFW_KEY_SCROLL_LOCK },
        { 0x48, GLFW_KEY_PAUSE },         { 0x49, GLFW_KEY_INSERT },
        { 0x4A, GLFW_KEY_HOME },          { 0x4B, GLFW_KEY_PAGE_UP },
        { 0x4C, GLFW_KEY_DELETE },        { 0x4D, GLFW_KEY_END },
        { 0x4E, GLFW_KEY_PAGE_DOWN },     { 0x4F, GLFW_KEY_RIGHT },
        { 0x50, GLFW_KEY_LEFT },          { 0x51, GLFW_KEY_DOWN },
        { 0x52, GLFW_KEY_UP },            { 0x53, GLFW_KEY_NUM_LOCK },
        { 0x54, GLFW_KEY_KP_DIVIDE },     { 0x55, GLFW_KEY_KP_MULTIPLY },
        { 0x56, GLFW_KEY_KP_SUBTRACT },   { 0x57, GLFW_KEY_KP_ADD },
        { 0x58, GLFW_KEY_KP_ENTER },      { 0x62, GLFW_KEY_KP_0 },
        { 0x63, GLFW_KEY_KP_DECIMAL },    { 0x64, GLFW_KEY_WORLD_2 },
        { 0x65, GLFW_KEY_MENU },          { 0x67, GLFW_KEY_KP_EQUAL },
        { 0xE0, GLFW_KEY_LEFT_CONTROL },  { 0xE1, GLFW_KEY_LEFT_SHIFT },
        { 0xE2, GLFW_KEY_LEFT_ALT },      { 0xE3, GLFW_KEY_LEFT_SUPER },
        { 0xE4, GLFW_KEY_RIGHT_CONTROL }, { 0xE5, GLFW_KEY_RIGHT_SHIFT },
        { 0xE6, GLFW_KEY_RIGHT_ALT },     { 0xE7, GLFW_KEY_RIGHT_SUPER },
    };
    int i;

    memset(_glfw.threados.keycodes, -1, sizeof(_glfw.threados.keycodes));
    memset(_glfw.threados.scancodes, -1, sizeof(_glfw.threados.scancodes));

    for (i = 0;  i < 26;  i++)
        _glfw.threados.keycodes[0x04 + i] = GLFW_KEY_A + i;
    /* 1 to 9, then 0, on the keyboard as in the table */
    for (i = 0;  i < 9;  i++)
        _glfw.threados.keycodes[0x1E + i] = GLFW_KEY_1 + i;
    _glfw.threados.keycodes[0x27] = GLFW_KEY_0;
    for (i = 0;  i < 12;  i++)
        _glfw.threados.keycodes[0x3A + i] = GLFW_KEY_F1 + i;
    for (i = 0;  i < 9;  i++)
        _glfw.threados.keycodes[0x59 + i] = GLFW_KEY_KP_1 + i;
    for (i = 0;  i < 12;  i++)
        _glfw.threados.keycodes[0x68 + i] = GLFW_KEY_F13 + i;
    for (i = 0;  i < (int) (sizeof(keys) / sizeof(keys[0]));  i++)
        _glfw.threados.keycodes[keys[i].usage] = keys[i].key;

    for (i = 0;  i < GLFW_THREADOS_USAGES;  i++)
    {
        if (_glfw.threados.keycodes[i] > 0)
            _glfw.threados.scancodes[_glfw.threados.keycodes[i]] = (short) i;
    }
}


//////////////////////////////////////////////////////////////////////////
//////                       GLFW platform API                      //////
//////////////////////////////////////////////////////////////////////////

/* ThreadOS answers to X11's number: GLFW names platforms by those alone,
   and a program written for Linux that asks for X11 by it gets these
   windows rather than an error. X11's own calls (glfwGetX11Window and
   the rest) are not here. */
GLFWbool _glfwConnectThreadOS(int platformID, _GLFWplatform* platform)
{
    const _GLFWplatform threados =
    {
        .platformID = GLFW_PLATFORM_X11,
        .init = _glfwInitThreadOS,
        .terminate = _glfwTerminateThreadOS,
        .getCursorPos = _glfwGetCursorPosThreadOS,
        .setCursorPos = _glfwSetCursorPosThreadOS,
        .setCursorMode = _glfwSetCursorModeThreadOS,
        .setRawMouseMotion = _glfwSetRawMouseMotionThreadOS,
        .rawMouseMotionSupported = _glfwRawMouseMotionSupportedThreadOS,
        .createCursor = _glfwCreateCursorThreadOS,
        .createStandardCursor = _glfwCreateStandardCursorThreadOS,
        .destroyCursor = _glfwDestroyCursorThreadOS,
        .setCursor = _glfwSetCursorThreadOS,
        .getScancodeName = _glfwGetScancodeNameThreadOS,
        .getKeyScancode = _glfwGetKeyScancodeThreadOS,
        .setClipboardString = _glfwSetClipboardStringThreadOS,
        .getClipboardString = _glfwGetClipboardStringThreadOS,
        .initJoysticks = _glfwInitJoysticksNull,
        .terminateJoysticks = _glfwTerminateJoysticksNull,
        .pollJoystick = _glfwPollJoystickNull,
        .getMappingName = _glfwGetMappingNameNull,
        .updateGamepadGUID = _glfwUpdateGamepadGUIDNull,
        .freeMonitor = _glfwFreeMonitorThreadOS,
        .getMonitorPos = _glfwGetMonitorPosThreadOS,
        .getMonitorContentScale = _glfwGetMonitorContentScaleThreadOS,
        .getMonitorWorkarea = _glfwGetMonitorWorkareaThreadOS,
        .getVideoModes = _glfwGetVideoModesThreadOS,
        .getVideoMode = _glfwGetVideoModeThreadOS,
        .getGammaRamp = _glfwGetGammaRampThreadOS,
        .setGammaRamp = _glfwSetGammaRampThreadOS,
        .createWindow = _glfwCreateWindowThreadOS,
        .destroyWindow = _glfwDestroyWindowThreadOS,
        .setWindowTitle = _glfwSetWindowTitleThreadOS,
        .setWindowIcon = _glfwSetWindowIconThreadOS,
        .getWindowPos = _glfwGetWindowPosThreadOS,
        .setWindowPos = _glfwSetWindowPosThreadOS,
        .getWindowSize = _glfwGetWindowSizeThreadOS,
        .setWindowSize = _glfwSetWindowSizeThreadOS,
        .setWindowSizeLimits = _glfwSetWindowSizeLimitsThreadOS,
        .setWindowAspectRatio = _glfwSetWindowAspectRatioThreadOS,
        .getFramebufferSize = _glfwGetFramebufferSizeThreadOS,
        .getWindowFrameSize = _glfwGetWindowFrameSizeThreadOS,
        .getWindowContentScale = _glfwGetWindowContentScaleThreadOS,
        .iconifyWindow = _glfwIconifyWindowThreadOS,
        .restoreWindow = _glfwRestoreWindowThreadOS,
        .maximizeWindow = _glfwMaximizeWindowThreadOS,
        .showWindow = _glfwShowWindowThreadOS,
        .hideWindow = _glfwHideWindowThreadOS,
        .requestWindowAttention = _glfwRequestWindowAttentionThreadOS,
        .focusWindow = _glfwFocusWindowThreadOS,
        .setWindowMonitor = _glfwSetWindowMonitorThreadOS,
        .windowFocused = _glfwWindowFocusedThreadOS,
        .windowIconified = _glfwWindowIconifiedThreadOS,
        .windowVisible = _glfwWindowVisibleThreadOS,
        .windowMaximized = _glfwWindowMaximizedThreadOS,
        .windowHovered = _glfwWindowHoveredThreadOS,
        .framebufferTransparent = _glfwFramebufferTransparentThreadOS,
        .getWindowOpacity = _glfwGetWindowOpacityThreadOS,
        .setWindowResizable = _glfwSetWindowResizableThreadOS,
        .setWindowDecorated = _glfwSetWindowDecoratedThreadOS,
        .setWindowFloating = _glfwSetWindowFloatingThreadOS,
        .setWindowOpacity = _glfwSetWindowOpacityThreadOS,
        .setWindowMousePassthrough = _glfwSetWindowMousePassthroughThreadOS,
        .pollEvents = _glfwPollEventsThreadOS,
        .waitEvents = _glfwWaitEventsThreadOS,
        .waitEventsTimeout = _glfwWaitEventsTimeoutThreadOS,
        .postEmptyEvent = _glfwPostEmptyEventThreadOS,
        .getEGLPlatform = _glfwGetEGLPlatformNull,
        .getEGLNativeDisplay = _glfwGetEGLNativeDisplayNull,
        .getEGLNativeWindow = _glfwGetEGLNativeWindowNull,
        .getRequiredInstanceExtensions = _glfwGetRequiredInstanceExtensionsNull,
        .getPhysicalDevicePresentationSupport = _glfwGetPhysicalDevicePresentationSupportNull,
        .createWindowSurface = _glfwCreateWindowSurfaceNull
    };

    *platform = threados;
    return GLFW_TRUE;
}

int _glfwInitThreadOS(void)
{
    createKeyTables();
    useLinkedOSMesa();
    _glfwPollMonitorsThreadOS();
    return GLFW_TRUE;
}

void _glfwTerminateThreadOS(void)
{
    _glfw_free(_glfw.threados.clipboardString);
    _glfw.threados.clipboardString = NULL;
    _glfwTerminateOSMesa();
    _glfwTerminateEGL();
}

/* The desktop's clipboard, which every program shares (SYS64_CLIP_*) */
void _glfwSetClipboardStringThreadOS(const char* string)
{
    syscall64(SYS64_CLIP_SET, (int64_t) (uintptr_t) string,
              (int64_t) strlen(string));
}

const char* _glfwGetClipboardStringThreadOS(void)
{
    /* the desktop keeps 512 bytes at most (CLIP_MAX), ends them with
       a zero and says how many it copied */
    const size_t max = 513;
    char* text = _glfw_calloc(max, 1);
    int64_t n;

    if (!text)
        return NULL;

    n = syscall64(SYS64_CLIP_GET, (int64_t) (uintptr_t) text, (int64_t) max);
    if (n < 0)
        n = 0;
    text[n < (int64_t) max ? n : (int64_t) max - 1] = '\0';

    _glfw_free(_glfw.threados.clipboardString);
    _glfw.threados.clipboardString = text;
    return text;
}

/* What a key is called is what it types without Shift. The letters of a
   Polish keyboard are the US keyboard's; its own come with AltGr. */
const char* _glfwGetScancodeNameThreadOS(int scancode)
{
    static const struct { int key; const char* name; } names[] =
    {
        { GLFW_KEY_APOSTROPHE, "'" },   { GLFW_KEY_COMMA, "," },
        { GLFW_KEY_MINUS, "-" },        { GLFW_KEY_PERIOD, "." },
        { GLFW_KEY_SLASH, "/" },        { GLFW_KEY_SEMICOLON, ";" },
        { GLFW_KEY_EQUAL, "=" },        { GLFW_KEY_LEFT_BRACKET, "[" },
        { GLFW_KEY_RIGHT_BRACKET, "]" },{ GLFW_KEY_BACKSLASH, "\\" },
        { GLFW_KEY_WORLD_2, "\\" },     { GLFW_KEY_GRAVE_ACCENT, "`" },
        { GLFW_KEY_KP_DIVIDE, "/" },    { GLFW_KEY_KP_MULTIPLY, "*" },
        { GLFW_KEY_KP_SUBTRACT, "-" },  { GLFW_KEY_KP_ADD, "+" },
        { GLFW_KEY_KP_DECIMAL, "." },   { GLFW_KEY_KP_EQUAL, "=" },
    };
    static const char letters[] = "abcdefghijklmnopqrstuvwxyz";
    static const char digits[] = "0123456789";
    static char one[2];
    int key, i;

    if (scancode < 0 || scancode >= GLFW_THREADOS_USAGES)
    {
        _glfwInputError(GLFW_INVALID_VALUE, "Invalid scancode %i", scancode);
        return NULL;
    }

    key = _glfw.threados.keycodes[scancode];
    one[1] = '\0';
    if (key >= GLFW_KEY_A && key <= GLFW_KEY_Z)
        one[0] = letters[key - GLFW_KEY_A];
    else if (key >= GLFW_KEY_0 && key <= GLFW_KEY_9)
        one[0] = digits[key - GLFW_KEY_0];
    else if (key >= GLFW_KEY_KP_0 && key <= GLFW_KEY_KP_9)
        one[0] = digits[key - GLFW_KEY_KP_0];
    else
    {
        for (i = 0;  i < (int) (sizeof(names) / sizeof(names[0]));  i++)
        {
            if (names[i].key == key)
                return names[i].name;
        }
        return NULL;
    }

    return one;
}

int _glfwGetKeyScancodeThreadOS(int key)
{
    return _glfw.threados.scancodes[key];
}
