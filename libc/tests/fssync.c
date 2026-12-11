/* fssync - small writes and fsync over TFS4's block cache
 *
 * t_tfs4sync runs it and counts, from QEMU, what reaches the disk:
 *
 *   fssync append <path> <count>   <count> records of 14 bytes appended
 *                                  one write() each, then fsync - a cache
 *                                  that writes back sends the disk a few
 *                                  dozen blocks, one that writes through
 *                                  sends it thousands
 *   fssync badfd <path>            fsync and fdatasync of an open file
 *                                  and directory: 0; of a descriptor
 *                                  closed or never opened: EBADF
 *
 * Each step says "[fssync] ok: ..." or "[fssync] FAIL: ...".
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define REC 14

static int bad;

static void say(int ok, const char *what)
{
	printf("[fssync] %s: %s\n", ok ? "ok" : "FAIL", what);
	if (!ok)
		bad = 1;
}

static int append(const char *path, long count)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_TRUNC, 0644);
	if (fd < 0) {
		say(0, "the file opens for appending");
		return 1;
	}
	char rec[32];
	long done = 0;
	if (count < 0 || count > 999999)
		count = 999999;          /* six digits: every record 14 bytes */
	for (long i = 0; i < count; i++) {
		snprintf(rec, sizeof(rec), "record %06ld\n", i);
		if (write(fd, rec, REC) != REC)
			break;
		done++;
	}
	printf("[fssync] %ld records appended, %ld bytes\n", done, done * REC);
	say(done == count, "every record appended");
	int r = fsync(fd);
	printf("[fssync] fsync: %d\n", r < 0 ? -errno : r);
	say(r == 0, "fsync says the file is on the disk");
	say(close(fd) == 0, "and the file closes");
	return bad;
}

static int badfd(const char *path)
{
	/* a directory, as a program syncs one after a rename */
	int dir = open("/", O_RDONLY | O_DIRECTORY);
	say(dir >= 0 && fsync(dir) == 0, "fsync of an open directory: 0");
	int fd = open(path, O_RDONLY);
	say(fd >= 0 && fsync(fd) == 0 && fdatasync(fd) == 0,
	    "fsync and fdatasync of an open file: 0");
	close(fd);
	close(dir);
	errno = 0;
	int r = fsync(fd);
	say(fd >= 0 && r == -1 && errno == EBADF,
	    "fsync of a file closed: EBADF");
	errno = 0;
	r = fsync(dir);
	say(dir >= 0 && r == -1 && errno == EBADF,
	    "fsync of a directory closed: EBADF");
	errno = 0;
	r = fdatasync(77);
	say(r == -1 && errno == EBADF,
	    "fdatasync of one never opened: EBADF");
	sync();
	say(1, "sync returns");
	return bad;
}

int main(int argc, char **argv)
{
	int r = 2;
	if (argc > 3 && !strcmp(argv[1], "append"))
		r = append(argv[2], atol(argv[3]));
	else if (argc > 2 && !strcmp(argv[1], "badfd"))
		r = badfd(argv[2]);
	else
		fprintf(stderr, "usage: fssync append <path> <count> | "
			"badfd <path>\n");
	fflush(stdout);
	return r;
}
