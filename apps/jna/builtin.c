/* JNA's native library as part of java (apps/jna)
 *
 * JNA loads libjnidispatch.so with System.loadLibrary("jnidispatch")
 * (where jna.nosys is false, as java has it by default:
 * apps/java/patches/jna-system-library.patch). Nothing on ThreadOS
 * loads a shared library; jnidispatch is linked into java, and the JDK
 * takes it for built in by this function's name - JNI_OnLoad_ and the
 * library's name, by JNI's rules for a statically linked library.
 * JNA's own JNI_OnLoad (compiled as jnidispatch_JNI_OnLoad, the
 * Makefile says why) answers JNI 1.4, the version it needs, and the
 * JDK asks for 1.8 at least from a library built in.
 */

#include <jni.h>

jint JNICALL jnidispatch_JNI_OnLoad(JavaVM *vm, void *reserved);
void JNICALL jnidispatch_JNI_OnUnload(JavaVM *vm, void *reserved);

JNIEXPORT jint JNICALL JNI_OnLoad_jnidispatch(JavaVM *vm, void *reserved)
{
    jint v = jnidispatch_JNI_OnLoad(vm, reserved);
    return v < 0 ? v : JNI_VERSION_1_8;
}

JNIEXPORT void JNICALL JNI_OnUnload_jnidispatch(JavaVM *vm, void *reserved)
{
    jnidispatch_JNI_OnUnload(vm, reserved);
}
