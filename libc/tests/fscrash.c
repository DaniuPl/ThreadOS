/* fscrash - changes files for as long as the machine is on
 *
 * t_tfs4crash runs it and switches the machine off at a random moment,
 * then looks at what a start after that makes of the disk. Everything
 * here is made so that a file cut in half shows:
 *
 *   fscrash <first>    steps numbered <first>, <first> + 1, ... without
 *                      an end, in /crash
 *
 * Step n:
 *   f<n % 5>   written anew beside itself and renamed over: the old
 *              contents or the new, never none and never a part - with
 *              no fsync, which programs forget
 *   log        nine bytes appended, n in decimal
 *   cut        cut short in the middle of a block, or filled up again
 *              to CUT bytes: always the pattern's beginning
 *   d0, d1     one directory with a file in it, renamed to and fro
 *   r<n % 3>   made, and gone three steps later
 *
 * Every sixteen steps the log is synced, and "[fscrash] safe n" says
 * that whatever steps up to n did is to be found from now on, however
 * the machine goes off.
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CUT 10000

static unsigned char buf[40000];

/* the bytes of whatever step n writes: t_tfs4crash knows them too */
static void pattern(unsigned n, unsigned char *p, size_t len)
{
	for (size_t i = 0; i < len; i++)
		p[i] = (unsigned char)(33 + (n * 31 + i + i / 251) % 90);
}

static int put(const char *path, size_t len)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -1;
	/* in pieces, as a program with a buffer writes */
	for (size_t done = 0; done < len;) {
		size_t n = len - done < 4000 ? len - done : 4000;
		if (write(fd, buf + done, n) != (ssize_t)n) {
			close(fd);
			return -1;
		}
		done += n;
	}
	return close(fd);
}

static int step(unsigned n, int log)
{
	char path[64], line[32];

	size_t len = 500 + (n * 2654435761u >> 16) % 30000;
	pattern(n, buf, len);
	snprintf(line, sizeof(line), "%08u %08u\n", n, (unsigned)len);
	memcpy(buf, line, 18);
	snprintf(path, sizeof(path), "/crash/f%u", n % 5);
	if (put("/crash/new", len) || rename("/crash/new", path))
		return -1;

	snprintf(line, sizeof(line), "%08u\n", n);
	if (write(log, line, 9) != 9)
		return -1;

	pattern(0, buf, CUT);
	int fd = open("/crash/cut", O_RDWR | O_CREAT, 0644);
	struct stat st;
	if (fd < 0 || fstat(fd, &st))
		return -1;
	if (st.st_size == CUT) {
		if (ftruncate(fd, 1000 + n * 37 % 8000))
			return -1;
	} else if (pwrite(fd, buf + st.st_size, CUT - st.st_size,
			  st.st_size) != CUT - st.st_size) {
		return -1;
	}
	close(fd);

	if (!access("/crash/d0", F_OK) ? rename("/crash/d0", "/crash/d1")
				       : rename("/crash/d1", "/crash/d0"))
		return -1;

	snprintf(path, sizeof(path), "/crash/r%u", n % 3);
	unlink(path);
	pattern(n, buf, 9000);
	return put(path, 9000);
}

int main(int argc, char **argv)
{
	unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], 0, 10) : 1;

	mkdir("/crash", 0755);
	if (access("/crash/d0", F_OK) && access("/crash/d1", F_OK)) {
		mkdir("/crash/d0", 0755);
		pattern(1, buf, 5000);
		put("/crash/d0/in", 5000);
	}
	int log = open("/crash/log", O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (log < 0) {
		printf("[fscrash] FAIL: no log\n");
		return 1;
	}
	printf("[fscrash] from step %u\n", n);
	fflush(stdout);
	for (;; n++) {
		if (step(n, log)) {
			printf("[fscrash] FAIL: step %u\n", n);
			return 1;
		}
		if (n % 16 == 0) {
			if (fsync(log)) {
				printf("[fscrash] FAIL: fsync\n");
				return 1;
			}
			printf("[fscrash] safe %u\n", n);
			fflush(stdout);
		}
	}
}
