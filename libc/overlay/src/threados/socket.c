/* musl on ThreadOS 64: BSD sockets over the kernel's TCP and UDP
 *
 * The kernel has connections and UDP sockets of its own, numbered apart
 * from file descriptors and spoken to by calls of their own
 * (kernel64/syscall64.h). A C program wants them to be descriptors:
 * socket() gives a number, read() and write() and close() work on it,
 * and poll() waits on it beside files. So the numbers are made here.
 * A socket is a descriptor from SOCK_BASE up - above every number the
 * kernel hands out - and every call that takes a descriptor asks here
 * first (__tos_net_owns).
 *
 * IPv4 only, as the kernel is. A blocking call waits in short steps,
 * so a signal is seen between them. poll() and select() look at every
 * descriptor in turn and sleep a tick between rounds: a file or a pipe
 * counts as always ready, a socket as the kernel says (SYS64_TCP_POLL,
 * SYS64_UDP_POLL). Unix socket pairs and pipes are the kernel's own
 * descriptors (unix.c); a poll on those alone sleeps until one of them
 * changes.
 *
 * Name lookups are musl's own resolver, which reads /etc/resolv.conf.
 * A ThreadOS disk has none, so when there is no such file a read-only
 * one is made up here from the name server the network was given.
 */

#include <dirent.h>
#include <errno.h>
#include <stddef.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include "syscall.h"
#include "kstat.h"

#define NET_HIDDEN __attribute__((__visibility__("hidden")))

#define T_SLEEP      4
#define T_TICKS      5
#define T_FDINFO    74
#define T_NETINFO   23
#define T_UDP_OPEN  24
#define T_UDP_SEND  25
#define T_UDP_RECV  26
#define T_UDP_CLOSE 27
#define T_TCP_SEND  29
#define T_TCP_CLOSE 31
#define T_TCP_LISTEN 90
#define T_TCP_ACCEPT 91
#define T_TCP_POLL   92
#define T_TCP_START  93
#define T_TCP_RECVT  94
#define T_TCP_ADDR   95
#define T_UDP_POLL   96
#define T_UDP_PORT   97
#define T_GETRANDOM  98
#define T_READ      12
#define T_OPEN      13
#define T_CLOSE     14
#define T_INITRD_READ 76
#define T_TRYWAIT   48

/* kernel/include/tcp.h */
#define P_IN        0x01
#define P_OUT       0x02
#define P_EOF       0x04
#define P_ERROR     0x08
#define P_CONNECTED 0x10
#define P_ACCEPT    0x20

#define T_HZ      100
#define T_FDS     256                /* the kernel's descriptors */
#define CHUNK     1400               /* the most one TCP or UDP call moves */
#define SOCK_BASE 512                /* above them, under FD_SETSIZE */
#define SOCKS     32
#define VFILE_BASE (SOCK_BASE + SOCKS)
/* Made-up files and directories open at once: a walk through a tree by
   descriptors (Python's shutil.rmtree, os.fwalk) holds one for each
   directory between the top and where it is */
#define VFILES    64

/* unix.c */
NET_HIDDEN int __tos_unix_owns(long fd);
NET_HIDDEN long __tos_unix_pair(long type, long proto, int *sv);
NET_HIDDEN long __tos_unix(long n, long fd, long b, long c, long d, long e,
                           long f);
NET_HIDDEN short __tos_unix_events(int fd, short want);
NET_HIDDEN short __tos_pipe_events(int fd, short want, int writer);
NET_HIDDEN void __tos_unix_wait(const int *fds, int n, long ms);
/* syscall.c: what the file system says is at a path */
NET_HIDDEN long __tos_stat_path(const char *path, struct kstat *st);
NET_HIDDEN int __tos_unix_want(int fd, short events);

#define K_PIPE_R 2                   /* FDK_POTOK_R, kernel64/task64.h */
#define K_PIPE_W 3
#define K_USOCK  4

#include "tos.h"

static void touch(const void *p, size_t len)
{
	const volatile char *c = p;
	if (!len)
		return;
	for (size_t off = 0; off < len; off += 4096 - ((size_t)(c + off) & 4095))
		(void)c[off];
	(void)c[len - 1];
}

/* kernel64/syscall64.c's description of an address */
struct t_udp { int sock; unsigned ip; unsigned short port, pad; unsigned timeout; };

enum { S_NEW, S_CONNECTING, S_CONNECTED, S_LISTENING, S_FAILED };

static struct sk {
	unsigned char used, stream, state, nonblock;
	int kid;                         /* the kernel's number, -1 = none yet */
	int err;                         /* what SO_ERROR will say */
	unsigned short lport;            /* bound, host order */
	unsigned rip;                    /* the peer, host order */
	unsigned short rport;
} socks[SOCKS];

static volatile int sock_lock;

static void lock(void)
{
	while (__atomic_exchange_n(&sock_lock, 1, __ATOMIC_ACQUIRE))
		tos(T_SLEEP, 0, 0, 0, 0);
}

static void unlock(void)
{
	__atomic_store_n(&sock_lock, 0, __ATOMIC_RELEASE);
}

/* Held across a fork, so that the child's copy is not taken while
   another thread is half way through the table (syscall.c,
   fork_whole) */
NET_HIDDEN void __tos_net_atfork(int before)
{
	if (before)
		lock();
	else
		unlock();
}

static struct sk *sock_of(long fd)
{
	if (fd < SOCK_BASE || fd >= SOCK_BASE + SOCKS)
		return 0;
	struct sk *s = &socks[fd - SOCK_BASE];
	return s->used ? s : 0;
}

/* --- Made-up files: /etc/resolv.conf, /dev/urandom, the CA bundle -- */

/* random: /dev/urandom or /dev/random, whose every read is the
   kernel's generator (kernel/random.c). Libraries that do not know
   musl has getrandom() - Mbed TLS asks for it only from glibc - open
   the file instead.
   big: a file too large for data[], on the heap - the CA bundle.
   dir: a directory's entries, as getdents64 hands them out (big), and
   path: where that directory is, whole from the root - what openat and
   the other calls given a directory's descriptor take a name beside,
   and what fstat on it asks the file system about. */
static struct vf {
	int used, random, dir;
	char data[64];
	char *big;
	char *path;
	int len, pos;
} vfiles[VFILES];

static struct vf *vfile_of(long fd)
{
	if (fd < VFILE_BASE || fd >= VFILE_BASE + VFILES)
		return 0;
	struct vf *v = &vfiles[fd - VFILE_BASE];
	return v->used ? v : 0;
}

/* --- pidfds -------------------------------------------------------------
 *
 * A descriptor that turns readable when a child ends (pidfd_open), and
 * waitid(P_PIDFD) on it: that is how GLib watches its children - and
 * WebKit its web and network processes - rather than by SIGCHLD, which
 * ThreadOS does not send. The kernel has no such descriptor: whether
 * the child has ended is asked when poll looks (SYS64_TRYWAIT), and its
 * exit code kept here from then on. */
#define PIDFD_BASE (VFILE_BASE + VFILES)
#define PIDFDS     32

static struct pf {
	unsigned char used, ended;
	int pid, code;
} pidfds[PIDFDS];

static struct pf *pidfd_of(long fd)
{
	if (fd < PIDFD_BASE || fd >= PIDFD_BASE + PIDFDS)
		return 0;
	struct pf *p = &pidfds[fd - PIDFD_BASE];
	return p->used ? p : 0;
}

static int pidfd_ended(struct pf *p)
{
	if (!p->ended) {
		int code = 0;
		long r = tos(T_TRYWAIT, p->pid, (long)&code, 0, 0);
		if (r != -3) {           /* -3: still running */
			p->ended = 1;
			p->code = r == 0 ? code : 0;   /* (gone already: no code) */
		}
	}
	return p->ended;
}

static long pidfd_open(long pid, long flags)
{
	if (pid <= 0 || (flags & ~O_NONBLOCK))
		return -EINVAL;
	int code = 0;
	long r = tos(T_TRYWAIT, pid, (long)&code, 0, 0);
	if (r != 0 && r != -3)
		return -ESRCH;           /* not a child of ours */
	lock();
	for (int i = 0; i < PIDFDS; i++)
		if (!pidfds[i].used) {
			pidfds[i] = (struct pf){ 1, r == 0, (int)pid, code };
			unlock();
			return PIDFD_BASE + i;
		}
	unlock();
	return -EMFILE;
}

static long pidfd_waitid(long fd, siginfo_t *info, long options)
{
	struct pf *p = pidfd_of(fd);
	if (!p)
		return -EBADF;
	if (!(options & WEXITED))
		return -EINVAL;
	while (!pidfd_ended(p)) {
		if (options & WNOHANG) {
			if (info) {
				touch(info, sizeof(*info));
				memset(info, 0, sizeof(*info));
			}
			return 0;
		}
		tos(T_SLEEP, 10, 0, 0, 0);
	}
	if (info) {
		touch(info, sizeof(*info));
		memset(info, 0, sizeof(*info));
		info->si_signo = SIGCHLD;
		info->si_pid = p->pid;
		/* -1 is the kernel's "killed" (task64_kill) */
		info->si_code = p->code < 0 ? CLD_KILLED : CLD_EXITED;
		info->si_status = p->code < 0 ? SIGKILL : (p->code & 0xff);
	}
	return 0;
}

static int put_ip(char *out, unsigned ip)
{
	int n = 0;
	for (int i = 3; i >= 0; i--) {
		unsigned b = (ip >> (i * 8)) & 255;
		if (b >= 100)
			out[n++] = '0' + b / 100;
		if (b >= 10)
			out[n++] = '0' + b / 10 % 10;
		out[n++] = '0' + b % 10;
		if (i)
			out[n++] = '.';
	}
	return n;
}

static long vfile_new(int random)
{
	lock();
	for (int i = 0; i < VFILES; i++) {
		if (vfiles[i].used)
			continue;
		memset(&vfiles[i], 0, sizeof(vfiles[i]));
		vfiles[i].used = 1;
		vfiles[i].random = random;
		unlock();
		return VFILE_BASE + i;
	}
	unlock();
	return -EMFILE;
}

/* --- Directories ------------------------------------------------------
 *
 * opendir() and readdir(): musl opens the directory and reads Linux's
 * records from it (getdents64). The kernel lists a directory by its
 * path, an entry a call from a cursor it hands back (SYS64_READDIR2):
 * opening one lists it whole into records here, and readdir then hands
 * out that list. (It used to go into the directory and list the working
 * one, changing the process's working directory for a moment - a
 * thread opening a relative path in that moment missed.) */
#define T_READDIR2 116
#define T_FSERRNO  130               /* why the last file call failed */
#define T_DT_DIR     2
#ifndef DT_DIR                       /* (<dirent.h> has them for BSD and GNU) */
#define DT_DIR 4
#define DT_REG 8
#endif

/* kernel64/syscall64.h's struct dirent2_64 */
struct k_dirent2 {
	unsigned long size, ino;
	unsigned type, name_len;
	char name[256];
};

static int add_record(char **buf, int *len, int *cap, const char *name,
                      unsigned char type, long ino)
{
	size_t n = strlen(name);
	int reclen = (int)((offsetof(struct dirent, d_name) + n + 1 + 7) & ~7UL);
	if (*len + reclen > *cap) {
		int want = (*len + reclen) * 2;
		char *more = realloc(*buf, want);
		if (!more)
			return -1;
		*buf = more;
		*cap = want;
	}
	struct dirent *d = (struct dirent *)(*buf + *len);
	memset(d, 0, reclen);
	d->d_ino = ino;
	d->d_off = *len + reclen;          /* where the next one starts */
	d->d_reclen = reclen;
	d->d_type = type;
	memcpy(d->d_name, name, n + 1);
	*len += reclen;
	return 0;
}

/* --- The system's fonts, where Linux programs look for them -----------
 *
 * The desktop's three fonts (fonts/, cut out of DejaVu) are in the
 * initrd. A program that finds its fonts through fontconfig - WebKit's
 * web process - wants them as files in a directory, and a configuration
 * that names it: so FONT_DIR lists them, opening one there reads it out
 * of the initrd, and FONTS_CONF names the directory and says which of
 * them stands for sans-serif, serif and monospace - and for a family
 * the system does not have (Helvetica), the sans. The bold face is a
 * family of its own in its file ("DejaVu Sans Bold ThreadOS"); the
 * configuration makes it the bold of "DejaVu Sans ThreadOS", so a page
 * asking for bold gets it and not a face drawn thicker. fontconfig's
 * own default is a path where the libraries were built, so a program
 * is pointed here by FONTCONFIG_FILE (apps/webkit/wpewebproc.cpp sets
 * it).
 */
#define FONT_DIR   "/usr/share/fonts/threados"
#define FONTS_CONF "/etc/fonts/fonts.conf"
#define FONT_MAX   (4 << 20)

static const char *const font_files[] = { "sans.ttf", "bold.ttf", "mono.ttf" };
#define FONT_FILES ((int)(sizeof(font_files) / sizeof(font_files[0])))

static const char fonts_conf[] =
	"<?xml version=\"1.0\"?>\n"
	"<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
	"<fontconfig>\n"
	"  <dir>" FONT_DIR "</dir>\n"
	"  <match target=\"scan\">\n"
	"    <test name=\"family\"><string>DejaVu Sans Bold ThreadOS</string></test>\n"
	"    <edit name=\"family\" mode=\"assign\" binding=\"same\">"
	"<string>DejaVu Sans ThreadOS</string></edit>\n"
	"  </match>\n"
	"  <alias><family>sans-serif</family>"
	"<prefer><family>DejaVu Sans ThreadOS</family></prefer></alias>\n"
	"  <alias><family>serif</family>"
	"<prefer><family>DejaVu Sans ThreadOS</family></prefer></alias>\n"
	"  <alias><family>monospace</family>"
	"<prefer><family>DejaVu Sans Mono ThreadOS</family></prefer></alias>\n"
	"  <match target=\"pattern\">\n"
	"    <edit name=\"family\" mode=\"append_last\">"
	"<string>DejaVu Sans ThreadOS</string></edit>\n"
	"  </match>\n"
	"</fontconfig>\n";

static int is_font_dir(const char *path)
{
	return !strcmp(path, FONT_DIR) || !strcmp(path, FONT_DIR "/");
}

/* Which of the fonts a path names, or -1 */
static int font_of(const char *path)
{
	size_t n = sizeof(FONT_DIR) - 1;
	if (strncmp(path, FONT_DIR "/", n + 1))
		return -1;
	for (int i = 0; i < FONT_FILES; i++)
		if (!strcmp(path + n + 1, font_files[i]))
			return i;
	return -1;
}

/* A file of the initrd, whole, on the heap; its length, or -ENOENT */
static long initrd_file(const char *name, char **out)
{
	char *buf = malloc(FONT_MAX);
	if (!buf)
		return -ENOMEM;
	touch(buf, FONT_MAX);
	long n = tos(T_INITRD_READ, (long)name, strlen(name), (long)buf,
	             FONT_MAX);
	if (n <= 0) {
		free(buf);
		return -ENOENT;
	}
	char *fit = realloc(buf, n);
	*out = fit ? fit : buf;
	return n;
}

static long vfile_of_buffer(char *buf, long n)
{
	long fd = vfile_new(0);
	if (fd < 0) {
		free(buf);
		return fd;
	}
	struct vf *v = &vfiles[fd - VFILE_BASE];
	v->big = buf;
	v->len = (int)n;
	return fd;
}

static long open_font(int i)
{
	char *buf;
	long n = initrd_file(font_files[i], &buf);
	return n < 0 ? n : vfile_of_buffer(buf, n);
}

/* --- Which type a file is: /usr/share/mime/globs2 ------------------
 *
 * GLib (g_content_type_guess) and WebKit (its MIME registry - a video's
 * controls make their icons with it, "image/svg+xml" for "Play.svg")
 * ask shared-mime-info's database which type a file's name says it is.
 * ThreadOS has none, so they heard "unknown" and the controls drew no
 * icons. This is the part of one they need: the web's types, by their
 * extensions, in the database's own globs2 format (weight, type,
 * pattern) - the types freedesktop.org's database gives them. */
#define MIME_GLOBS "/usr/share/mime/globs2"

static const char mime_globs[] =
	"# ThreadOS's types by name (libc/overlay/src/threados/socket.c)\n"
	"50:image/svg+xml:*.svg\n"
	"50:image/png:*.png\n"
	"50:image/jpeg:*.jpg\n"
	"50:image/jpeg:*.jpeg\n"
	"50:image/gif:*.gif\n"
	"50:image/webp:*.webp\n"
	"50:image/vnd.microsoft.icon:*.ico\n"
	"50:image/bmp:*.bmp\n"
	"50:image/avif:*.avif\n"
	"50:video/mp4:*.mp4\n"
	"50:video/mp4:*.m4v\n"
	"50:video/webm:*.webm\n"
	"50:video/x-matroska:*.mkv\n"
	"50:video/quicktime:*.mov\n"
	"50:audio/mpeg:*.mp3\n"
	"50:audio/mp4:*.m4a\n"
	"50:audio/aac:*.aac\n"
	"50:audio/ogg:*.ogg\n"
	"50:audio/ogg:*.oga\n"
	"50:audio/ogg:*.opus\n"
	"50:audio/flac:*.flac\n"
	"50:audio/vnd.wave:*.wav\n"
	"50:text/html:*.html\n"
	"50:text/html:*.htm\n"
	"50:application/xhtml+xml:*.xhtml\n"
	"50:text/css:*.css\n"
	"50:text/javascript:*.js\n"
	"50:text/javascript:*.mjs\n"
	"50:application/json:*.json\n"
	"50:application/xml:*.xml\n"
	"50:text/plain:*.txt\n"
	"50:text/csv:*.csv\n"
	"50:text/markdown:*.md\n"
	"50:text/vtt:*.vtt\n"
	"50:application/pdf:*.pdf\n"
	"50:application/wasm:*.wasm\n"
	"50:font/woff:*.woff\n"
	"50:font/woff2:*.woff2\n"
	"50:font/ttf:*.ttf\n"
	"50:font/otf:*.otf\n"
	"50:application/zip:*.zip\n"
	"50:application/gzip:*.gz\n"
	;

static long open_mime_globs(void)
{
	char *buf = malloc(sizeof(mime_globs));
	if (!buf)
		return -ENOMEM;
	memcpy(buf, mime_globs, sizeof(mime_globs) - 1);
	return vfile_of_buffer(buf, sizeof(mime_globs) - 1);
}

static long open_fonts_conf(void)
{
	char *buf = malloc(sizeof(fonts_conf));
	if (!buf)
		return -ENOMEM;
	memcpy(buf, fonts_conf, sizeof(fonts_conf) - 1);
	return vfile_of_buffer(buf, sizeof(fonts_conf) - 1);
}

/* A path as Linux reads it, every run of slashes one: what asks for a
   made-up file may build its name from parts that each end in one
   (GLib's xdgmime asks for "/usr/share//mime//globs2") */
static const char *one_slash(const char *path, char *out, size_t cap)
{
	size_t n = 0;
	for (; *path && n + 1 < cap; path++)
		if (*path != '/' || !n || out[n - 1] != '/')
			out[n++] = *path;
	out[n] = 0;
	return out;
}

/* stat() of the fonts, their directory and the configuration */
NET_HIDDEN long __tos_stat_virtual(const char *path, struct kstat *st)
{
	char tidy[1024];
	path = one_slash(path, tidy, sizeof(tidy));
	long size;
	unsigned mode = S_IFREG | 0444;
	int i = font_of(path);
	if (is_font_dir(path)) {
		mode = S_IFDIR | 0555;
		size = 0;
	} else if (i >= 0) {
		char *buf;
		size = initrd_file(font_files[i], &buf);
		if (size < 0)
			return size;
		free(buf);
	} else if (!strcmp(path, FONTS_CONF)) {
		size = sizeof(fonts_conf) - 1;
	} else if (!strcmp(path, MIME_GLOBS)) {
		size = sizeof(mime_globs) - 1;
	} else {
		return -ENOENT;
	}
	memset(st, 0, sizeof(*st));
	st->st_mode = mode;
	st->st_nlink = 1;
	st->st_ino = 6000 + (i >= 0 ? i : is_font_dir(path) ? 10 :
	                     !strcmp(path, MIME_GLOBS) ? 12 : 11);
	st->st_size = size;
	st->st_blksize = 4096;
	st->st_blocks = (size + 511) / 512;
	return 0;
}

static long open_font_dir(void)
{
	char *buf = NULL;
	int len = 0, cap = 0;
	int bad = add_record(&buf, &len, &cap, ".", DT_DIR, 6010) ||
	          add_record(&buf, &len, &cap, "..", DT_DIR, 2);
	for (int i = 0; !bad && i < FONT_FILES; i++)
		bad = add_record(&buf, &len, &cap, font_files[i], DT_REG,
		                 6000 + i);
	if (bad) {
		free(buf);
		return -ENOMEM;
	}
	long fd = vfile_of_buffer(buf, len);
	if (fd >= 0) {
		vfiles[fd - VFILE_BASE].dir = 1;
		vfiles[fd - VFILE_BASE].path = strdup(FONT_DIR);
	}
	return fd;
}

/* The path is whole from the root (syscall.c makes it so): it is kept
   for as long as the descriptor is open, and a name beside the
   descriptor means the same after a chdir as before */
NET_HIDDEN long __tos_open_dir(const char *path)
{
	if (is_font_dir(path))
		return open_font_dir();
	char *keep = strdup(path);
	if (!keep)
		return -ENOMEM;
	char *buf = NULL;
	int len = 0, cap = 0;
	int bad = add_record(&buf, &len, &cap, ".", DT_DIR, 1) ||
	          add_record(&buf, &len, &cap, "..", DT_DIR, 2);
	struct k_dirent2 e;
	unsigned long cursor = 0;
	touch(&e, sizeof(e));
	touch(&cursor, sizeof(cursor));
	long got;
	while (!bad && (got = tos(T_READDIR2, (long)path, strlen(path),
	                          (long)&cursor, (long)&e)) == 1) {
		e.name[sizeof(e.name) - 1] = 0;
		bad = add_record(&buf, &len, &cap, e.name,
		                 e.type == T_DT_DIR ? DT_DIR : DT_REG, (long)e.ino);
	}
	/* the first call says whether it is a directory one may list; an
	   empty one ends at once with 0 */
	if (!bad && got < 0 && !cursor) {
		free(buf);
		free(keep);
		long why = tos(T_FSERRNO, 0, 0, 0, 0);
		return why > 0 && why < 4096 ? -why : -ENOTDIR;
	}
	if (bad) {
		free(buf);
		free(keep);
		return -ENOMEM;
	}
	long fd = vfile_new(0);
	if (fd < 0) {
		free(buf);
		free(keep);
		return fd;
	}
	struct vf *v = &vfiles[fd - VFILE_BASE];
	v->dir = 1;
	v->big = buf;
	v->len = len;
	v->path = keep;
	return fd;
}

/* The directory a descriptor stands for, or 0 when it is none of these */
NET_HIDDEN const char *__tos_dir_path(long fd)
{
	struct vf *v = vfile_of(fd);
	return v && v->dir ? v->path : 0;
}

/* A second descriptor for the same thing (F_DUPFD): a copy, with its
   own position - which is what readdir on a copy of a directory's
   descriptor wants (Python's scandir on a descriptor duplicates it
   and lists the copy). Nothing here is written through a descriptor,
   so the copy cannot say anything the first would not. */
static long vfile_dup(const struct vf *v)
{
	char *big = 0, *path = 0;
	if (v->big && !(big = malloc(v->len ? v->len : 1)))
		return -ENOMEM;
	if (v->big)
		memcpy(big, v->big, v->len);
	if (v->path && !(path = strdup(v->path))) {
		free(big);
		return -ENOMEM;
	}
	long fd = vfile_new(v->random);
	if (fd < 0) {
		free(big);
		free(path);
		return fd;
	}
	struct vf *c = &vfiles[fd - VFILE_BASE];
	c->dir = v->dir;
	memcpy(c->data, v->data, sizeof(c->data));
	c->big = big;
	c->path = path;
	c->len = v->len;
	c->pos = v->pos;
	return fd;
}

/* Whole records from where the reader stands, as many as fit */
static long dir_read(struct vf *v, char *out, long room)
{
	long done = 0;
	touch(out, room);
	while (v->pos < v->len) {
		struct dirent *d = (struct dirent *)(v->big + v->pos);
		if (done + d->d_reclen > room)
			break;
		memcpy(out + done, d, d->d_reclen);
		done += d->d_reclen;
		v->pos += d->d_reclen;
	}
	if (!done && v->pos < v->len)
		return -EINVAL;                /* not even one fits */
	return done;
}

/* --- The certificates TLS checks servers against --------------------
 *
 * Mozilla's roots, as curl.se publishes them (third_party/cacert/), are
 * in the initrd as cacert.pem, so every system has them - a live one
 * with no disk too. Programs look for them where Linux keeps them; curl
 * is built to (--with-ca-bundle) and so is much else. Roots of one's
 * own - a local network's CA - go into roots.der at the top of the
 * disk, as for the system's older TLS (user/ucert.h); they are added to
 * the bundle here, in PEM, so both kinds of program trust the same
 * roots.
 */
#define BUNDLE_MAX (1 << 20)
#define ROOTS_MAX  65536

static int is_bundle(const char *path)
{
	return !strcmp(path, "/etc/ssl/certs/ca-certificates.crt") ||
	       !strcmp(path, "/etc/ssl/cert.pem") ||
	       !strcmp(path, "/etc/pki/tls/certs/ca-bundle.crt");
}

static const char b64[] =
	"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* One DER certificate as a PEM block, 64 characters to a line. The
   length written, or 0 when it does not fit. */
static long pem_block(const unsigned char *der, long n, char *out, long room)
{
	static const char head[] = "-----BEGIN CERTIFICATE-----\n";
	static const char tail[] = "-----END CERTIFICATE-----\n";
	long need = sizeof(head) - 1 + (n + 2) / 3 * 4 + (n + 47) / 48 +
	            sizeof(tail) - 1;
	if (need > room)
		return 0;
	long at = 0, col = 0;
	memcpy(out, head, sizeof(head) - 1);
	at += sizeof(head) - 1;
	for (long i = 0; i < n; i += 3) {
		unsigned v = (unsigned)der[i] << 16;
		if (i + 1 < n) v |= (unsigned)der[i + 1] << 8;
		if (i + 2 < n) v |= der[i + 2];
		out[at++] = b64[v >> 18 & 63];
		out[at++] = b64[v >> 12 & 63];
		out[at++] = i + 1 < n ? b64[v >> 6 & 63] : '=';
		out[at++] = i + 2 < n ? b64[v & 63] : '=';
		if ((col += 4) == 64 || i + 3 >= n) {
			out[at++] = '\n';
			col = 0;
		}
	}
	memcpy(out + at, tail, sizeof(tail) - 1);
	return at + sizeof(tail) - 1;
}

/* The length of the DER element at p (tag, length, contents), or 0 */
static long der_len(const unsigned char *p, long room)
{
	if (room < 2 || p[0] != 0x30)
		return 0;
	if (p[1] < 0x80)
		return 2 + p[1] <= room ? 2 + p[1] : 0;
	int k = p[1] & 0x7F;
	if (k < 1 || k > 3 || room < 2 + k)
		return 0;
	long n = 0;
	for (int i = 0; i < k; i++)
		n = n << 8 | p[2 + i];
	return 2 + k + n <= room ? 2 + k + n : 0;
}

static long open_bundle(void)
{
	char *buf = malloc(BUNDLE_MAX);
	if (!buf)
		return -ENOMEM;
	static const char name[] = "cacert.pem";
	touch(buf, BUNDLE_MAX);
	long n = tos(T_INITRD_READ, (long)name, sizeof(name) - 1, (long)buf,
	             BUNDLE_MAX);
	if (n < 0)
		n = 0;
	/* The disk's own roots, if any, each as one more PEM block */
	long fd = tos(T_OPEN, (long)"/roots.der", 10, 0, 0);
	unsigned char *der = fd >= 0 ? malloc(ROOTS_MAX) : 0;
	if (der) {
		long got = 0, r;
		if (n && buf[n - 1] != '\n' && n < BUNDLE_MAX)
			buf[n++] = '\n';        /* a block of ours starts a line */
		while (got < ROOTS_MAX &&
		       (r = tos(T_READ, fd, (long)(der + got),
		                ROOTS_MAX - got, 0)) > 0)
			got += r;
		for (long at = 0, len; at < got &&
		     (len = der_len(der + at, got - at)) > 0; at += len) {
			long w = pem_block(der + at, len, buf + n, BUNDLE_MAX - n);
			if (!w)
				break;
			n += w;
		}
		free(der);
	}
	if (fd >= 0)
		tos(T_CLOSE, fd, 0, 0, 0);
	if (!n) {
		free(buf);
		return -ENOENT;
	}
	long vfd = vfile_new(0);
	if (vfd < 0) {
		free(buf);
		return vfd;
	}
	struct vf *v = &vfiles[vfd - VFILE_BASE];
	v->big = buf;
	v->len = (int)n;
	return vfd;
}

NET_HIDDEN long __tos_open_virtual(const char *path)
{
	char tidy[1024];
	path = one_slash(path, tidy, sizeof(tidy));
	if (!strcmp(path, "/dev/urandom") || !strcmp(path, "/dev/random"))
		return vfile_new(1);
	if (is_bundle(path))
		return open_bundle();
	if (font_of(path) >= 0)
		return open_font(font_of(path));
	if (!strcmp(path, FONTS_CONF))
		return open_fonts_conf();
	if (!strcmp(path, MIME_GLOBS))
		return open_mime_globs();
	if (strcmp(path, "/etc/resolv.conf"))
		return -ENOENT;
	unsigned info[4];
	touch(info, sizeof(info));
	if (tos(T_NETINFO, (long)info, 0, 0, 0) <= 0 || !info[3])
		return -ENOENT;
	long fd = vfile_new(0);
	if (fd < 0)
		return fd;
	struct vf *v = &vfiles[fd - VFILE_BASE];
	memcpy(v->data, "nameserver ", 11);
	v->len = 11 + put_ip(v->data + 11, info[3]);
	v->data[v->len++] = '\n';
	return fd;
}

/* --- Sockets -------------------------------------------------------- */

static long sock_new(int stream, int nonblock)
{
	lock();
	for (int i = 0; i < SOCKS; i++) {
		if (socks[i].used)
			continue;
		memset(&socks[i], 0, sizeof(socks[i]));
		socks[i].used = 1;
		socks[i].stream = stream;
		socks[i].nonblock = nonblock;
		socks[i].kid = -1;
		unlock();
		return SOCK_BASE + i;
	}
	unlock();
	return -EMFILE;
}

static int addr_in(const void *addr, socklen_t len, unsigned *ip,
                   unsigned short *port)
{
	if (!addr || len < sizeof(struct sockaddr_in))
		return -EINVAL;
	touch(addr, sizeof(struct sockaddr_in));
	const struct sockaddr_in *sin = addr;
	if (sin->sin_family != AF_INET)
		return -EAFNOSUPPORT;
	*ip = ntohl(sin->sin_addr.s_addr);
	*port = ntohs(sin->sin_port);
	return 0;
}

static void addr_out(void *addr, socklen_t *len, unsigned ip, unsigned short port)
{
	if (!addr || !len)
		return;
	touch(len, sizeof(*len));
	struct sockaddr_in sin;
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(ip);
	sin.sin_port = htons(port);
	socklen_t n = *len < sizeof(sin) ? *len : sizeof(sin);
	touch(addr, n);
	memcpy(addr, &sin, n);
	*len = sizeof(sin);
}

static unsigned own_ip(void)
{
	unsigned info[4];
	touch(info, sizeof(info));
	return tos(T_NETINFO, (long)info, 0, 0, 0) > 0 ? info[0] : 0;
}

/* A UDP socket gets its kernel side at bind, or at the first send */
static int udp_ready(struct sk *s, unsigned short port)
{
	if (s->kid >= 0)
		return 0;
	long k = tos(T_UDP_OPEN, port, 0, 0, 0);
	if (k < 0)
		return port ? -EADDRINUSE : -ENOBUFS;
	s->kid = k;
	s->lport = tos(T_UDP_PORT, k, 0, 0, 0);
	return 0;
}

/* Where a connecting stream stands; 1 = connected, 0 = not yet, or an
   error */
static int connect_progress(struct sk *s)
{
	if (s->state == S_CONNECTED)
		return 1;
	if (s->state == S_FAILED)
		return -s->err;
	long bits = tos(T_TCP_POLL, s->kid, 0, 0, 0);
	if (bits >= 0 && (bits & P_CONNECTED)) {
		s->state = S_CONNECTED;
		return 1;
	}
	if (bits < 0 || (bits & (P_ERROR | P_EOF))) {
		/* (a refused SYN is a reset; a kernel that gave up retrying
		   has freed the connection, which is a timeout) */
		s->state = S_FAILED;
		s->err = bits < 0 ? ETIMEDOUT : ECONNREFUSED;
		return -s->err;
	}
	return 0;
}

static long do_connect(struct sk *s, const void *addr, socklen_t len)
{
	unsigned ip;
	unsigned short port;
	int e = addr_in(addr, len, &ip, &port);
	if (e)
		return e;
	if (!s->stream) {
		/* a default peer, nothing more */
		s->rip = ip;
		s->rport = port;
		s->state = S_CONNECTED;
		return udp_ready(s, 0);
	}
	if (s->state == S_CONNECTED)
		return -EISCONN;
	if (s->state == S_CONNECTING) {
		int r = connect_progress(s);
		return r > 0 ? -EISCONN : r < 0 ? r : -EALREADY;
	}
	if (s->state != S_NEW)
		return -EINVAL;
	if (s->kid >= 0) {        /* bound to port 0, connecting after all */
		tos(T_TCP_CLOSE, s->kid, 0, 0, 0);
		s->kid = -1;
	}
	struct t_udp info = { -1, ip, port, 0, 0 };
	long k = tos(T_TCP_START, (long)&info, 0, 0, 0);
	if (k < 0)
		return -ENETUNREACH;
	s->kid = k;
	s->rip = ip;
	s->rport = port;
	s->state = S_CONNECTING;
	if (s->nonblock)
		return -EINPROGRESS;
	for (unsigned waited = 0;; waited += 10) {
		int r = connect_progress(s);
		if (r)
			return r > 0 ? 0 : r;
		if (waited >= 75000) {         /* Linux gives up about then too */
			s->state = S_FAILED;
			return -(s->err = ETIMEDOUT);
		}
		tos(T_SLEEP, 10, 0, 0, 0);
	}
}

/* A stream socket bound to port 0 has a port of its own at once on
   Linux - getsockname names it before listen, and Java's ServerSocket
   asks - but the kernel holds a TCP port only for a listener or a
   connection: such a socket listens from bind on, on the first free
   port of the ephemeral range, and listen() lets callers in */
static int stream_ephemeral(struct sk *s)
{
	static unsigned short next;
	for (int tries = 0; tries < 256; tries++) {
		unsigned short port = 49152 +
		    __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED) % 16384;
		long k = tos(T_TCP_LISTEN, port, 0, 0, 0);
		if (k >= 0) {
			s->kid = k;
			s->lport = port;
			return 0;
		}
	}
	return -EADDRINUSE;
}

static long do_bind(struct sk *s, const void *addr, socklen_t len)
{
	unsigned ip;
	unsigned short port;
	int e = addr_in(addr, len, &ip, &port);
	if (e)
		return e;
	if (s->stream) {
		if (s->state != S_NEW || s->kid >= 0)
			return -EINVAL;
		if (!port)
			return stream_ephemeral(s);
		s->lport = port;
		return 0;
	}
	if (s->kid >= 0)
		return -EINVAL;
	return udp_ready(s, port);
}

static long do_listen(struct sk *s)
{
	if (!s->stream)
		return -EOPNOTSUPP;
	if (s->state == S_LISTENING)
		return 0;
	if (s->state != S_NEW)
		return -EINVAL;
	if (s->kid < 0 && !s->lport) {      /* listen unbound: a port of its own */
		int r = stream_ephemeral(s);
		if (r)
			return r;
	}
	if (s->kid >= 0) {                   /* bound to port 0: listening already */
		s->state = S_LISTENING;
		return 0;
	}
	long k = tos(T_TCP_LISTEN, s->lport, 0, 0, 0);
	if (k < 0)
		return -EADDRINUSE;
	s->kid = k;
	s->state = S_LISTENING;
	return 0;
}

static long do_accept(struct sk *s, void *addr, socklen_t *len, int flags)
{
	if (!s->stream || s->state != S_LISTENING)
		return -EINVAL;
	long k;
	for (;;) {
		k = tos(T_TCP_ACCEPT, s->kid, s->nonblock ? 0 : 200, 0, 0);
		if (k >= 0)
			break;
		if (s->nonblock)
			return -EAGAIN;
	}
	long fd = sock_new(1, (flags & SOCK_NONBLOCK) != 0);
	if (fd < 0) {
		tos(T_TCP_CLOSE, k, 0, 0, 0);
		return fd;
	}
	struct sk *c = sock_of(fd);
	struct { unsigned ip; unsigned short rport, lport; } ai;
	touch(&ai, sizeof(ai));
	tos(T_TCP_ADDR, k, (long)&ai, 0, 0);
	c->kid = k;
	c->state = S_CONNECTED;
	c->rip = ai.ip;
	c->rport = ai.rport;
	c->lport = ai.lport;
	addr_out(addr, len, c->rip, c->rport);
	return fd;
}

static long stream_send(struct sk *s, const char *buf, size_t len)
{
	if (s->state == S_CONNECTING)
		connect_progress(s);
	if (s->state != S_CONNECTED)
		return s->state == S_FAILED ? -s->err : -ENOTCONN;
	touch(buf, len);
	size_t done = 0;
	while (done < len) {
		size_t part = len - done > CHUNK ? CHUNK : len - done;
		long r = tos(T_TCP_SEND, s->kid, (long)buf + done, part, 0);
		if (r <= 0) {
			if (done)
				break;
			long bits = tos(T_TCP_POLL, s->kid, 0, 0, 0);
			return bits < 0 || (bits & P_ERROR) ? -ECONNRESET : -EPIPE;
		}
		done += r;
	}
	return done;
}

static long stream_recv(struct sk *s, char *buf, size_t len, int flags)
{
	if (flags & MSG_PEEK)
		return -EOPNOTSUPP;
	if (s->state == S_CONNECTING)
		connect_progress(s);
	if (s->state != S_CONNECTED)
		return s->state == S_FAILED ? -s->err : -ENOTCONN;
	if (!len)
		return 0;
	if (len > CHUNK)
		len = CHUNK;
	touch(buf, len);
	int wait = !s->nonblock && !(flags & MSG_DONTWAIT);
	for (;;) {
		long r = tos(T_TCP_RECVT, s->kid, (long)buf, len, wait ? 200 : 0);
		if (r >= 0)
			return r;                /* data, or 0: the other side finished */
		long bits = tos(T_TCP_POLL, s->kid, 0, 0, 0);
		if (bits < 0 || (bits & P_ERROR))
			return -ECONNRESET;
		if (bits & P_EOF)
			return 0;
		if (!wait)
			return -EAGAIN;
	}
}

static long dgram_send(struct sk *s, const void *buf, size_t len,
                       const void *addr, socklen_t alen)
{
	unsigned ip = s->rip;
	unsigned short port = s->rport;
	if (addr) {
		int e = addr_in(addr, alen, &ip, &port);
		if (e)
			return e;
	} else if (s->state != S_CONNECTED) {
		return -EDESTADDRREQ;
	}
	if (len > CHUNK)
		return -EMSGSIZE;
	int e = udp_ready(s, 0);
	if (e)
		return e;
	touch(buf, len);
	struct t_udp info = { s->kid, ip, port, 0, 0 };
	long r = tos(T_UDP_SEND, (long)&info, (long)buf, len, 0);
	return r < 0 ? -EHOSTUNREACH : (long)len;
}

static long dgram_recv(struct sk *s, void *buf, size_t len, int flags,
                       void *addr, socklen_t *alen)
{
	if (flags & MSG_PEEK)
		return -EOPNOTSUPP;
	int e = udp_ready(s, 0);
	if (e)
		return e;
	if (len > CHUNK)
		len = CHUNK;
	touch(buf, len ? len : 1);
	int wait = !s->nonblock && !(flags & MSG_DONTWAIT);
	for (;;) {
		struct t_udp info = { s->kid, 0, 0, 0, wait ? 200 : 0 };
		long r = tos(T_UDP_RECV, (long)&info, (long)buf, len, 0);
		if (r >= 0) {
			addr_out(addr, alen, info.ip, info.port);
			return r;
		}
		if (!wait)
			return -EAGAIN;
	}
}

static long do_close(struct sk *s)
{
	if (s->kid >= 0)
		tos(s->stream ? T_TCP_CLOSE : T_UDP_CLOSE, s->kid, 0, 0, 0);
	lock();
	s->used = 0;
	unlock();
	return 0;
}

static long do_getsockopt(struct sk *s, int level, int name, void *val,
                          socklen_t *len)
{
	int v = 0;
	if (level == SOL_SOCKET && name == SO_ERROR) {
		if (s->stream && s->state == S_CONNECTING)
			connect_progress(s);
		v = s->state == S_FAILED ? s->err : 0;
		s->err = 0;
	} else if (level == SOL_SOCKET && name == SO_TYPE) {
		v = s->stream ? SOCK_STREAM : SOCK_DGRAM;
	} else if (level == SOL_SOCKET &&
	           (name == SO_RCVBUF || name == SO_SNDBUF)) {
		v = 65536;
	}
	if (!val || !len)
		return -EFAULT;
	touch(len, sizeof(*len));
	touch(val, sizeof(int));
	if (*len < sizeof(int))
		return -EINVAL;
	memcpy(val, &v, sizeof(int));
	*len = sizeof(int);
	return 0;
}

/* What poll() reports for one socket */
static short sock_events(struct sk *s, short want)
{
	short got = 0;
	if (!s->stream) {
		if (s->kid >= 0 && tos(T_UDP_POLL, s->kid, 0, 0, 0) > 0)
			got |= POLLIN;
		got |= POLLOUT;
		return got & (want | POLLERR | POLLHUP);
	}
	switch (s->state) {
	case S_NEW:
		return POLLOUT & want;
	case S_FAILED:
		return POLLERR | (POLLOUT & want);
	case S_CONNECTING: {
		int r = connect_progress(s);
		if (!r)
			return 0;
		if (r < 0)
			return POLLERR | (POLLOUT & want);
		break;
	}
	case S_LISTENING: {
		long bits = tos(T_TCP_POLL, s->kid, 0, 0, 0);
		return bits > 0 && (bits & P_ACCEPT) ? POLLIN & want : 0;
	}
	}
	long bits = tos(T_TCP_POLL, s->kid, 0, 0, 0);
	if (bits < 0 || (bits & P_ERROR))
		return POLLERR | POLLHUP | (POLLIN & want);
	if (bits & (P_IN | P_EOF))
		got |= POLLIN;
	if (bits & P_EOF)
		got |= POLLHUP;
	if (bits & P_OUT)
		got |= POLLOUT;
	return got & (want | POLLERR | POLLHUP);
}

/* '*pair' says whether it is the end of a socket pair, which poll can
   sleep on */
static short fd_events(int fd, short want, int *pair)
{
	*pair = 0;
	if (fd < 0)
		return 0;
	struct sk *s = sock_of(fd);
	if (s)
		return sock_events(s, want);
	if (vfile_of(fd))
		return want & (POLLIN | POLLOUT);
	struct pf *pf = pidfd_of(fd);
	if (pf)
		return pidfd_ended(pf) ? want & POLLIN : 0;
	if (fd >= T_FDS)
		return POLLNVAL;
	struct { int kind; unsigned size, pos; } fi;
	touch(&fi, sizeof(fi));
	if (tos(T_FDINFO, fd, (long)&fi, 0, 0) < 0 || (fi.kind == 0 && fd > 2))
		return POLLNVAL;
	if (fi.kind == K_USOCK) {
		*pair = 1;
		return __tos_unix_events(fd, want);
	}
	if (fi.kind == K_PIPE_R || fi.kind == K_PIPE_W) {
		*pair = 1;               /* (a pipe is a pair of ends too) */
		return __tos_pipe_events(fd, want, fi.kind == K_PIPE_W);
	}
	/* a file, the console: a read or a write would not wait long,
	   which is as much as the kernel lets anyone tell */
	return want & (POLLIN | POLLOUT | POLLRDNORM | POLLWRNORM);
}

#define PAIRS_MAX 64                 /* WAIT_MAX, kernel/ipc.c */

/* Between two looks. When everything watched is the end of a socket
   pair the kernel wakes us the moment one changes, so we sleep until
   then or the time is up. Anything else is looked at again after a
   tick, and the pairs watched in the meantime. */
static void nap(const int *pairs, int npairs, int others, long ms,
                unsigned long start)
{
	if (!npairs) {
		tos(T_SLEEP, 10, 0, 0, 0);
		return;
	}
	long left = -1;
	if (ms >= 0) {
		long gone = (long)(tos(T_TICKS, 0, 0, 0, 0) - start) * (1000 / T_HZ);
		left = ms > gone ? ms - gone : 1;
	}
	if (others && (left < 0 || left > 10))
		left = 10;
	__tos_unix_wait(pairs, npairs, left);
}

static long do_poll(struct pollfd *fds, unsigned long n, long ms)
{
	if (n)
		touch(fds, n * sizeof(*fds));
	unsigned long start = tos(T_TICKS, 0, 0, 0, 0);
	for (;;) {
		long ready = 0;
		int pairs[PAIRS_MAX], npairs = 0, others = 0;
		for (unsigned long i = 0; i < n; i++) {
			int pair;
			fds[i].revents = fd_events(fds[i].fd, fds[i].events, &pair);
			if (fds[i].revents)
				ready++;
			if (pair && npairs < PAIRS_MAX)
				pairs[npairs++] = __tos_unix_want(fds[i].fd,
				                                  fds[i].events);
			else if (fds[i].fd >= 0)
				others = 1;
		}
		if (ready || !ms)
			return ready;
		if (ms > 0 &&
		    (tos(T_TICKS, 0, 0, 0, 0) - start) * (1000 / T_HZ) >= (unsigned long)ms)
			return 0;
		nap(pairs, npairs, others, ms, start);
	}
}

static long do_select(int n, fd_set *r, fd_set *w, fd_set *e, long ms)
{
	if (n < 0 || n > FD_SETSIZE)
		return -EINVAL;
	unsigned long start = tos(T_TICKS, 0, 0, 0, 0);
	fd_set rin, win, ein;
	FD_ZERO(&rin); FD_ZERO(&win); FD_ZERO(&ein);
	size_t bytes = (n + 7) / 8;
	if (r) { touch(r, sizeof(*r)); memcpy(&rin, r, bytes); }
	if (w) { touch(w, sizeof(*w)); memcpy(&win, w, bytes); }
	if (e) { touch(e, sizeof(*e)); memcpy(&ein, e, bytes); }
	for (;;) {
		long ready = 0;
		int pairs[PAIRS_MAX], npairs = 0, others = 0;
		fd_set ro, wo, eo;
		FD_ZERO(&ro); FD_ZERO(&wo); FD_ZERO(&eo);
		for (int fd = 0; fd < n; fd++) {
			short want = (FD_ISSET(fd, &rin) ? POLLIN : 0) |
			             (FD_ISSET(fd, &win) ? POLLOUT : 0);
			if (!want && !FD_ISSET(fd, &ein))
				continue;
			int pair;
			short got = fd_events(fd, want, &pair);
			if (pair && npairs < PAIRS_MAX)
				pairs[npairs++] = __tos_unix_want(fd, want);
			else
				others = 1;
			if (got & POLLNVAL)
				return -EBADF;
			if ((got & (POLLIN | POLLHUP | POLLERR)) && FD_ISSET(fd, &rin)) {
				FD_SET(fd, &ro);
				ready++;
			}
			if ((got & (POLLOUT | POLLERR)) && FD_ISSET(fd, &win)) {
				FD_SET(fd, &wo);
				ready++;
			}
		}
		if (ready || !ms ||
		    (ms > 0 && (tos(T_TICKS, 0, 0, 0, 0) - start) * (1000 / T_HZ)
		               >= (unsigned long)ms)) {
			if (r) memcpy(r, &ro, bytes);
			if (w) memcpy(w, &wo, bytes);
			if (e) memcpy(e, &eo, bytes);
			return ready;
		}
		nap(pairs, npairs, others, ms, start);
	}
}

static long ts_ms(const struct timespec *ts)
{
	if (!ts)
		return -1;
	touch(ts, sizeof(*ts));
	return ts->tv_sec * 1000 + (ts->tv_nsec + 999999) / 1000000;
}

/* --- Whose call is it ------------------------------------------------ */

/* Does this call belong here: a socket call, poll or select, or a call
   on a descriptor that is a socket or a made-up file */
NET_HIDDEN int __tos_net_owns(long n, long fd)
{
	switch (n) {
	case SYS_socket: case SYS_socketpair: case SYS_connect: case SYS_bind:
	case SYS_listen: case SYS_accept: case SYS_accept4:
	case SYS_sendto: case SYS_recvfrom: case SYS_sendmsg: case SYS_recvmsg:
	case SYS_shutdown: case SYS_getsockname: case SYS_getpeername:
	case SYS_setsockopt: case SYS_getsockopt:
	case SYS_ppoll: case SYS_pselect6:
#ifdef SYS_poll
	/* The PC's only: on AArch64 there are no such calls, and musl's
	   poll() and select() are ppoll and pselect6 */
	case SYS_poll: case SYS_select:
#endif
	case SYS_pidfd_open:
		return 1;
	case SYS_waitid:
		return fd == P_PIDFD;
	case SYS_read: case SYS_write: case SYS_readv: case SYS_writev:
	case SYS_close: case SYS_fstat: case SYS_fcntl: case SYS_ioctl:
	case SYS_lseek: case SYS_pread64: case SYS_pwrite64:
	case SYS_getdents64:
		return fd >= SOCK_BASE && fd < PIDFD_BASE + PIDFDS;
	}
	return 0;
}

static long vfile_call(struct vf *v, long n, long a, long b, long c)
{
	if (v->dir && (n == SYS_read || n == SYS_readv))
		return -EISDIR;
	switch (n) {
	case SYS_getdents64:
		return v->dir ? dir_read(v, (char *)b, c) : -ENOTDIR;
	case SYS_read: {
		if (v->random) {
			long done = 0;
			while (done < c) {
				long k = c - done > 4096 ? 4096 : c - done;
				touch((char *)b + done, k);
				if (tos(T_GETRANDOM, b + done, k, 0, 0) != k)
					return done ? done : -EFAULT;
				done += k;
			}
			return done;
		}
		long k = v->len - v->pos < c ? v->len - v->pos : c;
		touch((void *)b, k);
		memcpy((void *)b, (v->big ? v->big : v->data) + v->pos, k);
		v->pos += k;
		return k;
	}
	case SYS_readv: {
		const struct iovec *iov = (const void *)b;
		long total = 0;
		for (int i = 0; i < c; i++) {
			long k = vfile_call(v, SYS_read, a, (long)iov[i].iov_base,
			                    iov[i].iov_len);
			total += k;
			if ((size_t)k < iov[i].iov_len)
				break;
		}
		return total;
	}
	case SYS_lseek: {
		if (v->random)
			return 0;
		/* SEEK_END too: a file is often measured by seeking to its
		   end and asking where that is (Mbed TLS reads its CA file
		   so) */
		long to = c == SEEK_SET ? b : c == SEEK_CUR ? v->pos + b
		        : c == SEEK_END ? v->len + b : -1;
		if (to < 0 || to > v->len)
			return -EINVAL;
		return v->pos = (int)to;
	}
	case SYS_close:
		lock();
		free(v->big);
		free(v->path);
		v->big = 0;
		v->path = 0;
		v->used = 0;
		unlock();
		return 0;
	case SYS_fstat: {
		struct kstat *st = (void *)b;
		/* A directory is what the file system says it is: the same
		   inode as a stat of its path gives, which is how a program
		   that walks a tree by descriptors (Python's shutil.rmtree)
		   knows the directory it opened is the one it looked at */
		if (v->dir && v->path)
			return __tos_stat_path(v->path, st);
		touch(st, sizeof(*st));
		memset(st, 0, sizeof(*st));
		st->st_mode = v->dir ? S_IFDIR | 0755 :
		              v->random ? S_IFCHR | 0444 : S_IFREG | 0444;
		st->st_size = v->random ? 0 : v->len;
		st->st_nlink = 1;
		return 0;
	}
	case SYS_fcntl:
		switch (b) {
		case F_GETFL:
			return O_RDONLY;
		case F_DUPFD:
		case F_DUPFD_CLOEXEC:
			return vfile_dup(v);
		}
		return 0;
	}
	return -EBADF;
}

NET_HIDDEN long __tos_net(long n, long a, long b, long c, long d, long e, long f)
{
	struct sk *s;
	struct vf *v;

	switch (n) {
	case SYS_socket: {
		int type = b & 0xf;
		if (a != AF_INET)
			return -EAFNOSUPPORT;
		if (type != SOCK_STREAM && type != SOCK_DGRAM)
			return -EPROTONOSUPPORT;
		return sock_new(type == SOCK_STREAM, (b & SOCK_NONBLOCK) != 0);
	}
	case SYS_socketpair:
		if (a != AF_UNIX)
			return a == AF_INET ? -EOPNOTSUPP : -EAFNOSUPPORT;
		return __tos_unix_pair(b, c, (int *)d);
#ifdef SYS_poll
	case SYS_poll:
		return do_poll((struct pollfd *)a, b, c);
	case SYS_select: {
		long ms = -1;
		if (e) {
			const struct timeval *tv = (const void *)e;
			touch(tv, sizeof(*tv));
			ms = tv->tv_sec * 1000 + (tv->tv_usec + 999) / 1000;
		}
		return do_select(a, (void *)b, (void *)c, (void *)d, ms);
	}
#endif
	case SYS_ppoll:
		return do_poll((struct pollfd *)a, b, ts_ms((const void *)c));
	case SYS_pselect6:
		return do_select(a, (void *)b, (void *)c, (void *)d,
		                 ts_ms((const void *)e));
	case SYS_pidfd_open:
		return pidfd_open(a, b);
	case SYS_waitid:
		return pidfd_waitid(b, (siginfo_t *)c, d);
	}

	if ((v = vfile_of(a))) {
		/* pread: a read from where it says, the position left as it
		   was. Skia reads font files so when it cannot map them
		   (SkFILEStream), and these cannot be mapped. */
		if (n == SYS_pread64 && !v->random && !v->dir) {
			if (d < 0)
				return -EINVAL;
			int keep = v->pos;
			v->pos = d < v->len ? (int)d : v->len;
			long r = vfile_call(v, SYS_read, a, b, c);
			v->pos = keep;
			return r;
		}
		return vfile_call(v, n, a, b, c);
	}
	struct pf *pf = pidfd_of(a);
	if (pf) {
		switch (n) {
		case SYS_close:
			pf->used = 0;
			return 0;
		case SYS_fcntl:
			return b == F_GETFL ? O_RDONLY : 0;
		case SYS_fstat: {
			struct kstat *st = (void *)b;
			touch(st, sizeof(*st));
			memset(st, 0, sizeof(*st));
			st->st_nlink = 1;
			return 0;
		}
		}
		return -EINVAL;
	}
	if (a >= 0 && a < T_FDS && __tos_unix_owns(a))
		return __tos_unix(n, a, b, c, d, e, f);
	if (!(s = sock_of(a)))
		return n == SYS_close || n == SYS_fstat || n == SYS_read ||
		       n == SYS_write ? -EBADF : -ENOTSOCK;

	switch (n) {
	case SYS_connect:  return do_connect(s, (const void *)b, c);
	case SYS_bind:     return do_bind(s, (const void *)b, c);
	case SYS_listen:   return do_listen(s);
	case SYS_accept:   return do_accept(s, (void *)b, (socklen_t *)c, 0);
	case SYS_accept4:  return do_accept(s, (void *)b, (socklen_t *)c, d);
	case SYS_write:
	case SYS_sendto:
		if (n == SYS_write)
			d = e = f = 0;
		return s->stream ? stream_send(s, (const char *)b, c)
		                 : dgram_send(s, (const void *)b, c,
		                              (const void *)e, f);
	case SYS_read:
	case SYS_recvfrom:
		if (n == SYS_read)
			d = e = f = 0;
		return s->stream ? stream_recv(s, (char *)b, c, d)
		                 : dgram_recv(s, (void *)b, c, d, (void *)e,
		                              (socklen_t *)f);
	case SYS_writev:
	case SYS_readv:
	case SYS_sendmsg:
	case SYS_recvmsg: {
		const struct iovec *iov;
		int cnt, flags = 0;
		struct msghdr *m = 0;
		if (n == SYS_sendmsg || n == SYS_recvmsg) {
			m = (struct msghdr *)b;
			touch(m, sizeof(*m));
			iov = m->msg_iov;
			cnt = m->msg_iovlen;
			flags = c;
		} else {
			iov = (const struct iovec *)b;
			cnt = c;
		}
		int out = n == SYS_writev || n == SYS_sendmsg;
		long total = 0;
		for (int i = 0; i < cnt; i++) {
			if (!iov[i].iov_len)
				continue;
			long r;
			if (out)
				r = s->stream
				    ? stream_send(s, iov[i].iov_base, iov[i].iov_len)
				    : dgram_send(s, iov[i].iov_base, iov[i].iov_len,
				                 m ? m->msg_name : 0,
				                 m ? m->msg_namelen : 0);
			else
				r = s->stream
				    ? stream_recv(s, iov[i].iov_base, iov[i].iov_len,
				                  flags | (total ? MSG_DONTWAIT : 0))
				    : dgram_recv(s, iov[i].iov_base, iov[i].iov_len,
				                 flags, m ? m->msg_name : 0,
				                 m ? &m->msg_namelen : 0);
			if (r < 0)
				return total ? total : r;
			total += r;
			if ((size_t)r < iov[i].iov_len || (!s->stream && !out))
				break;
		}
		if (m && !out) {
			m->msg_controllen = 0;
			m->msg_flags = 0;
		}
		return total;
	}
	case SYS_close:
		return do_close(s);
	case SYS_shutdown:
		return s->stream && s->state == S_CONNECTED ? 0 : -ENOTCONN;
	case SYS_getsockname: {
		unsigned short port = s->lport;
		if (s->stream && s->kid >= 0 && s->state != S_LISTENING) {
			struct { unsigned ip; unsigned short rport, lport; } ai;
			touch(&ai, sizeof(ai));
			if (tos(T_TCP_ADDR, s->kid, (long)&ai, 0, 0) == 0)
				port = ai.lport;
		}
		addr_out((void *)b, (socklen_t *)c, s->kid >= 0 ? own_ip() : 0, port);
		return 0;
	}
	case SYS_getpeername:
		if (s->state != S_CONNECTED || (!s->rip && !s->rport))
			return -ENOTCONN;
		addr_out((void *)b, (socklen_t *)c, s->rip, s->rport);
		return 0;
	case SYS_setsockopt:
		return 0;                    /* reuse, no-delay, buffers: all fine */
	case SYS_getsockopt:
		return do_getsockopt(s, b, c, (void *)d, (socklen_t *)e);
	case SYS_fstat: {
		struct kstat *st = (void *)b;
		touch(st, sizeof(*st));
		memset(st, 0, sizeof(*st));
		st->st_mode = S_IFSOCK | 0777;
		st->st_nlink = 1;
		return 0;
	}
	case SYS_fcntl:
		if (b == F_GETFL)
			return O_RDWR | (s->nonblock ? O_NONBLOCK : 0);
		if (b == F_SETFL) {
			s->nonblock = (c & O_NONBLOCK) != 0;
			return 0;
		}
		return b == F_GETFD || b == F_SETFD ? 0 : -EINVAL;
	case SYS_ioctl:
		if (b == FIONBIO) {
			touch((void *)c, sizeof(int));
			s->nonblock = *(int *)c != 0;
			return 0;
		}
		if (b == FIONREAD) {
			long bits = s->stream && s->kid >= 0
			            ? tos(T_TCP_POLL, s->kid, 0, 0, 0) : 0;
			touch((void *)c, sizeof(int));
			*(int *)c = bits > 0 ? (int)((unsigned long)bits >> 16) : 0;
			return 0;
		}
		return -ENOTTY;
	case SYS_lseek:
		return -ESPIPE;
	}
	return -EINVAL;
}
