/* javac and jar on ThreadOS: the JDK's tools, started by java
 *
 * On Linux each of the JDK's tools is its launcher built once more,
 * with the module and main class of the tool written in (the JDK's
 * make/modules/<module>/Launcher.gmk). The static JDK for ThreadOS has
 * one launcher, java, and ThreadOS runs no scripts - so a tool is this
 * small program, built once per tool with its module and main class
 * (TOOL_MAIN, from the Makefile). It starts the java beside it with
 * them, and hands over what it was given: the options for the virtual
 * machine, which a tool's launcher takes as -J<option>, before the
 * class, and the rest after it, as the tool's own.
 *
 * The java beside it is the one in the directory this program was
 * started from - /proc/self/exe, through any link: /usr/bin/javac is a
 * link to the JDK's bin/javac, whose java is next to it.
 */

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef TOOL_MAIN
#error "TOOL_MAIN: the tool's module and main class, as java -m takes them"
#endif

int main(int argc, char **argv)
{
    const char *tool = argc > 0 && argv[0] ? argv[0] : "jtool";
    char java[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", java, sizeof java - 1);
    char *slash = n > 0 ? memrchr(java, '/', (size_t)n) : NULL;
    if (!slash || (size_t)(slash - java) + sizeof "/java" > sizeof java) {
        fprintf(stderr, "%s: cannot tell where the JDK is\n", tool);
        return 127;
    }
    memcpy(slash + 1, "java", sizeof "java");

    /* java, the -J options, -m TOOL_MAIN, the rest; and the end */
    char **args = calloc((size_t)argc + 4, sizeof *args);
    if (!args) {
        fprintf(stderr, "%s: no memory\n", tool);
        return 127;
    }
    int k = 0;
    args[k++] = java;
    for (int i = 1; i < argc; i++)
        if (!strncmp(argv[i], "-J", 2) && argv[i][2])
            args[k++] = argv[i] + 2;
    args[k++] = "-m";
    args[k++] = TOOL_MAIN;
    for (int i = 1; i < argc; i++)
        if (strncmp(argv[i], "-J", 2) || !argv[i][2])
            args[k++] = argv[i];
    args[k] = NULL;

    execv(java, args);
    fprintf(stderr, "%s: cannot start %s: %s\n", tool, java, strerror(errno));
    return 127;
}
