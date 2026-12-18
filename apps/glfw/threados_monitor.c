/* GLFW on ThreadOS: the one monitor, the screen
 * (apps/glfw; threados_platform.h says what the platform is)
 */

#include "internal.h"

#include <stdlib.h>
#include <string.h>

#include "usys64.h"

/* A kernel that cannot say how big its screen is (SYS64_SCREEN) gets
   the size ThreadOS starts its desktop at on such a machine */
#define FALLBACK_WIDTH  1024
#define FALLBACK_HEIGHT 768

/* The screen's physical size is not known; at 96 dots to the inch, as
   GLFW's other platforms assume when a monitor does not say, a pixel
   is 0.2646 mm */
#define MM_PER_PIXEL 0.2646f


//////////////////////////////////////////////////////////////////////////
//////                       GLFW internal API                      //////
//////////////////////////////////////////////////////////////////////////

void _glfwPollMonitorsThreadOS(void)
{
    _GLFWmonitor* monitor;
    int width, height;

    sys_screen(&width, &height);
    if (width <= 0 || height <= 0)
    {
        width = FALLBACK_WIDTH;
        height = FALLBACK_HEIGHT;
    }

    monitor = _glfwAllocMonitor("ThreadOS screen",
                                (int) (width * MM_PER_PIXEL),
                                (int) (height * MM_PER_PIXEL));
    monitor->threados.mode.width = width;
    monitor->threados.mode.height = height;
    monitor->threados.mode.redBits = 8;
    monitor->threados.mode.greenBits = 8;
    monitor->threados.mode.blueBits = 8;
    monitor->threados.mode.refreshRate = 60;

    _glfwInputMonitor(monitor, GLFW_CONNECTED, _GLFW_INSERT_FIRST);
}


//////////////////////////////////////////////////////////////////////////
//////                       GLFW platform API                      //////
//////////////////////////////////////////////////////////////////////////

void _glfwFreeMonitorThreadOS(_GLFWmonitor* monitor)
{
}

void _glfwGetMonitorPosThreadOS(_GLFWmonitor* monitor, int* xpos, int* ypos)
{
    if (xpos)
        *xpos = 0;
    if (ypos)
        *ypos = 0;
}

void _glfwGetMonitorContentScaleThreadOS(_GLFWmonitor* monitor,
                                         float* xscale, float* yscale)
{
    if (xscale)
        *xscale = 1.f;
    if (yscale)
        *yscale = 1.f;
}

void _glfwGetMonitorWorkareaThreadOS(_GLFWmonitor* monitor,
                                     int* xpos, int* ypos,
                                     int* width, int* height)
{
    if (xpos)
        *xpos = 0;
    if (ypos)
        *ypos = 0;
    if (width)
        *width = monitor->threados.mode.width;
    if (height)
        *height = monitor->threados.mode.height;
}

/* The screen has the one mode it was started in */
GLFWvidmode* _glfwGetVideoModesThreadOS(_GLFWmonitor* monitor, int* found)
{
    GLFWvidmode* mode = _glfw_calloc(1, sizeof(GLFWvidmode));
    if (!mode)
    {
        *found = 0;
        return NULL;
    }
    *mode = monitor->threados.mode;
    *found = 1;
    return mode;
}

GLFWbool _glfwGetVideoModeThreadOS(_GLFWmonitor* monitor, GLFWvidmode* mode)
{
    *mode = monitor->threados.mode;
    return GLFW_TRUE;
}

GLFWbool _glfwGetGammaRampThreadOS(_GLFWmonitor* monitor, GLFWgammaramp* ramp)
{
    _glfwInputError(GLFW_FEATURE_UNAVAILABLE,
                    "ThreadOS: Gamma ramps are not available");
    return GLFW_FALSE;
}

void _glfwSetGammaRampThreadOS(_GLFWmonitor* monitor, const GLFWgammaramp* ramp)
{
    _glfwInputError(GLFW_FEATURE_UNAVAILABLE,
                    "ThreadOS: Gamma ramps are not available");
}
