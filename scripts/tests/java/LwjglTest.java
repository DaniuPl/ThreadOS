/* LwjglTest: an LWJGL program as a game is one (scripts/tests/t_lwjgl.py).
 *
 * libc/tests/glfwtest.c again, written in Java against LWJGL 3.4.1 -
 * Minecraft's - as Minecraft writes it: GLFW through LWJGL's bindings,
 * a 3.3 core profile, forward compatible, OpenGL's functions through
 * GL.createCapabilities, and every callback a Java lambda that GLFW
 * calls back into. It draws the same picture: the whole window one
 * colour, the quarter that is bottom left in OpenGL's coordinates
 * another, and writes each callback on its output with GLFW's numbers.
 * C holds the pointer, R gives it back, F11 is the whole screen and
 * back; it ends when its window is closed.
 *
 * Before the window it decodes a PNG that javax.imageio wrote with
 * stb_image (LWJGL's own native code, called through JNI), and says
 * what it read; and plays a tone through OpenAL as a game plays its
 * sounds - LWJGL's OpenAL binding, OpenAL Soft under it - asking what
 * OpenAL says of the device and of a call made wrong on the way.
 */

import java.awt.image.BufferedImage;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.nio.ShortBuffer;
import javax.imageio.ImageIO;

import org.lwjgl.Version;
import org.lwjgl.glfw.GLFWErrorCallback;
import org.lwjgl.glfw.GLFWVidMode;
import org.lwjgl.openal.AL;
import org.lwjgl.openal.ALC;
import org.lwjgl.openal.ALCCapabilities;
import org.lwjgl.opengl.GL;
import org.lwjgl.stb.STBImage;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.system.MemoryUtil;

import static org.lwjgl.glfw.GLFW.*;
import static org.lwjgl.openal.AL10.*;
import static org.lwjgl.openal.AL11.AL_SAMPLE_OFFSET;
import static org.lwjgl.openal.ALC10.*;
import static org.lwjgl.openal.EnumerateAllExt.ALC_ALL_DEVICES_SPECIFIER;
import static org.lwjgl.opengl.GL11C.*;

public class LwjglTest {
    // t_lwjgl's colours, glfwtest's: no two channels alike, so a swap shows
    static final int[] GROUND = {0x20, 0x60, 0xA0};
    static final int[] CORNER = {0xE0, 0x40, 0x10};
    static final int WIDTH = 320, HEIGHT = 200;

    static boolean dirty = true, fullscreen;
    static int savedW = WIDTH, savedH = HEIGHT;

    static void say(String s) {
        System.out.println("[lwjgltest] " + s);
        System.out.flush();
    }

    static void stb() throws Exception {
        BufferedImage img = new BufferedImage(3, 2, BufferedImage.TYPE_INT_RGB);
        int[] px = {0x102030, 0x405060, 0x708090, 0xA0B0C0, 0xD0E0F0, 0x123456};
        for (int i = 0; i < 6; i++)
            img.setRGB(i % 3, i / 3, px[i]);
        ByteArrayOutputStream png = new ByteArrayOutputStream();
        ImageIO.write(img, "png", png);
        byte[] bytes = png.toByteArray();
        ByteBuffer in = MemoryUtil.memAlloc(bytes.length);
        in.put(bytes).flip();
        try (MemoryStack stack = MemoryStack.stackPush()) {
            IntBuffer w = stack.mallocInt(1), h = stack.mallocInt(1),
                      n = stack.mallocInt(1);
            ByteBuffer out = STBImage.stbi_load_from_memory(in, w, h, n, 3);
            if (out == null) {
                say("stb failed " + STBImage.stbi_failure_reason());
            } else {
                StringBuilder sb = new StringBuilder();
                for (int i = 0; i < out.remaining(); i++)
                    sb.append(String.format("%02x", out.get(i) & 0xFF));
                say("stb " + w.get(0) + "x" + h.get(0) + " " + n.get(0)
                    + " " + sb);
                STBImage.stbi_image_free(out);
            }
        } finally {
            MemoryUtil.memFree(in);
        }
    }

    static String alError(int e) {
        switch (e) {
        case AL_NO_ERROR: return "AL_NO_ERROR";
        case AL_INVALID_NAME: return "AL_INVALID_NAME";
        case AL_INVALID_ENUM: return "AL_INVALID_ENUM";
        case AL_INVALID_VALUE: return "AL_INVALID_VALUE";
        case AL_INVALID_OPERATION: return "AL_INVALID_OPERATION";
        default: return "0x" + Integer.toHexString(e);
        }
    }

    static String alcError(int e) {
        switch (e) {
        case ALC_NO_ERROR: return "ALC_NO_ERROR";
        case ALC_INVALID_DEVICE: return "ALC_INVALID_DEVICE";
        case ALC_INVALID_VALUE: return "ALC_INVALID_VALUE";
        default: return "0x" + Integer.toHexString(e);
        }
    }

    // A 600 Hz tone, a second and a half of it, mono at 22050 Hz: not
    // altest's tone, rate or channels, so that what t_lwjgl hears is
    // this one, resampled and made stereo by OpenAL Soft on its way
    static final int TONE_HZ = 600, TONE_RATE = 22050;

    static void openal() throws InterruptedException {
        // OpenAL Soft's backend refuses a device it has not got with a
        // C++ exception, which OpenAL catches at its API's edge
        long none = alcOpenDevice("a device ThreadOS has not got");
        say("openal another device " + (none == 0 ? "refused" : "opened")
            + " " + alcError(alcGetError(0)));

        long dev = alcOpenDevice((ByteBuffer) null);
        if (dev == 0) {
            say("openal no device " + alcError(alcGetError(0)));
            return;
        }
        ALCCapabilities caps = ALC.createCapabilities(dev);
        long ctx = alcCreateContext(dev, (IntBuffer) null);
        alcMakeContextCurrent(ctx);
        AL.createCapabilities(caps);
        // the device's own name: OpenAL Soft gives every device one
        // name, its own, as ALC_DEVICE_SPECIFIER, and the real ones
        // through ALC_ENUMERATE_ALL_EXT - where a game looks for them
        say("openal device " + alcGetString(dev, ALC_ALL_DEVICES_SPECIFIER)
            + " at " + alcGetInteger(dev, ALC_FREQUENCY) + " Hz, "
            + alGetString(AL_RENDERER) + " " + alGetString(AL_VERSION));

        alGetSourcei(12345, AL_SOURCE_STATE);
        say("openal a source that is not there " + alError(alGetError()));

        int n = TONE_RATE * 3 / 2;
        ShortBuffer pcm = MemoryUtil.memAllocShort(n);
        for (int i = 0; i < n; i++)
            pcm.put(i, (short) Math.round(12000 * Math.sin(
                2 * Math.PI * TONE_HZ * i / TONE_RATE)));
        int buf = alGenBuffers();
        alBufferData(buf, AL_FORMAT_MONO16, pcm, TONE_RATE);
        MemoryUtil.memFree(pcm);
        int src = alGenSources();
        alSourcei(src, AL_BUFFER, buf);
        alSourcePlay(src);
        boolean moved = false;
        int state;
        long end = System.nanoTime() + 10_000_000_000L;
        while ((state = alGetSourcei(src, AL_SOURCE_STATE)) == AL_PLAYING
               && System.nanoTime() < end) {
            moved |= alGetSourcei(src, AL_SAMPLE_OFFSET) > 0;
            Thread.sleep(20);
        }
        say("openal played " + (state == AL_STOPPED ? "to the end" : "short")
            + ", the offset " + (moved ? "moved" : "stood still") + ", "
            + alError(alGetError()));
        alDeleteSources(src);
        alDeleteBuffers(buf);
        alcMakeContextCurrent(0);
        alcDestroyContext(ctx);
        say("openal closed " + alcCloseDevice(dev));
    }

    static void draw(long win) {
        try (MemoryStack stack = MemoryStack.stackPush()) {
            IntBuffer w = stack.mallocInt(1), h = stack.mallocInt(1);
            glfwGetFramebufferSize(win, w, h);
            int fw = w.get(0), fh = h.get(0);
            glViewport(0, 0, fw, fh);
            glDisable(GL_SCISSOR_TEST);
            glClearColor(GROUND[0] / 255f, GROUND[1] / 255f, GROUND[2] / 255f, 1f);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_SCISSOR_TEST);
            glScissor(0, 0, fw / 2, fh / 2);
            glClearColor(CORNER[0] / 255f, CORNER[1] / 255f, CORNER[2] / 255f, 1f);
            glClear(GL_COLOR_BUFFER_BIT);
            glfwSwapBuffers(win);
            say("drawn " + fw + " " + fh + " error " + glGetError());
        }
    }

    static int[] cursor(long win) {
        double[] x = new double[1], y = new double[1];
        glfwGetCursorPos(win, x, y);
        return new int[] {(int) x[0], (int) y[0]};
    }

    public static void main(String[] args) throws Exception {
        say("lwjgl " + Version.getVersion() + " java " + Runtime.version()
            + " on " + System.getProperty("os.name") + " "
            + System.getProperty("os.version"));
        stb();
        openal();

        glfwSetErrorCallback((code, text) ->
            say("error 0x" + Integer.toHexString(code) + " "
                + GLFWErrorCallback.getDescription(text)));
        if (!glfwInit()) {
            say("done 1 (no glfwInit)");
            System.exit(1);
        }
        say("version " + glfwGetVersionString());

        long mon = glfwGetPrimaryMonitor();
        GLFWVidMode mode = mon != 0 ? glfwGetVideoMode(mon) : null;
        if (mode == null) {
            say("done 1 (no monitor)");
            System.exit(1);
        }
        say("monitor " + glfwGetMonitorName(mon) + " " + mode.width() + "x"
            + mode.height() + " " + mode.redBits() + "-" + mode.greenBits()
            + "-" + mode.blueBits() + " " + mode.refreshRate() + " Hz");

        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
        long win = glfwCreateWindow(WIDTH, HEIGHT, "lwjgltest", 0, 0);
        if (win == 0) {
            say("done 1 (no window)");
            glfwTerminate();
            System.exit(1);
        }
        glfwMakeContextCurrent(win);
        glfwSwapInterval(1);
        GL.createCapabilities();

        say("renderer " + glGetString(GL_RENDERER));
        say("gl " + glGetString(GL_VERSION));
        say("context " + glfwGetWindowAttrib(win, GLFW_CONTEXT_VERSION_MAJOR)
            + "." + glfwGetWindowAttrib(win, GLFW_CONTEXT_VERSION_MINOR)
            + " profile "
            + (glfwGetWindowAttrib(win, GLFW_OPENGL_PROFILE)
               == GLFW_OPENGL_CORE_PROFILE ? "core" : "other")
            + " forward " + glfwGetWindowAttrib(win, GLFW_OPENGL_FORWARD_COMPAT));

        // the clipboard is the desktop's: what goes in comes back out
        glfwSetClipboardString(win, "lwjgltest clipboard 42");
        String clip = glfwGetClipboardString(win);
        say("clipboard " + (clip != null ? clip : "(none)"));

        glfwSetKeyCallback(win, (w, key, scancode, action, mods) -> {
            say("key " + key + " " + scancode + " " + action + " " + mods);
            if (action != GLFW_PRESS)
                return;
            if (key == GLFW_KEY_C) {
                glfwSetInputMode(w, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
                say("cursor disabled " + (glfwGetInputMode(w, GLFW_CURSOR)
                                          == GLFW_CURSOR_DISABLED ? 1 : 0));
            } else if (key == GLFW_KEY_R) {
                glfwSetInputMode(w, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
                say("cursor normal");
            } else if (key == GLFW_KEY_F11) {
                if (!fullscreen) {
                    long m = glfwGetPrimaryMonitor();
                    GLFWVidMode vm = glfwGetVideoMode(m);
                    int[] ww = new int[1], hh = new int[1];
                    glfwGetWindowSize(w, ww, hh);
                    savedW = ww[0];
                    savedH = hh[0];
                    glfwSetWindowMonitor(w, m, 0, 0, vm.width(), vm.height(),
                                         vm.refreshRate());
                } else {
                    glfwSetWindowMonitor(w, 0, 0, 0, savedW, savedH, 0);
                }
                fullscreen = glfwGetWindowMonitor(w) != 0;
                say("fullscreen " + (fullscreen ? 1 : 0));
            }
        });
        glfwSetCharCallback(win, (w, cp) -> say("char " + cp));
        glfwSetCursorPosCallback(win, (w, x, y) ->
            say("cursor " + (int) x + " " + (int) y));
        glfwSetCursorEnterCallback(win, (w, entered) ->
            say("enter " + (entered ? 1 : 0)));
        glfwSetMouseButtonCallback(win, (w, button, action, mods) -> {
            int[] at = cursor(w);
            say("button " + button + " " + action + " " + mods + " at "
                + at[0] + " " + at[1]);
        });
        glfwSetScrollCallback(win, (w, dx, dy) ->
            say("scroll " + (int) dx + " " + (int) dy));
        glfwSetWindowFocusCallback(win, (w, focused) ->
            say("focus " + (focused ? 1 : 0)));
        glfwSetFramebufferSizeCallback(win, (w, fw, fh) -> {
            say("size " + fw + " " + fh);
            dirty = true;
        });
        glfwSetWindowCloseCallback(win, w -> say("close"));

        int[] ww = new int[1], hh = new int[1];
        glfwGetWindowSize(win, ww, hh);
        say("ready " + ww[0] + " " + hh[0] + " focused "
            + glfwGetWindowAttrib(win, GLFW_FOCUSED));

        double start = glfwGetTime();
        long frames = 0;
        while (!glfwWindowShouldClose(win)) {
            if (dirty) {
                dirty = false;
                draw(win);
                frames++;
            }
            glfwWaitEventsTimeout(0.5);
        }
        say("frames " + frames + " in "
            + String.format("%.1f", glfwGetTime() - start) + " s");

        GL.setCapabilities(null);
        glfwDestroyWindow(win);
        glfwTerminate();
        say("done 0");
    }
}
