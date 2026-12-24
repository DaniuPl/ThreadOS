/* SDL on ThreadOS: the video driver (apps/sdl, copied into SDL's
   src/video/threados by the Makefile)

   An SDL window is a ThreadOS window that asked for colours
   (win_truecolour) and for its own input (win_input): keys as the HID
   usages a keyboard sends, which are SDL's scancodes already, the
   pointer as it moves and its buttons, and, while SDL has the mouse in
   relative mode, the hand's movement with the pointer held
   (WIN_INPUT_CAPTURE). OpenGL comes from OSMesa, as GLFW's does
   (apps/glfw): the context draws into memory of the window's, and a
   swap copies the picture into the window. A program that draws with
   SDL's own renderer, or into a window surface, gets the same copy. */

#include "../../SDL_internal.h"

#ifdef SDL_VIDEO_DRIVER_THREADOS

#include "SDL_video.h"
#include "SDL_hints.h"
#include "../SDL_sysvideo.h"
#include "../../events/SDL_events_c.h"
#include "../../events/SDL_keyboard_c.h"
#include "../../events/SDL_mouse_c.h"
#include "../../events/SDL_windowevents_c.h"

#include <GL/osmesa.h>
#include "usys64.h"

#define THREADOS_DRIVER_NAME "threados"

/* The desktop takes at most this many pixels in one win_blit32 */
#define BLIT_MAX 1024

/* The desktop keeps 512 bytes of clipboard at most (CLIP_MAX) */
#define CLIP_MAX 512

typedef struct
{
    int win;
    /* the GL context's colour buffer, and the size it was made at */
    Uint32 *gl_pixels;
    int gl_w, gl_h;
    OSMesaContext gl_context;
    /* the surface SDL draws into for a window without GL */
    Uint32 *frame;
    int frame_w;
    /* a character comes as the bytes of its UTF-8, one WEV_KEY each */
    char text[5];
    int text_len, text_left;
    SDL_bool captured;
    SDL_bool hovered;
    /* a key press kept back until the program has read what came
       before it (PumpWindow), and how much of that was still unread */
    struct win_event held;
    SDL_bool holding;
    int held_unread;
} THREADOS_WindowData;

typedef void (*FinishFunc)(void);
static FinishFunc gl_finish;

/* ------------------------------------------------------------------ */
/* Pictures into the window */

/* Rows of the picture into the window, as many at a time as the
   desktop takes. The fourth byte of each pixel is alpha to OSMesa and
   nothing to SDL's surfaces; the window takes 0x00RRGGBB. */
static void Blit(int win, const Uint32 *pixels, int pitch_px,
                 int x, int y, int w, int h)
{
    Uint32 staging[BLIT_MAX];
    int row = 0;

    while (row < h) {
        int col = 0;
        if (w <= BLIT_MAX) {
            int rows = BLIT_MAX / w;
            int i, j;
            if (rows > h - row) {
                rows = h - row;
            }
            for (j = 0; j < rows; j++) {
                const Uint32 *src = pixels + (size_t)(y + row + j) * pitch_px + x;
                for (i = 0; i < w; i++) {
                    staging[j * w + i] = src[i] & 0x00FFFFFF;
                }
            }
            win_blit32(win, x, y + row, w, rows, staging);
            row += rows;
            continue;
        }
        /* a row wider than one call: in pieces */
        while (col < w) {
            int n = w - col < BLIT_MAX ? w - col : BLIT_MAX;
            const Uint32 *src = pixels + (size_t)(y + row) * pitch_px + x + col;
            int i;
            for (i = 0; i < n; i++) {
                staging[i] = src[i] & 0x00FFFFFF;
            }
            win_blit32(win, x + col, y + row, n, 1, staging);
            col += n;
        }
        row++;
    }
}

/* ------------------------------------------------------------------ */
/* OpenGL through OSMesa */

static int THREADOS_GL_LoadLibrary(_THIS, const char *path)
{
    /* OSMesa is linked in: there is no library to load */
    gl_finish = (FinishFunc)OSMesaGetProcAddress("glFinish");
    if (!gl_finish) {
        return SDL_SetError("OSMesa has no glFinish");
    }
    return 0;
}

static void *THREADOS_GL_GetProcAddress(_THIS, const char *proc)
{
    return (void *)OSMesaGetProcAddress(proc);
}

static void THREADOS_GL_UnloadLibrary(_THIS)
{
}

/* The context draws into a buffer of the window's present size; a new
   size gets a new buffer, and the context is made current in it again */
static int MakeCurrentIn(SDL_Window *window, OSMesaContext ctx)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;
    int w = window->w > 0 ? window->w : 1;
    int h = window->h > 0 ? window->h : 1;

    if (!data->gl_pixels || data->gl_w != w || data->gl_h != h) {
        Uint32 *pixels = (Uint32 *)SDL_calloc((size_t)w * h, sizeof(Uint32));
        if (!pixels) {
            return SDL_OutOfMemory();
        }
        SDL_free(data->gl_pixels);
        data->gl_pixels = pixels;
        data->gl_w = w;
        data->gl_h = h;
    }
    if (!OSMesaMakeCurrent(ctx, data->gl_pixels, GL_UNSIGNED_BYTE, w, h)) {
        return SDL_SetError("OSMesaMakeCurrent failed");
    }
    /* rows from the top, as the window has them */
    OSMesaPixelStore(OSMESA_Y_UP, 0);
    data->gl_context = ctx;
    return 0;
}

static SDL_GLContext THREADOS_GL_CreateContext(_THIS, SDL_Window *window)
{
    OSMesaContext share = NULL;
    OSMesaContext ctx;
    int attribs[16];
    int n = 0;

    if (_this->gl_config.profile_mask == SDL_GL_CONTEXT_PROFILE_ES) {
        SDL_SetError("OSMesa makes no OpenGL ES contexts");
        return NULL;
    }
    if (_this->gl_config.share_with_current_context) {
        share = OSMesaGetCurrentContext();
    }

    /* BGRA bytes are 0xAARRGGBB words on a little-endian machine: the
       window's own pixels, but for alpha */
    attribs[n++] = OSMESA_FORMAT;
    attribs[n++] = OSMESA_BGRA;
    attribs[n++] = OSMESA_DEPTH_BITS;
    attribs[n++] = _this->gl_config.depth_size;
    attribs[n++] = OSMESA_STENCIL_BITS;
    attribs[n++] = _this->gl_config.stencil_size;
    attribs[n++] = OSMESA_PROFILE;
    attribs[n++] = _this->gl_config.profile_mask == SDL_GL_CONTEXT_PROFILE_CORE ?
                   OSMESA_CORE_PROFILE : OSMESA_COMPAT_PROFILE;
    attribs[n++] = OSMESA_CONTEXT_MAJOR_VERSION;
    attribs[n++] = _this->gl_config.major_version;
    attribs[n++] = OSMESA_CONTEXT_MINOR_VERSION;
    attribs[n++] = _this->gl_config.minor_version;
    attribs[n] = 0;

    ctx = OSMesaCreateContextAttribs(attribs, share);
    if (!ctx) {
        SDL_SetError("OSMesa made no OpenGL %d.%d context",
                     _this->gl_config.major_version,
                     _this->gl_config.minor_version);
        return NULL;
    }
    /* SDL takes a new context for the current one */
    if (MakeCurrentIn(window, ctx) < 0) {
        OSMesaDestroyContext(ctx);
        return NULL;
    }
    return (SDL_GLContext)ctx;
}

static int THREADOS_GL_MakeCurrent(_THIS, SDL_Window *window, SDL_GLContext context)
{
    if (!window || !context) {
        OSMesaMakeCurrent(NULL, NULL, 0, 0, 0);
        return 0;
    }
    return MakeCurrentIn(window, (OSMesaContext)context);
}

static void THREADOS_GL_DeleteContext(_THIS, SDL_GLContext context)
{
    SDL_Window *window;

    for (window = _this->windows; window; window = window->next) {
        THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;
        if (data && data->gl_context == (OSMesaContext)context) {
            data->gl_context = NULL;
        }
    }
    OSMesaDestroyContext((OSMesaContext)context);
}

static int THREADOS_GL_SwapWindow(_THIS, SDL_Window *window)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;

    if (!data->gl_context || !data->gl_pixels) {
        return SDL_SetError("The window has no current OpenGL context");
    }
    /* OSMesa writes the picture into the buffer when it is finished */
    gl_finish();
    Blit(data->win, data->gl_pixels, data->gl_w, 0, 0, data->gl_w, data->gl_h);

    /* the next picture at the window's new size, if it has one */
    if (data->gl_w != window->w || data->gl_h != window->h) {
        return MakeCurrentIn(window, data->gl_context);
    }
    return 0;
}

/* No vertical retrace to wait for: a swap shows the picture as soon as
   it is copied */
static int THREADOS_GL_SetSwapInterval(_THIS, int interval)
{
    return 0;
}

static int THREADOS_GL_GetSwapInterval(_THIS)
{
    return 0;
}

/* ------------------------------------------------------------------ */
/* A window surface */

static int THREADOS_CreateWindowFramebuffer(_THIS, SDL_Window *window,
                                            Uint32 *format, void **pixels,
                                            int *pitch)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;
    int w = window->w > 0 ? window->w : 1;
    int h = window->h > 0 ? window->h : 1;

    SDL_free(data->frame);
    data->frame = (Uint32 *)SDL_calloc((size_t)w * h, sizeof(Uint32));
    if (!data->frame) {
        return SDL_OutOfMemory();
    }
    data->frame_w = w;
    *format = SDL_PIXELFORMAT_RGB888;
    *pixels = data->frame;
    *pitch = w * 4;
    return 0;
}

static int THREADOS_UpdateWindowFramebuffer(_THIS, SDL_Window *window,
                                            const SDL_Rect *rects, int numrects)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;
    int i;

    if (!data->frame) {
        return SDL_SetError("The window has no surface");
    }
    for (i = 0; i < numrects; i++) {
        SDL_Rect r = rects[i];
        if (r.x < 0) {
            r.w += r.x;
            r.x = 0;
        }
        if (r.y < 0) {
            r.h += r.y;
            r.y = 0;
        }
        if (r.x + r.w > data->frame_w) {
            r.w = data->frame_w - r.x;
        }
        if (r.y + r.h > window->h) {
            r.h = window->h - r.y;
        }
        if (r.w > 0 && r.h > 0) {
            Blit(data->win, data->frame, data->frame_w, r.x, r.y, r.w, r.h);
        }
    }
    return 0;
}

static void THREADOS_DestroyWindowFramebuffer(_THIS, SDL_Window *window)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;

    if (data) {
        SDL_free(data->frame);
        data->frame = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Windows */

static int InputFlags(THREADOS_WindowData *data)
{
    return WIN_INPUT_KEYS | WIN_INPUT_POINTER |
           (data->captured ? WIN_INPUT_CAPTURE : 0);
}

static void PumpWindow(SDL_Window *window);

static int THREADOS_CreateWindow(_THIS, SDL_Window *window)
{
    THREADOS_WindowData *data;
    int64_t win;

    data = (THREADOS_WindowData *)SDL_calloc(1, sizeof(*data));
    if (!data) {
        return SDL_OutOfMemory();
    }
    win = win_create(window->w, window->h, window->title ? window->title : "");
    if (win < 0) {
        SDL_free(data);
        return SDL_SetError("The desktop made no window");
    }
    data->win = (int)win;
    win_truecolour(data->win);
    window->driverdata = data;

    /* the desktop places windows; a program does not see where */
    window->x = 0;
    window->y = 0;

    /* keys as keys, the pointer as it moves: and the desktop tells the
       window at once whether it has the keys (WEV_FOCUS) */
    win_input(data->win, InputFlags(data));
    PumpWindow(window);
    return 0;
}

/* The desktop shows a window as it makes it, and itself says when the
   window has the pointer (WEV_MOVE, WEV_LEAVE) and the keys (WEV_FOCUS).
   Without this SDL would give the window both as it is shown - a
   pointer that had not come near it would never be said to enter */
static void THREADOS_ShowWindow(_THIS, SDL_Window *window)
{
    PumpWindow(window);
}

static void THREADOS_SetWindowTitle(_THIS, SDL_Window *window)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;
    win_title(data->win, window->title ? window->title : "");
}

/* A window's size is the desktop's to give: what it has comes back as
   WEV_SIZE, and SDL hears that */
static void THREADOS_SetWindowSize(_THIS, SDL_Window *window)
{
}

static void THREADOS_SetWindowFullscreen(_THIS, SDL_Window *window,
                                         SDL_VideoDisplay *display,
                                         SDL_bool fullscreen)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;
    win_full(data->win, fullscreen ? 1 : 0);
    PumpWindow(window);
}

static void THREADOS_DestroyWindow(_THIS, SDL_Window *window)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;

    if (!data) {
        return;
    }
    if (data->gl_context && OSMesaGetCurrentContext() == data->gl_context) {
        OSMesaMakeCurrent(NULL, NULL, 0, 0, 0);
    }
    /* The desktop has no call that ends a window sooner than its
       program: the window stays until the program ends, and hears no
       more from it */
    win_input(data->win, 0);
    SDL_free(data->gl_pixels);
    SDL_free(data->frame);
    SDL_free(data);
    window->driverdata = NULL;
}

/* ------------------------------------------------------------------ */
/* The mouse */

static SDL_Window *TheWindow(void)
{
    SDL_Window *window = SDL_GetKeyboardFocus();
    SDL_VideoDevice *video = SDL_GetVideoDevice();

    if (!window && video) {
        window = video->windows;
    }
    return window;
}

/* Relative mode is the pointer held by the window: the desktop keeps
   it still and tells how far the hand moves it */
static int THREADOS_SetRelativeMouseMode(SDL_bool enabled)
{
    SDL_Window *window = TheWindow();
    THREADOS_WindowData *data;

    if (!window || !window->driverdata) {
        return SDL_SetError("No window to hold the pointer");
    }
    data = (THREADOS_WindowData *)window->driverdata;
    data->captured = enabled;
    if (win_input(data->win, InputFlags(data)) < 0) {
        data->captured = SDL_FALSE;
        return SDL_SetError("The desktop did not give the pointer");
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Events */

static void TextByte(SDL_Window *window, unsigned byte, int held)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;

    if (byte >= 0x80 && byte < 0xC0) {
        if (data->text_left <= 0) {
            return;
        }
        data->text[data->text_len++] = (char)byte;
        if (--data->text_left > 0) {
            return;
        }
    } else {
        data->text_len = 0;
        data->text[data->text_len++] = (char)byte;
        data->text_left = byte < 0x80 ? 0 :
                          (byte & 0xE0) == 0xC0 ? 1 :
                          (byte & 0xF0) == 0xE0 ? 2 :
                          (byte & 0xF8) == 0xF0 ? 3 : -1;
        if (data->text_left != 0) {
            if (data->text_left < 0) {
                data->text_len = 0;
            }
            return;
        }
    }
    data->text[data->text_len] = '\0';
    data->text_len = 0;

    /* Control characters are keys, not text; and what Ctrl types is a
       shortcut (AltGr, Ctrl and Alt together, types the Polish
       letters) */
    if ((unsigned char)data->text[0] < 0x20 || data->text[0] == 0x7F) {
        return;
    }
    if ((held & WEV_MOD_CTRL) && !(held & WEV_MOD_ALT)) {
        return;
    }
    SDL_SendKeyboardText(data->text);
}

static void Event(SDL_Window *window, const struct win_event *ev)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;

    switch (ev->type) {
    case WEV_KEYDOWN:
    case WEV_KEYUP:
        /* HID usages of the keyboard page are SDL's scancodes */
        if (ev->val > 0 && ev->val < SDL_NUM_SCANCODES) {
            SDL_SendKeyboardKey(ev->type == WEV_KEYDOWN ? SDL_PRESSED : SDL_RELEASED,
                                (SDL_Scancode)ev->val);
        }
        break;

    case WEV_KEY:
        TextByte(window, (unsigned)ev->val & 0xFF, ev->x);
        break;

    case WEV_MOVE:
        if (!data->hovered) {
            data->hovered = SDL_TRUE;
            SDL_SetMouseFocus(window);
        }
        if (!data->captured) {
            SDL_SendMouseMotion(window, 0, 0, ev->x, ev->y);
        }
        break;

    case WEV_MOTION:
        if (data->captured) {
            SDL_SendMouseMotion(window, 0, 1, ev->x, ev->y);
        }
        break;

    case WEV_BUTTON:
    {
        Uint8 button;
        switch (ev->val & 7) {
        case 1: button = SDL_BUTTON_LEFT; break;
        case 2: button = SDL_BUTTON_RIGHT; break;
        case 4: button = SDL_BUTTON_MIDDLE; break;
        default: return;
        }
        if (!data->hovered) {
            data->hovered = SDL_TRUE;
            SDL_SetMouseFocus(window);
        }
        /* a held pointer's button is where the pointer is kept: its own
           place means nothing */
        if (!data->captured) {
            SDL_SendMouseMotion(window, 0, 0, ev->x, ev->y);
        }
        SDL_SendMouseButton(window, 0,
                            (ev->val & WEV_BUTTON_DOWN) ? SDL_PRESSED : SDL_RELEASED,
                            button);
        break;
    }

    case WEV_SCROLL:
        /* positive is away from the person, as SDL has it */
        SDL_SendMouseWheel(window, 0, 0.0f, (float)ev->val, SDL_MOUSEWHEEL_NORMAL);
        break;

    case WEV_LEAVE:
        if (data->hovered) {
            data->hovered = SDL_FALSE;
            if (SDL_GetMouseFocus() == window) {
                SDL_SetMouseFocus(NULL);
            }
        }
        break;

    case WEV_FOCUS:
        if (ev->val) {
            SDL_SetKeyboardFocus(window);
        } else if (SDL_GetKeyboardFocus() == window) {
            SDL_SetKeyboardFocus(NULL);
        }
        break;

    case WEV_SIZE:
        if (ev->x > 0 && ev->y > 0) {
            SDL_SendWindowEvent(window, SDL_WINDOWEVENT_RESIZED, ev->x, ev->y);
        }
        /* The next picture is drawn at the new size: the context, when
           it is current here, gets a buffer of that size now rather
           than at the swap after it */
        if (data->gl_context && OSMesaGetCurrentContext() == data->gl_context &&
            (data->gl_w != window->w || data->gl_h != window->h)) {
            MakeCurrentIn(window, data->gl_context);
        }
        break;

    case WEV_CLOSE:
        /* The program has heard, and what it does is its own: a game
           saves its world first, which takes longer than the desktop
           waits for a program that is not listening. Asked again,
           while it no longer reads its events, it is taken away */
        win_keep(data->win);
        SDL_SendWindowEvent(window, SDL_WINDOWEVENT_CLOSE, 0, 0);
        break;

    default:
        /* clicks, drags and the rest are the desktop's way of telling
           a program that knows nothing of WEV_BUTTON */
        break;
    }
}

/* Keys and clicks SDL has queued that the program has not taken yet */
static int Unread(void)
{
    return SDL_PeepEvents(NULL, 0, SDL_PEEKEVENT, SDL_KEYDOWN, SDL_TEXTINPUT) +
           SDL_PeepEvents(NULL, 0, SDL_PEEKEVENT, SDL_MOUSEBUTTONDOWN,
                          SDL_MOUSEBUTTONUP);
}

/* Whether a key's character is text is settled when the key is pumped:
   SDL drops text while text input is off. A program turns it on in
   answer to an event - a game's chat opened by a key, a field clicked;
   Irrlicht (Luanti's) does it after the first event that reaches the
   box - and the keys pumped along with that event, typed in the same
   frame, would lose their characters. So with text input off, a key
   press waits while keys or clicks before it are unread: SDL's poll
   pumps once a round, and the key comes in the next, once the program
   has answered them. Turned off, text input takes its queued text
   with it, so only this way round needs the wait. A program that
   never reads its events but only looks at the keyboard's state is
   not kept waiting longer than one pump */
static void PumpWindow(SDL_Window *window)
{
    THREADOS_WindowData *data = (THREADOS_WindowData *)window->driverdata;
    struct win_event ev;

    if (data && data->holding) {
        int unread = Unread();
        if (unread > 0 && unread < data->held_unread && !SDL_IsTextInputActive()) {
            data->held_unread = unread;
            return;
        }
        data->holding = SDL_FALSE;
        Event(window, &data->held);
    }
    while ((data = (THREADOS_WindowData *)window->driverdata) != NULL &&
           win_poll(data->win, &ev) == 1) {
        if (ev.type == WEV_KEYDOWN && !SDL_IsTextInputActive()) {
            int unread = Unread();
            if (unread > 0) {
                data->held = ev;
                data->holding = SDL_TRUE;
                data->held_unread = unread;
                return;
            }
        }
        Event(window, &ev);
    }
}

static void THREADOS_PumpEvents(_THIS)
{
    SDL_Window *window;

    for (window = _this->windows; window; window = window->next) {
        PumpWindow(window);
    }
}

/* ------------------------------------------------------------------ */
/* The clipboard: the desktop's, which every program shares */

static int THREADOS_SetClipboardText(_THIS, const char *text)
{
    if (syscall64(SYS64_CLIP_SET, (int64_t)(uintptr_t)text,
                  (int64_t)SDL_strlen(text)) < 0) {
        return SDL_SetError("The desktop took no clipboard");
    }
    return 0;
}

static char *THREADOS_GetClipboardText(_THIS)
{
    char *text = (char *)SDL_calloc(CLIP_MAX + 1, 1);
    int64_t n;

    if (!text) {
        SDL_OutOfMemory();
        return NULL;
    }
    n = syscall64(SYS64_CLIP_GET, (int64_t)(uintptr_t)text, CLIP_MAX + 1);
    if (n < 0) {
        n = 0;
    }
    text[n <= CLIP_MAX ? n : CLIP_MAX] = '\0';
    return text;
}

static SDL_bool THREADOS_HasClipboardText(_THIS)
{
    char *text = THREADOS_GetClipboardText(_this);
    SDL_bool any = text && text[0] ? SDL_TRUE : SDL_FALSE;
    SDL_free(text);
    return any;
}

/* ------------------------------------------------------------------ */
/* The display and the driver */

static int THREADOS_VideoInit(_THIS)
{
    SDL_DisplayMode mode;
    SDL_Mouse *mouse = SDL_GetMouse();
    int w, h;

    /* a kernel that cannot say how big its screen is gets the size
       ThreadOS boots at */
    sys_screen(&w, &h);
    SDL_zero(mode);
    mode.format = SDL_PIXELFORMAT_RGB888;
    mode.w = w > 0 ? w : 1024;
    mode.h = h > 0 ? h : 768;
    mode.refresh_rate = 60;
    if (SDL_AddBasicVideoDisplay(&mode) < 0) {
        return -1;
    }

    /* the desktop draws the one pointer there is: no cursors of a
       program's, and no warping it */
    mouse->SetRelativeMouseMode = THREADOS_SetRelativeMouseMode;
    return 0;
}

static int THREADOS_SetDisplayMode(_THIS, SDL_VideoDisplay *display, SDL_DisplayMode *mode)
{
    return 0;
}

static void THREADOS_VideoQuit(_THIS)
{
}

static void THREADOS_DeleteDevice(SDL_VideoDevice *device)
{
    SDL_free(device);
}

static SDL_VideoDevice *THREADOS_CreateDevice(void)
{
    SDL_VideoDevice *device = (SDL_VideoDevice *)SDL_calloc(1, sizeof(SDL_VideoDevice));

    if (!device) {
        SDL_OutOfMemory();
        return NULL;
    }
    device->VideoInit = THREADOS_VideoInit;
    device->VideoQuit = THREADOS_VideoQuit;
    device->SetDisplayMode = THREADOS_SetDisplayMode;
    device->PumpEvents = THREADOS_PumpEvents;

    device->CreateSDLWindow = THREADOS_CreateWindow;
    device->ShowWindow = THREADOS_ShowWindow;
    device->SetWindowTitle = THREADOS_SetWindowTitle;
    device->SetWindowSize = THREADOS_SetWindowSize;
    device->SetWindowFullscreen = THREADOS_SetWindowFullscreen;
    device->DestroyWindow = THREADOS_DestroyWindow;

    device->CreateWindowFramebuffer = THREADOS_CreateWindowFramebuffer;
    device->UpdateWindowFramebuffer = THREADOS_UpdateWindowFramebuffer;
    device->DestroyWindowFramebuffer = THREADOS_DestroyWindowFramebuffer;

    device->GL_LoadLibrary = THREADOS_GL_LoadLibrary;
    device->GL_GetProcAddress = THREADOS_GL_GetProcAddress;
    device->GL_UnloadLibrary = THREADOS_GL_UnloadLibrary;
    device->GL_CreateContext = THREADOS_GL_CreateContext;
    device->GL_MakeCurrent = THREADOS_GL_MakeCurrent;
    device->GL_SetSwapInterval = THREADOS_GL_SetSwapInterval;
    device->GL_GetSwapInterval = THREADOS_GL_GetSwapInterval;
    device->GL_SwapWindow = THREADOS_GL_SwapWindow;
    device->GL_DeleteContext = THREADOS_GL_DeleteContext;

    device->SetClipboardText = THREADOS_SetClipboardText;
    device->GetClipboardText = THREADOS_GetClipboardText;
    device->HasClipboardText = THREADOS_HasClipboardText;

    device->free = THREADOS_DeleteDevice;
    return device;
}

VideoBootStrap THREADOS_bootstrap = {
    THREADOS_DRIVER_NAME, "ThreadOS windows, with OpenGL from OSMesa",
    THREADOS_CreateDevice,
    NULL /* no message boxes of its own */
};

#endif /* SDL_VIDEO_DRIVER_THREADOS */
