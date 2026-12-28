/* The ThreadOS 64 program library - calls through the syscall
 * instruction
 *
 * In long mode the kernel is no longer entered through an interrupt
 * gate. The syscall instruction takes the number in RAX, the arguments
 * in RDI and RSI, and hands the result back in RAX. It destroys RCX
 * and R11 along the way - the processor leaves the return address and
 * the flags in them - so they have to be named in the clobber list,
 * otherwise the compiler will assume they survived the call.
 *
 * Apart from those two and the RAX holding the result, all registers
 * come back untouched: the kernel saves them at its end. That is part
 * of the contract and this list rests on it.
 *
 * Built for AArch64, the same calls go to the ARM64 kernel by svc.
 */

#ifndef THREADOS_USYS64_H
#define THREADOS_USYS64_H

#include <stdint.h>

#define SYS64_WRITE 1
#define SYS64_EXIT  2
#define SYS64_RING  3
#define SYS64_SLEEP 4
#define SYS64_TICKS 5
#define SYS64_FORK  6
#define SYS64_EXEC  7
#define SYS64_WAIT  8
#define SYS64_SIGNAL    9
#define SYS64_SIGRETURN 10
#define SYS64_KILL      11
#define SYS64_READ      12
#define SYS64_OPEN      13
#define SYS64_CLOSE     14
#define SYS64_SBRK      15
#define SYS64_MKDIR     16
#define SYS64_CHDIR     17
#define SYS64_GETCWD    18
#define SYS64_READDIR   19
#define SYS64_UNLINK    20
#define SYS64_PIPE      21
#define SYS64_DUP2      22
#define SYS64_NETINFO     23
#define SYS64_UDP_OPEN    24
#define SYS64_UDP_SEND    25
#define SYS64_UDP_RECV    26
#define SYS64_UDP_CLOSE   27
#define SYS64_TCP_CONNECT 28
#define SYS64_TCP_SEND    29
#define SYS64_TCP_RECV    30
#define SYS64_TCP_CLOSE   31
#define SYS64_TCP_LISTEN  90
#define SYS64_TCP_ACCEPT  91
#define SYS64_WIN_CREATE 32
#define SYS64_WIN_RECT   33
#define SYS64_WIN_TEXT   34
#define SYS64_WIN_POLL   35
#define SYS64_SHM        36
#define SYS64_TIME       37
#define SYS64_AUTH       45
#define SYS64_USER       78
#define SYS64_DROP       46
#define SYS64_LEVEL      47
#define SYS64_TRYWAIT    48
#define SYS64_SEEK       49
#define SYS64_CLIP_SET   50
#define SYS64_CLIP_GET   51
#define SYS64_WIN_KEEP   52
#define SYS64_PS         53
#define SYS64_WIN_TITLE  54
#define SYS64_RENAME    55
#define SYS64_WIN_BLIT  56
#define SYS64_PALETTE   57
#define SYS64_WIN_TRUECOL 58
#define SYS64_WIN_BLIT32  59
#define SYS64_INSTALL_LOOK 60
#define SYS64_INSTALL_STEP 61
#define SYS64_SND_GET  62
#define SYS64_SND_SET  63
#define SYS64_SND_BEEP 64
#define SYS64_SND_STREAM 79
#define SYS64_SEM_GET  65
#define SYS64_SEM_WAIT 66
#define SYS64_SEM_POST 67
#define SYS64_WIN_DRAW 68
#define SYS64_WIN_BLITHI 112
#define SYS64_WIN_KEYBOARD 113
/* a1=win, a2=1 the whole screen (a page's video full screen), 0 back
   -> 0, or -1 */
#define SYS64_WIN_FULL 114
/* What the program plays, for the system's own controls (the island on
   the PC, the shade on the phone): a1=&struct now_playing. state
   NOW_NONE says nothing plays any more. The system's play and pause
   come back to the window as WEV_MEDIA. -> 0, or -1 */
#define SYS64_NOW_PLAYING 115
/* A notification with a weight and up to two actions: a1=&struct
   note64. The actions come back to the window as WEV_NOTE. -> the
   note's number (> 0), or -1 */
#define SYS64_NOTE     131
/* What the program has going on, on the shuttle: a1=&struct shuttle64
   -> 0, or -1 */
#define SYS64_SHUTTLE  132
#define SYS64_WIN_THEMEBAR 133
#define SYS64_VOLUME 134
/* a1 = &uint64_t[2]: the system's file system, bytes used and in all */
#define SYS64_FS_USAGE 135
/* Monitor's figures: a task's row with what it has used, and the
   machine's (struct procstat, struct machstat below) */
#define SYS64_PROCSTAT 136
#define SYS64_MACHSTAT 137
/* The file system's memory onto the disk, and the disk's cache emptied */
#define SYS64_SYNC     138
/* a1=win, a2=1 the window takes back (WEV_BACK) - it has somewhere to
   go back to - or 0 it does not, and back leaves it as before -> 0, or
   -1. The PC has no back gesture: there it is taken and changes
   nothing. */
#define SYS64_WIN_BACK 139
/* a1 = KIOSK_* below, a2 = its argument -> 0, or -1: what the program
   the kernel started as the kiosk (the installer) may ask of the
   machine; anybody else is told no */
#define SYS64_KIOSK    140
/* -> how far the install step under way is, in thousandths, or -1 */
#define SYS64_INSTALL_PROGRESS 141
/* a1 = buffer, a2 = its length -> the newest bytes of the kernel's
   kept log (64 KiB at most), oldest first; the count, or -1 */
#define SYS64_KLOG     142
/* a1 = address, a2 = length, a3 = PROT_* -> 0, -2 (executable asked of
   data), -3 (not the program's mapping area), -4 (no room) */
#define SYS64_PROTECT  143
/* a1 = fd, a2 = buffer, a3 = length (4096 at most), a4 = offset; the
   fd's own place stays -> the count, -1, -2 (no place: a pipe) */
#define SYS64_PREAD    144
#define SYS64_PWRITE   145
/* a1 = win, a2 = WIN_INPUT_* below -> 0, or -1: what of its own input
   the window hears besides characters and clicks (win_input) */
#define SYS64_WIN_INPUT 146
/* -> the screen's width << 32 | height, in pixels (sys_screen) */
#define SYS64_SCREEN   147
/* How bright a laptop's screen is (sys_backlight) */
#define SYS64_BACKLIGHT 148
/* A laptop's lid (sys_lid) */
#define SYS64_LID      149
#define KIOSK_RESTART  0
#define KIOSK_OFF      1
#define KIOSK_LEAVE    2   /* the desktop instead of the kiosk */
#define KIOSK_LANGUAGE 3   /* a2: 0 English, 1 Polish - for this boot */
#define SYS64_UI_LOOK  69
#define SYS64_NOTIFY   70
#define SYS64_BG_PREVIEW 71
#define SYS64_CFG_GET  72
#define SYS64_CFG_SET  73
#define SYS64_FDINFO   74
#define SYS64_SET_FS   75
#define SYS64_INITRD_READ 76
#define SYS64_UPDATE_WRITE 77
#define SYS64_UPDATE_ALLOWED 80
#define SYS64_PCI_INFO 81
#define SYS64_UPDATE_ROLLBACK 82
#define SYS64_BT 99
#define SYS64_WIFI 100
#define SYS64_DEVICE 101
#define SYS64_CAMERA 102
#define SYS64_MIC 103
#define SYS64_DISCARD 104
#define SYS64_IPC 105
#define SYS64_FDCTL 106
#define SYS64_PACKAGE 107
#define SYS64_PACKAGE_READ 108
#define SYS64_PACKAGE_INSTALL 109
#define SYS64_SYSINFO    38
#define SYS64_GETPID     39
#define SYS64_MMAP_FILE  40
#define SYS64_MSYNC      41
#define SYS64_CORE      42
#define SYS64_MMAP      43
#define SYS64_THREAD    44
#define SYS64_GETRANDOM 98
#define SYS64_READDIR2  116
#define SYS64_STAT      117
#define SYS64_UTIMES    124

#define NAME_MAX64 63

/* Numbers taken since forever: zero is the keyboard, one is the
   console */
#define FD_STDIN   0
#define FD_STDOUT  1

#define SIGINT   2
#define SIGKILL  9
#define SIGTERM 15

#if defined(__aarch64__)
/* The ARM64 kernel takes the same numbers by Linux's AArch64 convention
   (kernelarm64/proc.c): svc, the number in x8, the arguments from x0 on,
   the answer in x0. Every other register comes back as it went. */
static inline int64_t syscall64_4(int64_t nr, int64_t a1, int64_t a2,
                                  int64_t a3, int64_t a4)
{
    register int64_t x8 __asm__("x8") = nr;
    register int64_t x0 __asm__("x0") = a1;
    register int64_t x1 __asm__("x1") = a2;
    register int64_t x2 __asm__("x2") = a3;
    register int64_t x3 __asm__("x3") = a4;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3)
                     : "memory");
    return x0;
}

static inline int64_t syscall64(int64_t nr, int64_t a1, int64_t a2)
{
    return syscall64_4(nr, a1, a2, 0, 0);
}

static inline int64_t syscall64_3(int64_t nr, int64_t a1, int64_t a2,
                                  int64_t a3)
{
    return syscall64_4(nr, a1, a2, a3, 0);
}
#else
static inline int64_t syscall64(int64_t nr, int64_t a1, int64_t a2)
{
    int64_t ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a1), "S"(a2)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline int64_t syscall64_3(int64_t nr, int64_t a1, int64_t a2,
                                  int64_t a3)
{
    int64_t ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a1), "S"(a2), "d"(a3)
                     : "rcx", "r11", "memory");
    return ret;
}

/* The fourth argument travels in R10, because RCX is taken by the
   syscall instruction itself for the return address */
static inline int64_t syscall64_4(int64_t nr, int64_t a1, int64_t a2,
                                  int64_t a3, int64_t a4)
{
    int64_t ret;
    register int64_t r10 __asm__("r10") = a4;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a1), "S"(a2), "d"(a3), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}
#endif

static inline uint64_t ustrlen(const char *s)
{
    uint64_t n = 0;
    while (s[n])
        n++;
    return n;
}

/* Printing to the console is an ordinary write to descriptor number
   one - exactly the same as a write to a file */
static inline void print(const char *s)
{
    syscall64_3(SYS64_WRITE, FD_STDOUT, (int64_t)(uintptr_t)s,
                (int64_t)ustrlen(s));
}

static inline int64_t sys_write(int fd, const void *buf, uint64_t len)
{
    return syscall64_3(SYS64_WRITE, fd, (int64_t)(uintptr_t)buf,
                       (int64_t)len);
}

/* Opens a file in the root directory. create=1 creates it when there
   is none. */
static inline int64_t sys_open(const char *name, int create)
{
    return syscall64_3(SYS64_OPEN, (int64_t)(uintptr_t)name,
                       (int64_t)ustrlen(name), create);
}

/* What stands behind a descriptor - the layout matches the
   SYS64_FDINFO handler in kernel64/syscall64.c */
#define FDK64_NONE   0               /* nothing: 0 and 1 are then the console */
#define FDK64_FILE   1
#define FDK64_PIPE_R 2
#define FDK64_PIPE_W 3
struct fdinfo64 {
    int32_t kind;
    uint32_t size, pos;              /* for a file */
};

static inline int64_t sys_fdinfo(int fd, struct fdinfo64 *out)
{
    return syscall64(SYS64_FDINFO, fd, (int64_t)(uintptr_t)out);
}

static inline int64_t sys_close(int fd)
{
    return syscall64(SYS64_CLOSE, fd, 0);
}

static inline void sys_exit(int code)
{
    syscall64(SYS64_EXIT, code, 0);
    for (;;)
        ;                            /* the kernel will not come back here */
}

static inline int32_t sys_drop(void)
{
    return (int32_t)syscall64(SYS64_DROP, 0, 0);
}

static inline void sys_sleep(uint32_t ms)
{
    syscall64(SYS64_SLEEP, (int64_t)ms, 0);
}

static inline uint64_t sys_ticks(void)
{
    return (uint64_t)syscall64(SYS64_TICKS, 0, 0);
}

/* Only the processor knows the code selector, and its two lowest bits
   say which ring the program is REALLY running in. The program has no
   way of making that up - it can only pass on what it read. */
#if !defined(__aarch64__)
static inline void sys_report_ring(void)
{
    uint64_t cs;
    __asm__ volatile("movw %%cs, %%ax; movzwq %%ax, %0" : "=r"(cs) :: "rax");
    syscall64(SYS64_RING, (int64_t)cs, 0);
}
#endif

/* A decimal number into a buffer; returns the length */
static inline int utoa(uint64_t v, char *buf)
{
    char tmp[24];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    } while (v);
    for (int i = 0; i < n; i++)
        buf[i] = tmp[n - 1 - i];
    buf[n] = 0;
    return n;
}

/* Duplicates the process. In the parent it returns the child's number,
   in the child zero. From this point on these are two programs: the
   same memory, but copied already - one's write is not visible to the
   other. */
static inline int64_t sys_fork(void)
{
    return syscall64(SYS64_FORK, 0, 0);
}

/* Replaces our own image with a program from the initrd. On success it
   does not return - from the next instruction on it is that program
   running. argv is a zero-terminated array of pointers (it may be
   NULL). */
static inline int64_t sys_exec(const char *name, char *const argv[])
{
    return syscall64_3(SYS64_EXEC, (int64_t)(uintptr_t)name,
                       (int64_t)ustrlen(name), (int64_t)(uintptr_t)argv);
}

/* --- Network ------------------------------------------------------
 *
 * The socket description in one place, because three registers for
 * arguments are too few for a socket, an address, a port, a length and
 * a timeout at once. The layout has to match the one in
 * kernel64/syscall64.c.
 *
 * On a receive the kernel writes the sender's address and port back in
 * here.
 */
struct udp_info {
    int sock;
    uint32_t ip;
    uint16_t port;
    uint16_t _padding;
    uint32_t timeout;
};

/* Our own address, the mask, the gateway and the DNS. Returns 1 when
   the system already has an address from the network. */
static inline int64_t sys_netinfo(uint32_t addrs[4])
{
    return syscall64(SYS64_NETINFO, (int64_t)(uintptr_t)addrs, 0);
}

static inline int64_t sys_udp_open(uint16_t port)
{
    return syscall64(SYS64_UDP_OPEN, port, 0);
}

static inline int64_t sys_udp_send(struct udp_info *o, const void *buf,
                                   uint64_t len)
{
    return syscall64_3(SYS64_UDP_SEND, (int64_t)(uintptr_t)o,
                       (int64_t)(uintptr_t)buf, (int64_t)len);
}

static inline int64_t sys_udp_recv(struct udp_info *o, void *buf,
                                   uint64_t max)
{
    return syscall64_3(SYS64_UDP_RECV, (int64_t)(uintptr_t)o,
                       (int64_t)(uintptr_t)buf, (int64_t)max);
}

static inline int64_t sys_udp_close(int sock)
{
    return syscall64(SYS64_UDP_CLOSE, sock, 0);
}

static inline int64_t sys_tcp_connect(struct udp_info *o)
{
    return syscall64(SYS64_TCP_CONNECT, (int64_t)(uintptr_t)o, 0);
}

static inline int64_t sys_tcp_send(int conn, const void *buf, uint64_t len)
{
    return syscall64_3(SYS64_TCP_SEND, conn, (int64_t)(uintptr_t)buf,
                       (int64_t)len);
}

static inline int64_t sys_tcp_recv(int conn, void *buf, uint64_t max)
{
    return syscall64_3(SYS64_TCP_RECV, conn, (int64_t)(uintptr_t)buf,
                       (int64_t)max);
}

static inline int64_t sys_tcp_close(int conn)
{
    return syscall64(SYS64_TCP_CLOSE, conn, 0);
}

/* Listening on a port: the socket connections arrive at, or -1 */
static inline int64_t sys_tcp_listen(uint16_t port)
{
    return syscall64(SYS64_TCP_LISTEN, port, 0);
}

/* The next connection that came to a listening socket, waiting for one
   at most timeout_ms; -1 when nobody came */
static inline int64_t sys_tcp_accept(int listener, uint32_t timeout_ms)
{
    return syscall64(SYS64_TCP_ACCEPT, listener, (int64_t)timeout_ms);
}

/* An address from the string "10.0.2.2"; -1 when that is not an
   address */
static inline int64_t uparse_ip(const char *s)
{
    uint32_t ip = 0;
    for (int part = 0; part < 4; part++) {
        int v = 0, digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (*s++ - '0');
            digits++;
        }
        if (!digits || v > 255)
            return -1;
        ip = (ip << 8) | (uint32_t)v;
        if (part < 3 && *s++ != '.')
            return -1;
    }
    return *s ? -1 : (int64_t)ip;
}

/* Bytes fit for keys from the kernel's generator (at most 4096 a
   call); waits until the generator is seeded. The number written, or
   -1 for a buffer that is not the program's. */
static inline int64_t sys_getrandom(void *buf, uint32_t len)
{
    return syscall64_3(SYS64_GETRANDOM, (int64_t)(uintptr_t)buf, len, 0);
}

/* Creates a pipe. It writes two numbers: fd[0] for reading, fd[1] for
   writing. As long as the process holds both, the pipe will never
   end. */
static inline int64_t sys_pipe(int fd[2])
{
    return syscall64(SYS64_PIPE, (int64_t)(uintptr_t)fd, 0);
}

/* Copies a descriptor number - that is how input and output are
   redirected for a program that knows nothing about it */
static inline int64_t sys_dup2(int old, int fresh_one)
{
    return syscall64(SYS64_DUP2, old, fresh_one);
}

/* A directory listed by its path, from a cursor (0 to start) the
   kernel moves on: 1 an entry, 0 the end, -1. Names up to 255 bytes,
   sizes past 4 GiB; the working directory stays where it is. The
   layout is kernel64/syscall64.h's. */
#define DT2_FILE 1
#define DT2_DIR  2
struct dirent2_64 {
    uint64_t size;
    uint64_t ino;
    uint32_t type;               /* DT2_* */
    uint32_t name_len;
    char name[256];
};

static inline int64_t sys_readdir2(const char *dir, uint64_t *cursor,
                                   struct dirent2_64 *out)
{
    return syscall64_4(SYS64_READDIR2, (int64_t)(uintptr_t)dir,
                       (int64_t)ustrlen(dir), (int64_t)(uintptr_t)cursor,
                       (int64_t)(uintptr_t)out);
}

/* What is at a path (kernel64/syscall64.h's struct stat64k) */
struct stat64k {
    uint32_t type;               /* DT2_* */
    uint32_t mode;
    uint64_t size;
    uint64_t ino;
    uint32_t uid, gid;
    uint32_t nlink, blksize;
    int64_t atime, mtime, ctime;
    uint64_t blocks;
};

static inline int64_t sys_stat(const char *path, struct stat64k *out)
{
    return syscall64_3(SYS64_STAT, (int64_t)(uintptr_t)path,
                       (int64_t)ustrlen(path), (int64_t)(uintptr_t)out);
}

/* When a file was last read and changed, in seconds since 1970 */
static inline int64_t sys_utimes(const char *path, const int64_t when[2])
{
    return syscall64_3(SYS64_UTIMES, (int64_t)(uintptr_t)path,
                       (int64_t)ustrlen(path), (int64_t)(uintptr_t)when);
}

/* One directory entry. The layout has to match what the kernel fills
   in in the SYS64_READDIR handler. */
struct dirent64 {
    char name[NAME_MAX64 + 1];
    uint32_t size;
    int is_dir;
};

static inline int64_t sys_mkdir(const char *name)
{
    return syscall64(SYS64_MKDIR, (int64_t)(uintptr_t)name,
                     (int64_t)ustrlen(name));
}

static inline int64_t sys_chdir(const char *name)
{
    return syscall64(SYS64_CHDIR, (int64_t)(uintptr_t)name,
                     (int64_t)ustrlen(name));
}

static inline int64_t sys_getcwd(char *buf, uint64_t len)
{
    return syscall64(SYS64_GETCWD, (int64_t)(uintptr_t)buf, (int64_t)len);
}

/* Successive entries of the working directory: we ask for the numbers
   in turn as long as we keep getting an answer */
static inline int64_t sys_readdir(int index, struct dirent64 *out)
{
    return syscall64(SYS64_READDIR, index, (int64_t)(uintptr_t)out);
}

/* A new name for something that exists - the blocks stay put. */
static inline int64_t sys_rename(const char *from, const char *to)
{
    return syscall64_4(SYS64_RENAME, (int64_t)(uintptr_t)from,
                       (int64_t)ustrlen(from), (int64_t)(uintptr_t)to,
                       (int64_t)ustrlen(to));
}

static inline int64_t sys_unlink(const char *name)
{
    return syscall64(SYS64_UNLINK, (int64_t)(uintptr_t)name,
                     (int64_t)ustrlen(name));
}

/* Moves the limit of our own heap and returns the OLD one - that is,
   the address we may start writing from. Zero merely asks "where am
   I".
   Memory becomes real only on the first touch, so asking for a lot
   costs nothing until it is used. */
static inline void *sys_sbrk(int64_t delta)
{
    int64_t r = syscall64(SYS64_SBRK, delta, 0);
    return r < 0 ? (void *)0 : (void *)(uintptr_t)r;
}

/* A number from a string; -1 when that is not a number */
static inline int64_t uatoi(const char *s)
{
    int64_t v = 0;
    if (!*s)
        return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return -1;
        v = v * 10 + (*s - '0');
    }
    return v;
}

/* Waits for any of our own children to end. Returns its number and
   writes out the exit code; -1 = there is nothing to wait for. */
static inline int64_t sys_wait(int *code)
{
    return syscall64(SYS64_WAIT, (int64_t)(uintptr_t)code, 0);
}

/* Reads from the keyboard. Blocks until the first character; -1 means
   a signal interrupted the wait. No echo - the echo is done by the
   reader. */
static inline int64_t sys_read(int fd, void *buf, uint64_t len)
{
    return syscall64_3(SYS64_READ, fd, (int64_t)(uintptr_t)buf,
                       (int64_t)len);
}

/* The return from a signal handler.
 *
 * It has to lie in the program, not in the kernel: once the handler
 * finishes, instructions have to be executed, and the only executable
 * pages the process has are its own code. The kernel slips the address
 * of this label under the handler as the return address - so an
 * ordinary ret lands here, and from here one call goes back into the
 * kernel for the frame. */
#if defined(__aarch64__)
__asm__(".globl threados_sigreturn\n"
        "threados_sigreturn:\n"
        "    mov x8, #10\n"             /* SYS64_SIGRETURN */
        "    svc #0\n");
#else
__asm__(".globl threados_sigreturn\n"
        "threados_sigreturn:\n"
        "    movq $10, %rax\n"          /* SYS64_SIGRETURN */
        "    syscall\n");
#endif
extern void threados_sigreturn(void);

/* Sets the signal handler (0 = kill the program, which is the
   default). The return address is supplied by the library, because the
   kernel has nowhere to get it from. */
static inline void sys_signal(int sig, void (*handler)(int))
{
    syscall64_3(SYS64_SIGNAL, sig, (int64_t)(uintptr_t)handler,
                (int64_t)(uintptr_t)threados_sigreturn);
}

/* To a program: one of its threads that does not hold the signal back
   takes it. (The third argument 1 would name one thread, tkill - and
   left unset it is whatever RDX held.) */
static inline int64_t sys_kill(int64_t id, int sig)
{
    return syscall64_3(SYS64_KILL, id, sig, 0);
}

/* A hexadecimal number - addresses are read no other way */
static inline int uhtoa(uint64_t v, char *buf)
{
    static const char digits[] = "0123456789abcdef";
    char tmp[24];
    int n = 0;
    do {
        tmp[n++] = digits[v & 0xF];
        v >>= 4;
    } while (v);
    for (int i = 0; i < n; i++)
        buf[i] = tmp[n - 1 - i];
    buf[n] = 0;
    return n;
}

/* --- Desktop windows ----------------------------------------------
 *
 * A program does not draw on the screen: it draws in its window's
 * buffer, and the kernel's compositor assembles a frame out of those
 * buffers. Coordinates are relative to the window's content area,
 * colours are indices into the desktop's palette.
 */
struct win_rect_cmd {
    int32_t x, y, w, h, color;
};
struct win_text_cmd {
    int32_t x, y, color;
    const char *s;
};

#define WEV_NONE  0
#define WEV_CLICK 1
#define WEV_KEY   2            /* val: the character; x: WEV_MOD_* held */
/* The window is being closed - the program is being ASKED to end. It
   has about two seconds; after that the desktop stops asking, because
   a window nobody can close is worse than a program that loses its
   say. */
#define WEV_CLOSE 3
/* The content area has a new size: x and y carry it. val says what
   the pointer is: WEV_SIZE_TOUCH, a finger on a touchscreen (ThreadOS
   mobile, kernelarm64/winmob.c), whose drags a page takes to scroll -
   or 0, a mouse. */
#define WEV_SIZE  4
#define WEV_SIZE_TOUCH 1

/* Dragging inside the window's content: down, moved, up. x and y are
   in the content's coordinates, as with a click. Selecting text is
   what these are for; the compositor only reports the pointer. */
#define WEV_PRESS   5
#define WEV_DRAG    6
#define WEV_RELEASE 7
/* The wheel turned over the window - two fingers on a touchpad, most
   of the time. 'val' is how many notches and which way: positive is
   away from the person, which on a screen means towards the top of
   the document. x and y say where the pointer was, because a list and
   the panel beside it are two things to scroll and only the pointer
   says which one was meant. */
#define WEV_SCROLL  8
/* The right button, or the middle one, clicked in the content - not a
   WEV_CLICK, so a program that knows only clicks does not take it for
   the left one. val: 2 right, 4 middle. */
#define WEV_ALTCLICK 9
/* The system's look changed - its theme, light or dark, its accent: a
   program that asks for its colours (UI_LOOK) or lays the system's
   panels in its window (WIN_DRAW's glass) draws itself again in it.
   One that does neither may let it go. */
#define WEV_LOOK    10
/* The system's controls for what the program said it plays
   (SYS64_NOW_PLAYING): val WEV_MEDIA_PLAY or WEV_MEDIA_PAUSE */
#define WEV_MEDIA   11
#define WEV_MEDIA_PLAY  1
#define WEV_MEDIA_PAUSE 2
/* A note the program sent (SYS64_NOTE) was answered: x is its number,
   val WEV_NOTE_OPENED (clicked where it waits, in Threads - its window
   is brought up) or 1 or 2, the action clicked */
#define WEV_NOTE    12
#define WEV_NOTE_OPENED 0
/* A theme was clicked in the window's theme bar (win_theme_bar): val
   0 the dark one (Night), 1 the light one (Linen). The desktop has
   already moved the choice there. */
#define WEV_THEME   13
/* Back - a phone's swipe in from the left edge, or Android's back
   button - for a window that said it takes it (SYS64_WIN_BACK): the
   program goes back a step itself (a page in its history, a sheet it
   shows) instead of the phone going home */
#define WEV_BACK    14
/* Two fingers on a touchscreen, in a window's content: x and y the
   point between them, val how far apart they are, in the window's
   pixels. The first finger's WEV_PRESS came before it, and the touch's
   WEV_RELEASE ends it as any touch's does; in between the first finger
   has no WEV_DRAGs of its own. val 0: the second finger lifted (or
   the first did) - the pinch is over. A program that does not zoom
   can let them go. */
#define WEV_PINCH   15
/* A window's own input, for a program that plays rather than is typed
   at - when it asked for it with win_input():
   WEV_KEYDOWN, WEV_KEYUP: val the key's HID usage (the keyboard page of
     the USB HID Usage Tables, whatever keyboard it was), x the WEV_MOD_*
     held. A key held down on a PS/2 keyboard repeats its WEV_KEYDOWN.
     The character it types still comes as WEV_KEY, after it.
   WEV_MOVE: x, y where the pointer is in the content - while a button
     is held, wherever it is, even outside.
   WEV_BUTTON: val the button (1 left, 2 right, 4 middle) or'ed with
     WEV_BUTTON_DOWN when it went down, and the WEV_MOD_* held; x, y
     where.
   WEV_MOTION: x, y how far the hand moved the pointer the window holds
     (WIN_INPUT_CAPTURE), in the mouse's own counts.
   WEV_FOCUS: val 1 the window has the keys, 0 it no longer has: what
     it thought held is not any more (the key ups went elsewhere).
   WEV_LEAVE: the pointer is no longer over the window - it went
     elsewhere, or something came over it (the lock, the menu); the
     next WEV_MOVE is the pointer back. */
#define WEV_KEYDOWN 16
#define WEV_KEYUP   17
#define WEV_MOVE    18
#define WEV_BUTTON  19
#define WEV_MOTION  20
#define WEV_FOCUS   21
#define WEV_LEAVE   22
#define WEV_BUTTON_DOWN 0x80
/* What win_input asks for. CAPTURE: the pointer is the window's while
   it has the focus - not drawn, kept in the middle, its movement told
   as WEV_MOTION; the window gives it back by asking without it. */
#define WIN_INPUT_KEYS    1
#define WIN_INPUT_POINTER 2
#define WIN_INPUT_CAPTURE 4
/* What a WEV_PRESS's val holds besides its buttons: the press came
   soon after the last one ended, near it - the second of a double tap
   (the phone's shell says so; it has the finger's own times, which a
   program reading its events late does not) */
#define WEV_PRESS_AGAIN 0x1000
/* What a WEV_CLICK's val holds above its buttons: the modifiers held
   with the click */
#define WEV_MOD_SHIFT 0x100
#define WEV_MOD_CTRL  0x200
#define WEV_MOD_ALT   0x400
struct win_event {
    int32_t type;          /* WEV_* */
    int32_t x, y;          /* coordinates relative to the content area */
    int32_t val;           /* a mask of buttons or a character code */
};

/* The time from the CMOS clock. The field layout has to match struct
   rtc_time in the kernel - it travels through the system call as a bare
   block of bytes. */
struct time64 {
    uint16_t rok;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
} __attribute__((packed));

static inline int64_t sys_time(struct time64 *t)
{
    return syscall64(SYS64_TIME, (int64_t)(uintptr_t)t, 0);
}

/* The machine's state: how much memory there is, how much is used, how
   long it has been running. The layout has to match the one in
   kernel64/syscall64.c. */
struct sysinfo64 {
    uint32_t ram_kib;
    uint32_t used_kib;
    uint32_t uptime_s;
};

static inline int64_t sys_sysinfo(struct sysinfo64 *out)
{
    return syscall64(SYS64_SYSINFO, (int64_t)(uintptr_t)out, 0);
}

#define SYS64_FTRUNCATE 88

/* Memory that is no file's: a descriptor of size 0 whose pages the
   kernel makes, zeroed, as it grows (kernel/ipc.c). Mapped by nobody,
   they are nothing the swap file can take. */
static inline int sys_memfd(void)
{
    return (int)syscall64_3(SYS64_IPC, 6 /* IPC_MEMFD */, 0, 0);
}

/* A file or a memfd made 'size' bytes long: 0, or below 0 */
static inline int64_t sys_ftruncate(int fd, uint64_t size)
{
    return syscall64(SYS64_FTRUNCATE, fd, (int64_t)size);
}

/* A file seen as memory.
 *
 * Returns the address at which the file's contents are visible and
 * writes out its size. No page is created right away - the bytes come
 * from disk under your fingers, so mapping a large file costs as much
 * as a list of its blocks. This version is read-only: an attempted
 * write ends in a protection fault rather than in data quietly getting
 * lost. */
static inline const void *sys_mmap_file(const char *name, uint64_t *size)
{
    int64_t r = syscall64_4(SYS64_MMAP_FILE, (int64_t)(uintptr_t)name,
                            (int64_t)ustrlen(name),
                            (int64_t)(uintptr_t)size, 0);
    return r <= 0 ? (const void *)0 : (const void *)(uintptr_t)r;
}

/* The same, but with write permission: changes in memory go back to
 * the file. Not right away - only at sys_msync or when the process
 * exits. */
static inline void *sys_mmap_file_w(const char *name, uint64_t *size)
{
    int64_t r = syscall64_4(SYS64_MMAP_FILE, (int64_t)(uintptr_t)name,
                            (int64_t)ustrlen(name),
                            (int64_t)(uintptr_t)size, 1);
    return r <= 0 ? (void *)0 : (void *)(uintptr_t)r;
}

/* Which processor core the program is running on right now */
static inline int64_t sys_core(void)
{
    return syscall64(SYS64_CORE, 0, 0);
}

/* Fresh, zeroed memory of the process: returns the address or NULL.
 * Nothing is allocated on asking - only the addresses are reserved,
 * and the pages appear the moment they are touched. */
static inline void *sys_mmap(uint64_t size)
{
    return (void *)(uintptr_t)syscall64(SYS64_MMAP, (int64_t)size, 0);
}

/* A thread in the same process: it sees the same memory, and has its
 * own stack. 'entry' is a void(*)(void*) function of this program.
 * Returns its task number or -1.
 *
 * A thread carries the process's right to run on any core, so two of
 * them really can stand in one address space at once - and a mapping
 * changed by one of them reaches the cores running the others. */
static inline int64_t sys_thread(void (*entry)(void *), void *arg)
{
    return syscall64(SYS64_THREAD, (int64_t)(uintptr_t)entry,
                     (int64_t)(uintptr_t)arg);
}

/* Flushes to their files the changed pages of writable mappings.
 * Returns how many pages went out to disk - a page untouched since
 * last time costs nothing, because it is the processor that says which
 * ones are dirty. */
static inline int64_t sys_msync(void)
{
    return syscall64(SYS64_MSYNC, 0, 0);
}

/* Shared memory by key.
 *
 * The same key means the same physical memory - two processes get it
 * at their own addresses but write into the same place. Returns the
 * address, or zero when it failed. */
static inline void *sys_shm(int key, uint64_t size)
{
    int64_t r = syscall64(SYS64_SHM, key, (int64_t)size);
    return r <= 0 ? (void *)0 : (void *)(uintptr_t)r;
}

/* Creates a window with a content area of cw x ch. Returns the window
   number or -1. */
static inline int64_t win_create(int cw, int ch, const char *title)
{
    return syscall64_3(SYS64_WIN_CREATE, cw, ch,
                       (int64_t)(uintptr_t)title);
}

static inline void win_rect(int win, int x, int y, int w, int h, int color)
{
    struct win_rect_cmd c = {x, y, w, h, color};
    syscall64(SYS64_WIN_RECT, win, (int64_t)(uintptr_t)&c);
}

static inline void win_text(int win, int x, int y, const char *s, int color)
{
    struct win_text_cmd c = {x, y, color, s};
    syscall64(SYS64_WIN_TEXT, win, (int64_t)(uintptr_t)&c);
}

/* Fetches a window event (non-blocking). 1 = there is one, 0 = none,
   -1 = error. */
static inline int64_t win_poll(int win, struct win_event *ev)
{
    return syscall64(SYS64_WIN_POLL, win, (int64_t)(uintptr_t)ev);
}

/* The task list, one row per call - the layout of struct psinfo64 in
   kernel64/task64.h, which hands it over as it stands. */
#define PS_NAME_MAX 16
struct psinfo {
    int pid;
    int parent;
    int state;
    int anycore;
    int ring3;
    char name[PS_NAME_MAX];
};

static inline int64_t sys_ps(int index, struct psinfo *out)
{
    return syscall64(SYS64_PS, index, (int64_t)(uintptr_t)out);
}

/* The answer to WEV_CLOSE: "I heard, and I am not closing yet" - the
   desktop stops counting down. Silence still costs the window. */
/* Renames the window - the title bar and the taskbar's hint alike. */
/* The screen's palette: 256 colours as 0x00RRGGBB - what a program
   needs to turn colours into the numbers this screen speaks. */
static inline int64_t sys_palette(uint32_t *out256)
{
    return syscall64(SYS64_PALETTE, (int64_t)(uintptr_t)out256, 0);
}

/* A block of palette indices into the window's content - a picture. */
struct win_blit_cmd {
    int32_t x, y, w, h;
    const uint8_t *pixels;
};

static inline int64_t win_blit(int win, int x, int y, int w, int h,
                               const uint8_t *pixels)
{
    struct win_blit_cmd c = { x, y, w, h, pixels };
    return syscall64(SYS64_WIN_BLIT, win, (int64_t)(uintptr_t)&c);
}

/* "From now on my pixels are colours."
 *
 * Asked once, right after the window is made. What was drawn before
 * stays drawn; what comes after goes in through win_blit32, in
 * 0x00RRGGBB. The index calls - win_rect, win_text - go on working and
 * mean the same colours they always did. */
static inline int64_t win_truecolour(int win)
{
    return syscall64(SYS64_WIN_TRUECOL, win, 0);
}

/* A block of colours into a window that asked for them. */
static inline int64_t win_blit32(int win, int x, int y, int w, int h,
                                 const uint32_t *pixels)
{
    struct win_blit_cmd c = { x, y, w, h, (const uint8_t *)pixels };
    return syscall64(SYS64_WIN_BLIT32, win, (int64_t)(uintptr_t)&c);
}

/* The same in the screen's own pixels, for a window whose pixels the
   screen draws larger (WEV_SIZE's val, bits 8-15: sixteenths of the
   panel's to one of the window's): x, y, w and h are the panel's,
   from the window's corner */
static inline int64_t win_blit_hi(int win, int x, int y, int w, int h,
                                  const uint32_t *pixels)
{
    struct win_blit_cmd c = { x, y, w, h, (const uint8_t *)pixels };
    return syscall64(SYS64_WIN_BLITHI, win, (int64_t)(uintptr_t)&c);
}

/* The program waits for typing, or no longer does: on a touchscreen
   the shell shows its keyboard, whose keys come as WEV_KEY */
struct now_playing {
    int32_t win;
    int32_t state;              /* NOW_* */
    char title[64];
};
#define NOW_NONE    0
#define NOW_PLAYING 1
#define NOW_PAUSED  2
/* Or'ed into the state: the system names what plays by the title given
   here rather than by the window's own - a music player's window is the
   player, and what plays is a song; a browser's is already named after
   its page */
#define NOW_NAMED   0x100

static inline int64_t now_playing(int win, int state, const char *title)
{
    struct now_playing np;
    np.win = win;
    np.state = state;
    int i = 0;
    for (; title && title[i] && i < (int)sizeof(np.title) - 1; i++)
        np.title[i] = title[i];
    np.title[i] = 0;
    return syscall64(SYS64_NOW_PLAYING, (int64_t)(uintptr_t)&np, 0);
}

/* A notification (SYS64_NOTE). Quiet goes straight to Threads, where
   notes wait; Normal rides the shuttle - the island - a few seconds
   first; Urgent rides until it is answered, even while Quiet is on.
   An action's label is at most 15 bytes; "" or 0 for none. */
#define NOTE_QUIET   0
#define NOTE_NORMAL  1
#define NOTE_URGENT  2
struct note64 {
    int32_t win;                /* where its answers go (WEV_NOTE) */
    int32_t weight;             /* NOTE_* */
    char title[40];             /* who or what it is from */
    char body[80];              /* its line */
    char act[2][16];
};

static inline void note_copy(char *d, const char *s, int cap)
{
    int i = 0;
    for (; s && s[i] && i < cap - 1; i++)
        d[i] = s[i];
    for (; i < cap; i++)
        d[i] = 0;
}

static inline int64_t note_send(int win, int weight, const char *title,
                                const char *body, const char *act1,
                                const char *act2)
{
    struct note64 n;
    n.win = win;
    n.weight = weight;
    note_copy(n.title, title, sizeof(n.title));
    note_copy(n.body, body, sizeof(n.body));
    note_copy(n.act[0], act1, sizeof(n.act[0]));
    note_copy(n.act[1], act2, sizeof(n.act[1]));
    return syscall64(SYS64_NOTE, (int64_t)(uintptr_t)&n, 0);
}

/* An activity on the shuttle (SYS64_SHUTTLE), one per window: a timer
   counts down from 'value' seconds, a download shows 'value' per cent
   (-1 not known), a call counts up from 'value' seconds - the desktop
   counts the seconds itself; call again to change it, SHUTTLE_END to
   take it away. dye 0x00RRGGBB, 0 = the program's own colour. */
#define SHUTTLE_END      0
#define SHUTTLE_TIMER    1
#define SHUTTLE_PROGRESS 2
#define SHUTTLE_CALL     3
struct shuttle64 {
    int32_t win;
    int32_t kind;               /* SHUTTLE_* */
    int32_t value;
    uint32_t dye;
    char title[40];
    char sub[40];               /* a call's second line */
};

static inline int64_t shuttle_set(int win, int kind, int value, uint32_t dye,
                                  const char *title, const char *sub)
{
    struct shuttle64 a;
    a.win = win;
    a.kind = kind;
    a.value = value;
    a.dye = dye;
    note_copy(a.title, title, sizeof(a.title));
    note_copy(a.sub, sub, sizeof(a.sub));
    return syscall64(SYS64_SHUTTLE, (int64_t)(uintptr_t)&a, 0);
}

/* The window to the whole screen and back (SYS64_WIN_FULL); the new
   size comes as WEV_SIZE, as any other */
static inline int64_t win_full(int win, int on)
{
    return syscall64(SYS64_WIN_FULL, win, on);
}

static inline int64_t win_keyboard(int win, int on)
{
    return syscall64(SYS64_WIN_KEYBOARD, win, on);
}

static inline int64_t win_input(int win, int flags)
{
    return syscall64(SYS64_WIN_INPUT, win, flags);
}

/* The screen's size in pixels; 0 and 0 from a kernel that cannot say */
static inline void sys_screen(int *w, int *h)
{
    int64_t r = syscall64(SYS64_SCREEN, 0, 0);
    *w = r > 0 ? (int)(r >> 32) : 0;
    *h = r > 0 ? (int)(r & 0xFFFFFFFF) : 0;
}

/* How bright the screen is, 0..100: 'percent' sets it, -1 only asks. -1
   where the system has no light to set - a monitor has its own knob. */
static inline int sys_backlight(int percent)
{
    return (int)syscall64(SYS64_BACKLIGHT, percent, 0);
}

/* The lid: 1 open, 0 closed, -1 a machine without one */
static inline int sys_lid(void)
{
    return (int)syscall64(SYS64_LID, 0, 0);
}

/* Whether back is the window's now (SYS64_WIN_BACK, WEV_BACK) */
static inline int64_t win_back(int win, int on)
{
    return syscall64(SYS64_WIN_BACK, win, on);
}

static inline int64_t win_title(int win, const char *title)
{
    return syscall64(SYS64_WIN_TITLE, win, (int64_t)(uintptr_t)title);
}

/* The theme bar: the system's two themes in the window's title bar,
   beside its name - Night | Linen under Weave, Dark | Light in the
   other styles - 'light' the one chosen (0 dark, 1 light), -1 none. A
   program asks for it when it was started with THEME_BAR_FLAG, as the
   desktop starts the programs it knows to want it; a click comes as
   WEV_THEME. -1 where windows have no title bar (the phone): the
   program then offers the choice in its own window. */
#define THEME_BAR_FLAG "--theme-bar"
static inline int64_t win_theme_bar(int win, int light)
{
    return syscall64(SYS64_WIN_THEMEBAR, win, light);
}

/* --- Volumes other than the system's: a stick's FAT -------------------
 *
 * SYS64_VOLUME (kernel/vol.c): the FAT volumes on disks other than the
 * system's, one of them mounted, and on it a name looked up, a folder
 * listed, a file read a piece at a time or written whole, a folder made
 * (with the ones missing on the way), a file taken away. Paths on the
 * volume are absolute: "/MEND/days/2030-06-13.txt".
 */
struct vol_info {
    int32_t disk;              /* which disk, from 0 */
    uint32_t lba;              /* where the volume starts on it */
    uint32_t kib_total, kib_free;
    char label[16];            /* the volume's label, or "" */
    char kind[8];              /* "FAT32", "FAT16", "FAT12" */
    char where[24];            /* the driver behind the disk: "USB", ... */
};
struct vol_entry {
    uint32_t size;
    int32_t is_dir;
    char name[64];
};

/* The same sticks and cards as folders any call takes: /media/NAME,
   there for as long as they are plugged in. What a program that shows
   places to keep files wants to know of each. */
struct media_info {
    char path[48];             /* "/media/KINGSTON"; "" = not readable here */
    char name[24];
    char where[24];            /* the driver behind it: "SD card", ... */
    char kind[16];             /* "FAT32", ..., "exFAT", "NTFS",
                                  "BitLocker"; "" = a medium nothing was
                                  recognized on */
    uint64_t total, free;      /* bytes; free = ~0 while not counted */
    uint64_t medium_bytes;     /* the stick or card it is on */
    uint32_t medium;           /* and its number, for vol_format; 0 = not
                                  that kind of disk */
    uint32_t is_card;
    uint32_t read_only;        /* nothing on it can be changed (NTFS) */
    uint32_t zero;
};
/* The index-th: 1, or 0 past the last. With 'count' its free space is
   counted, which on a large card takes a moment the first time. */
static inline int vol_media(int index, struct media_info *out, int count)
{
    return (int)syscall64_4(SYS64_VOLUME, 9, index, (int64_t)(uintptr_t)out,
                            count);
}

/* Everything on a stick or a card erased, every volume on it, and one
   empty one made: 0, or -errno. ENOENT: it is not plugged in any more,
   or is the system's own; EINVAL: a name such a volume cannot have, of
   eleven characters at most; ENOSPC: not of a size for that kind;
   EROFS: it cannot be written to. Takes seconds on a slow stick. */
#define VOL_FAT32 0
#define VOL_EXFAT 1
static inline int vol_format(uint32_t medium, int kind, const char *name)
{
    return (int)syscall64_4(SYS64_VOLUME, 10, medium, kind,
                            (int64_t)(uintptr_t)name);
}

static inline int vol_list(struct vol_info *out, int max)
{
    return (int)syscall64_4(SYS64_VOLUME, 0, (int64_t)(uintptr_t)out, max, 0);
}
/* How full the system's disk is: out[0] bytes used, out[1] in all */
static inline int sys_fs_usage(uint64_t out[2])
{
    return (int)syscall64(SYS64_FS_USAGE, (int64_t)(uintptr_t)out, 0);
}

/* A task and what it has used - the layout of struct procstat64 in
   kernel64/task64.h. cpu_ticks: timer ticks it was found running on,
   'hz' of struct machstat a second on each core; mem_bytes: its
   program's pages, on the program's first thread only (0 on the
   others); net_bytes: through its sockets. */
struct procstat {
    int pid;
    int tgid;                    /* the program it is a thread of */
    int parent;
    int state;
    int ring3;
    int core_idle;               /* a core's idle thread */
    char name[PS_NAME_MAX];
    uint64_t cpu_ticks;
    uint64_t mem_bytes;
    uint64_t net_bytes;
};

static inline int sys_procstat(int index, struct procstat *out)
{
    return (int)syscall64(SYS64_PROCSTAT, index, (int64_t)(uintptr_t)out);
}

/* The machine's - kernel64/syscall64.h's struct machstat64 */
#define MACHSTAT_CORES 8
struct machstat {
    uint32_t cores;
    uint32_t hz;
    uint64_t ticks[MACHSTAT_CORES];
    uint64_t busy[MACHSTAT_CORES];
    uint64_t disk_read, disk_written;
    uint64_t net_rx, net_tx;
    uint32_t ram_kib, used_kib;
    char disk[16];
    char net[24];
};

static inline int sys_machstat(struct machstat *out)
{
    return (int)syscall64(SYS64_MACHSTAT, (int64_t)(uintptr_t)out, 0);
}

static inline int64_t sys_klog(char *buf, uint64_t len)
{
    return syscall64(SYS64_KLOG, (int64_t)(uintptr_t)buf, (int64_t)len);
}

static inline int sys_sync(void)
{
    return (int)syscall64(SYS64_SYNC, 0, 0);
}

static inline int sys_kiosk(int op, int arg)
{
    return (int)syscall64(SYS64_KIOSK, op, arg);
}

static inline int vol_mount(int disk, uint32_t lba)
{
    return (int)syscall64_4(SYS64_VOLUME, 1, disk, lba, 0);
}
static inline void vol_umount(void)
{
    syscall64_4(SYS64_VOLUME, 2, 0, 0, 0);
}
/* 1 there, 0 not there, -1 nothing mounted */
static inline int vol_stat(const char *path, struct vol_entry *out)
{
    return (int)syscall64_4(SYS64_VOLUME, 3, (int64_t)(uintptr_t)path,
                            (int64_t)(uintptr_t)out, 0);
}
/* the index-th entry of a folder: 1 one, 0 the end, -1 no such folder */
static inline int vol_dir(const char *path, int index, struct vol_entry *out)
{
    return (int)syscall64_4(SYS64_VOLUME, 4, (int64_t)(uintptr_t)path, index,
                            (int64_t)(uintptr_t)out);
}
static inline int vol_read(const char *path, uint32_t off, void *buf,
                           uint32_t len)
{
    struct { uint32_t off, len; uint64_t buf; } rq = { off, len,
        (uint64_t)(uintptr_t)buf };
    return (int)syscall64_4(SYS64_VOLUME, 5, (int64_t)(uintptr_t)path,
                            (int64_t)(uintptr_t)&rq, 0);
}
/* a whole file, made or replaced */
static inline int vol_write(const char *path, const void *data, uint32_t len)
{
    return (int)syscall64_4(SYS64_VOLUME, 6, (int64_t)(uintptr_t)path,
                            (int64_t)(uintptr_t)data, len);
}
static inline int vol_mkdir(const char *path)
{
    return (int)syscall64_4(SYS64_VOLUME, 7, (int64_t)(uintptr_t)path, 0, 0);
}
static inline int vol_unlink(const char *path)
{
    return (int)syscall64_4(SYS64_VOLUME, 8, (int64_t)(uintptr_t)path, 0, 0);
}

static inline int64_t win_keep(int win)
{
    return syscall64(SYS64_WIN_KEEP, win, 0);
}

#endif
