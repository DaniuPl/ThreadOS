/*
 * portablemc: the Minecraft launcher, as a command.
 *
 * PortableMC is a Python program (third_party/portablemc, installed in
 * python3.15's site-packages by the portablemc package). On Linux a
 * script starting with #! makes such a command; ThreadOS starts only
 * ELF programs, so this one starts Python on the launcher, with the
 * arguments it was given.
 *
 * -I: what the launcher runs is the launcher's own code and the
 * standard library, whatever directory it is started in (python3 -m
 * puts the current one first on the path otherwise) and whatever
 * PYTHON* variables are set.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PYTHON "/usr/bin/python3"

int main(int argc, char **argv)
{
    char **args = calloc((size_t)argc + 4, sizeof(char *));
    if (!args) {
        perror("portablemc");
        return 1;
    }
    args[0] = "python3";
    args[1] = "-I";
    args[2] = "-m";
    args[3] = "portablemc";
    for (int i = 1; i < argc; i++)
        args[i + 3] = argv[i];
    execv(PYTHON, args);
    /* execv returns only when it failed: most likely the python
     * package is not installed */
    fprintf(stderr, "portablemc: cannot start %s: %s (sudo pkg install python)\n",
            PYTHON, strerror(errno));
    return 127;
}
