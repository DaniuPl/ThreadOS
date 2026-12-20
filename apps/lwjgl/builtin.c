/* LWJGL's native libraries as part of java (apps/lwjgl)
 *
 * A LWJGL program loads liblwjgl.so, liblwjgl_opengl.so and the rest
 * with System.load or System.loadLibrary, and then GLFW and OpenGL
 * themselves with dlopen. Nothing on ThreadOS loads a shared library:
 * all of them are linked into the java program instead, and this file
 * is what makes each one found where a program looks for it.
 *
 * The JDK takes a library as built into the program (JNI_OnLoad_L, by
 * JNI's rules for a statically linked library) when the program has
 * JNI_OnLoad_ followed by the library's name - the file's name less
 * "lib" and ".so", whatever directory it is asked for in, so the
 * libraries LWJGL unpacks from its jars, and its names without a
 * path, are all these. The JDK asks for JNI 1.8 at least from such a
 * function: LWJGL's own JNI_OnLoad (compiled as lwjgl_JNI_OnLoad, the
 * Makefile says why) answers 1.6, the version it needs, which is not
 * the one the JDK checks for here.
 */

#include <jni.h>

jint JNICALL lwjgl_JNI_OnLoad(JavaVM *vm, void *reserved);
void JNICALL lwjgl_JNI_OnUnload(JavaVM *vm, void *reserved);

JNIEXPORT jint JNICALL JNI_OnLoad_lwjgl(JavaVM *vm, void *reserved)
{
    jint v = lwjgl_JNI_OnLoad(vm, reserved);
    return v < 0 ? v : JNI_VERSION_1_8;
}

JNIEXPORT void JNICALL JNI_OnUnload_lwjgl(JavaVM *vm, void *reserved)
{
    lwjgl_JNI_OnUnload(vm, reserved);
}

/* The bindings have no JNI_OnLoad of their own: liblwjgl's is the one
   that sets up what they share */
JNIEXPORT jint JNICALL JNI_OnLoad_lwjgl_opengl(JavaVM *vm, void *reserved)
{
    (void)vm; (void)reserved;
    return JNI_VERSION_1_8;
}

JNIEXPORT jint JNICALL JNI_OnLoad_lwjgl_stb(JavaVM *vm, void *reserved)
{
    (void)vm; (void)reserved;
    return JNI_VERSION_1_8;
}

JNIEXPORT jint JNICALL JNI_OnLoad_lwjgl_tinyfd(JavaVM *vm, void *reserved)
{
    (void)vm; (void)reserved;
    return JNI_VERSION_1_8;
}

/* The libraries LWJGL opens with dlopen and finds functions in with
   dlsym, by the names it asks for on Linux, as its jars carry them or
   as a system has them: GLFW, OpenGL through OSMesa, OpenAL Soft,
   FreeType and jemalloc, all linked into java. dlopen gives the
   program itself for these (libc/overlay/src/ldso/dlopen.c), and dlsym
   finds their functions in the program's table of its own symbols. */
const char *const __tos_libraries[] = {
    "libglfw.so",
    "libGL.so.1",
    "libGL.so",
    "libOSMesa.so.8",
    "libOSMesa.so",
    "libopenal.so",
    "libopenal.so.1",
    "libfreetype.so",
    "libfreetype.so.6",
    "libjemalloc.so",
    "libjemalloc.so.2",
    0
};
