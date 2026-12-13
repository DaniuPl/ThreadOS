/* instlook - asks the installer about a disk, after a while
 *
 * Looking is open to any program: it only reads. But the installer
 * keeps one plan, and a look makes a new one. A look by some other
 * program while an installer stands between "this is what I will do"
 * and doing it must not change what the installer then does - the
 * person at it confirmed one disk and one way, not this one.
 * t_tfs3disk starts this beside the shell's 'install text', and the
 * shell's install, once confirmed, has to write nothing.
 *
 * 'race' is the other way round: this program installs beside what is
 * on the disk, a step at a time, and a child of it looks at a disk
 * that is not there, over and over, from inside the initrd's step -
 * the long one, which gives the core away many times over while it
 * waits for the stick. A look in the middle of that step would make its plan
 * anew, unmount the volume the step writes to, and take the disk it
 * points at for "the disk in use"; it has to wait for the step to end.
 * The step answers are printed, and how many looks the child made.
 *
 * Usage: instlook whole|beside <disk, from 1> <wait in ms>
 *        instlook race <disk, from 1> <admin password>
 */

#include "usys64.h"
#include "compat64.h"

static void say_num(const char *a, int64_t v, const char *b)
{
    char line[96], tmp[24];
    int n = 0;
    while (*a)
        line[n++] = *a++;
    if (v < 0) {
        line[n++] = '-';
        v = -v;
    }
    utoa((uint64_t)v, tmp);
    for (int i = 0; tmp[i]; i++)
        line[n++] = tmp[i];
    while (*b)
        line[n++] = *b++;
    line[n] = '\0';
    print(line);
}

/* What the installing parent and the looking child share */
struct race_board {
    volatile int32_t at;          /* the step under way, -1 before any */
    volatile int32_t over;
    volatile int32_t looks;
};

#define RACE_KEY  0x696C          /* "il" */
#define LONG_STEP 3               /* the initrd's (kernel/install.c) */

static void race_looker(struct race_board *b)
{
    struct install_info info;
    /* Turns given up, not sleeps. A system call runs with interrupts
       off, so while a step runs no tick comes to end a sleep: slept,
       this woke when the install was over. The step gives the core
       away only when it waits for the stick, and a turn given up comes
       back then - in the middle of the step. */
    while (b->at < LONG_STEP && !b->over)
        sys_sleep(0);
    /* Once more: the parent may have been stopped between saying which
       step and asking for it. The turn comes back at one of the
       initrd's waits for the stick (one core, in t_tfs3disk). */
    sys_sleep(0);
    int32_t n = 0;
    while (!b->over) {
        sys_install_look(INST_ALONGSIDE, 98, &info);
        n++;
    }
    b->looks = n;
    sys_exit(0);
}

static int race(int64_t disk, const char *password)
{
    struct install_info info;
    if (sys_auth(password) != 0) {
        print("instlook: the password was not taken\n");
        return 1;
    }
    if (!sys_install_look(INST_ALONGSIDE, (int32_t)(disk - 1), &info)) {
        say_num("instlook: nothing to install beside on disk ", disk, "\n");
        return 1;
    }
    struct race_board *b = sys_shm(RACE_KEY, 4096);
    if (!b) {
        print("instlook: no shared page\n");
        return 1;
    }
    b->at = -1;
    b->over = b->looks = 0;
    int64_t child = sys_fork();
    if (child == 0)
        race_looker(b);
    if (child < 0) {
        print("instlook: no fork\n");
        return 1;
    }
    char line[160];
    int len = 0;
    const char *head = "instlook: step answers";
    while (*head)
        line[len++] = *head++;
    for (int32_t n = 0; n < (int32_t)info.steps; n++) {
        b->at = n;
        int32_t rc = sys_install_step(n);
        char tmp[24];
        line[len++] = ' ';
        if (rc < 0) {
            line[len++] = '-';
            rc = -rc;
        }
        utoa((uint64_t)rc, tmp);
        for (int i = 0; tmp[i]; i++)
            line[len++] = tmp[i];
    }
    b->over = 1;
    int code;
    sys_wait(&code);
    line[len] = '\0';
    print(line);
    say_num("; ", b->looks, " looks while the steps ran\n");
    return 0;
}

void _start(int argc, char **argv)
{
    if (argc >= 4 && argv[1][0] == 'r')
        sys_exit(race(uatoi(argv[2]), argv[3]));
    if (argc < 4) {
        print("usage: instlook whole|beside <disk> <ms> | race <disk> <password>\n");
        sys_exit(1);
    }
    int whole = argv[1][0] == 'w';
    int64_t disk = uatoi(argv[2]);
    int64_t ms = uatoi(argv[3]);
    if (disk < 1 || ms < 0) {
        print("instlook: a disk from 1, and a wait\n");
        sys_exit(1);
    }
    sys_sleep((uint32_t)ms);
    struct install_info info;
    int can = sys_install_look(whole ? INST_WHOLE : INST_ALONGSIDE,
                               (int32_t)(disk - 1), &info);
    say_num(whole ? "instlook: looked at the whole of disk "
                  : "instlook: looked beside what is on disk ",
            disk, "");
    say_num(", answer ", can, "\n");
    sys_exit(0);
}
