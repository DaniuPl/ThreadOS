/* mediatst - a stick or a card under /media, as any program sees it
 *
 * t_media puts volumes made by mkfs.fat and mtools into a machine, runs
 * this on them, and then takes them out and has fsck.fat and mtools say
 * what is there; t_exfat does the same with exFAT, and other judges, and
 * t_ntfs with NTFS as far as that goes: it is only read.
 * Nothing below knows which of them it is on: it is open, read,
 * write, rename and the rest, which is what /media is for.
 *
 *   mediatst list DIR          every file below DIR: its size, the CRC of
 *                              its contents and when it was changed
 *   mediatst work DIR [HOME]   a day's use of a volume, each answer
 *                              checked on the spot; HOME is a directory
 *                              on the system's disk, if there is one
 *   mediatst many DIR          more files than the kernel keeps in mind
 *   mediatst copy FROM TO      a file, 4 KiB at a time
 *   mediatst far FILE          a file of more than 4 GiB, read and written
 *                              where a number of 32 bits does not reach
 *   mediatst sealed DIR HOME   every way there is to change a volume that
 *                              is only read: DIR has to have the file
 *                              hello.txt and the folder Users in it
 *   mediatst hold FILE         writes to a file until that fails, for the
 *                              stick to be pulled out meanwhile
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int failures;

#define CHECK(what, ok) check(what, ok, __LINE__)
static void check(const char *what, int ok, int line)
{
	int e = errno;
	if (ok)
		printf("[media] ok: %s\n", what);
	else
		printf("[media] FAIL: %s (line %d, errno %d)\n", what, line, e);
	failures += !ok;
}

static unsigned crc_more(unsigned c, const unsigned char *p, size_t n)
{
	while (n--) {
		c ^= *p++;
		for (int i = 0; i < 8; i++)
			c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
	}
	return c;
}

static void list(const char *dir)
{
	char path[1024];
	struct dirent *e;
	struct stat st;
	DIR *d = opendir(dir);

	if (!d) {
		printf("[media] cannot list %s: errno %d\n", dir, errno);
		return;
	}
	while ((e = readdir(d))) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		if (stat(path, &st) < 0) {
			printf("[media] cannot stat %s: errno %d\n", path, errno);
			continue;
		}
		if (S_ISDIR(st.st_mode)) {
			printf("[media] dir %s\n", path);
			list(path);
			continue;
		}
		static unsigned char buf[30011];    /* no multiple of a sector */
		unsigned c = ~0u;
		long total = 0;
		ssize_t n;
		int fd = open(path, O_RDONLY);
		while (fd >= 0 && (n = read(fd, buf, sizeof(buf))) > 0) {
			c = crc_more(c, buf, (size_t)n);
			total += n;
		}
		close(fd);
		if (total != (long)st.st_size)
			printf("[media] FAIL: %ld bytes read of %ld\n", total,
			       (long)st.st_size);
		printf("[media] file %ld %08x %ld %s\n", total, ~c,
		       (long)st.st_mtime, path);
	}
	closedir(d);
}

/* What a big file holds at 'at' */
static unsigned char at_byte(long at)
{
	return (unsigned char)(at * 7 + at / 4096 * 31);
}

static int put(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -1;
	ssize_t n = write(fd, text, strlen(text));
	return close(fd) < 0 || n != (ssize_t)strlen(text) ? -1 : 0;
}

static int holds(const char *path, const char *text)
{
	char buf[256];
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return 0;
	ssize_t n = read(fd, buf, sizeof(buf));
	close(fd);
	return n == (ssize_t)strlen(text) && !memcmp(buf, text, (size_t)n);
}

static int in_listing(const char *dir, const char *name)
{
	struct dirent *e;
	int found = 0;
	DIR *d = opendir(dir);
	while (d && (e = readdir(d)))
		found += !strcmp(e->d_name, name);
	if (d)
		closedir(d);
	return found;
}

static void work(const char *top, const char *home)
{
	static char big[65536], back[65536];
	char cwd[256], where[256];
	struct stat st;
	int fd, two;

	CHECK("/media is in the root's listing, once",
	      in_listing("/", "media") == 1);
	CHECK("and the volume in its", in_listing("/media", top + 7) == 1);
	CHECK("chdir to it", chdir(top) == 0);
	CHECK("getcwd says where that is",
	      getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, top));

	/* names */
	CHECK("a folder with a Polish name is made",
	      mkdir("Zdjęcia z lata", 0755) == 0);
	CHECK("not twice", mkdir("Zdjęcia z lata", 0755) < 0 &&
	      errno == EEXIST);
	CHECK("nor in capitals: it is the same name here",
	      mkdir("ZDJĘCIA Z LATA", 0755) < 0 && errno == EEXIST);
	CHECK("a file in it", put("Zdjęcia z lata/Łódź – plan.txt",
	                          "Piotrkowska\n") == 0);
	CHECK("found again whatever the case of its letters",
	      holds("zdjęcia z lata/łódź – PLAN.TXT", "Piotrkowska\n"));
	CHECK("a name such a volume cannot hold is refused",
	      open("a:b", O_WRONLY | O_CREAT, 0644) < 0 && errno == EINVAL);
	CHECK("so is one that ends with a dot",
	      open("name.", O_WRONLY | O_CREAT, 0644) < 0 && errno == EINVAL);
	CHECK("what is not there is not there",
	      open("nothing", O_RDONLY) < 0 && errno == ENOENT);
	CHECK("nor in a folder that is not",
	      open("no/thing", O_WRONLY | O_CREAT, 0644) < 0 &&
	      errno == ENOENT);

	/* contents, a piece at a time */
	fd = open("Zdjęcia z lata/big.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
	CHECK("a file for five megabytes", fd >= 0);
	long at = 0, total = 5 * 1024 * 1024 + 123;
	int good = 1;
	while (at < total && good) {
		long n = 1000 + at % 7777;
		if (n > total - at)
			n = total - at;
		for (long i = 0; i < n; i++)
			big[i] = (char)at_byte(at + i);
		good = write(fd, big, (size_t)n) == n;
		at += n;
	}
	CHECK("written in pieces of every size", good && at == total);
	CHECK("its size is right while it is open",
	      fstat(fd, &st) == 0 && st.st_size == total &&
	      stat("Zdjęcia z lata/big.bin", &st) == 0 &&
	      st.st_size == total);
	two = open("Zdjęcia z lata/big.bin", O_RDONLY);
	for (int k = 0; k < 300 && good; k++) {
		long from = (long)((unsigned)k * 2654435761u % (unsigned)total);
		long n = 1 + k * 211 % 60000;
		if (n > total - from)
			n = total - from;
		good = pread(two, back, (size_t)n, from) == n;
		for (long i = 0; i < n && good; i++)
			good = (unsigned char)back[i] == at_byte(from + i);
	}
	CHECK("a second descriptor reads it at three hundred places", good);
	CHECK("nothing is read past its end",
	      pread(two, back, 10, total) == 0 &&
	      pread(two, back, 10, total - 4) == 4);
	close(two);
	/* over a sector's edge, in the middle */
	memcpy(big, "over the edge of a cluster and of sectors", 41);
	CHECK("a write in the middle", pwrite(fd, big, 41, 65536 - 20) == 41 &&
	      pread(fd, back, 61, 65536 - 30) == 61 &&
	      !memcmp(back + 10, big, 41) &&
	      (unsigned char)back[0] == at_byte(65536 - 30) &&
	      (unsigned char)back[60] == at_byte(65536 + 30));
	unsigned char *map = mmap(0, 100000, PROT_READ, MAP_PRIVATE, fd, 0);
	CHECK("mapped, it reads the same", map != MAP_FAILED &&
	      map[0] == at_byte(0) && map[99999] == at_byte(99999) &&
	      !memcmp(map + 65536 - 20, big, 41));
	if (map != MAP_FAILED)
		munmap(map, 100000);
	CHECK("cut back", ftruncate(fd, 200001) == 0 && fstat(fd, &st) == 0 &&
	      st.st_size == 200001);
	CHECK("and grown: zeros", ftruncate(fd, 300000) == 0 &&
	      pread(fd, back, 65536, 200000) == 65536 &&
	      (unsigned char)back[0] == at_byte(200000) && !back[1] &&
	      !back[65535]);
	CHECK("written past its end: zeros up to there",
	      pwrite(fd, "end", 3, 400000) == 3 &&
	      pread(fd, back, 11, 399992) == 11 &&
	      !memcmp(back, "\0\0\0\0\0\0\0\0end", 11));
	CHECK("fsync", fsync(fd) == 0);
	close(fd);

	/* moved about */
	CHECK("folders inside one another", mkdir("a", 0755) == 0 &&
	      mkdir("a/b", 0755) == 0 && mkdir("a/b/c", 0755) == 0 &&
	      put("a/b/c/deep.txt", "deep\n") == 0);
	CHECK("into itself a folder cannot go",
	      rename("a", "a/b/a") < 0 && errno == EINVAL);
	CHECK("into another it can, with all it holds",
	      rename("a/b", "Zdjęcia z lata/b") == 0 &&
	      holds("Zdjęcia z lata/b/c/deep.txt", "deep\n") &&
	      stat("a/b", &st) < 0 && errno == ENOENT);
	CHECK("a folder that holds something is not removed",
	      rmdir("Zdjęcia z lata/b/c") < 0 && errno == ENOTEMPTY);
	CHECK("an empty one is", rmdir("a") == 0 && stat("a", &st) < 0);
	CHECK("a file over another takes its place",
	      put("one.txt", "one\n") == 0 && put("two.txt", "two\n") == 0 &&
	      rename("one.txt", "two.txt") == 0 && holds("two.txt", "one\n") &&
	      stat("one.txt", &st) < 0);
	CHECK("a name in other letters is taken",
	      rename("two.txt", "Two.TXT") == 0 && in_listing(".", "Two.TXT") &&
	      !in_listing(".", "two.txt"));

	/* somebody stands in a folder while it gets another name */
	CHECK("chdir deeper", chdir("Zdjęcia z lata/b/c") == 0);
	snprintf(where, sizeof(where), "%s/Zdjęcia z lata/b", top);
	snprintf(cwd, sizeof(cwd), "%s/moved here", top);
	CHECK("its parent is renamed by its whole path",
	      rename(where, cwd) == 0);
	snprintf(where, sizeof(where), "%s/moved here/c", top);
	CHECK("and getcwd knows", getcwd(cwd, sizeof(cwd)) &&
	      !strcmp(cwd, where));
	CHECK("what is there is read by its name alone",
	      holds("deep.txt", "deep\n"));
	CHECK("and by ways that lead up and down again",
	      holds("../../moved here/./c//deep.txt", "deep\n"));
	CHECK("the way up leads out of /media, into the system's files",
	      stat("../../../..", &st) == 0 && st.st_ino == 2 &&
	      stat("../../../../media", &st) == 0 && S_ISDIR(st.st_mode));

	/* removed while open */
	fd = open("gone.txt", O_RDWR | O_CREAT | O_TRUNC, 0644);
	CHECK("a file removed while open is still read and written",
	      write(fd, "still here", 10) == 10 && unlink("gone.txt") == 0 &&
	      stat("gone.txt", &st) < 0 && pread(fd, back, 10, 0) == 10 &&
	      !memcmp(back, "still here", 10) &&
	      pwrite(fd, back, 10, 50000) == 10 &&
	      fstat(fd, &st) == 0 && st.st_size == 50010);
	CHECK("another of its name is another file",
	      put("gone.txt", "new\n") == 0 && holds("gone.txt", "new\n") &&
	      pread(fd, back, 10, 0) == 10 && !memcmp(back, "still", 5));
	close(fd);
	CHECK("and stays when the first is closed", holds("gone.txt", "new\n"));

	/* what neither FAT nor exFAT has */
	CHECK("no second name for a file", link("gone.txt", "again.txt") < 0 &&
	      errno == EPERM);
	CHECK("no symbolic link", symlink("gone.txt", "to.txt") < 0 &&
	      errno == EPERM);
	CHECK("chmod is taken and kept nowhere", chmod("gone.txt", 0600) == 0);
	struct timespec t[2] = { { 981173106, 0 }, { 981173106, 0 } };
	CHECK("a file's time is set", utimensat(AT_FDCWD, "gone.txt", t, 0) == 0
	      && stat("gone.txt", &st) == 0 && st.st_mtime == 981173106);
	CHECK("a file marked read-only is not written",
	      stat("/media/x", &st) < 0 && chdir(top) == 0 &&
	      open("LOCKED.TXT", O_WRONLY) < 0 && errno == EACCES &&
	      access("LOCKED.TXT", W_OK) < 0 && access("LOCKED.TXT", R_OK) == 0);

	/* the one thing between two file systems that has to fail */
	if (home) {
		static char mine[300];
		snprintf(mine, sizeof(mine), "%s/fromdisk.txt", home);
		snprintf(where, sizeof(where), "%s/fromdisk.txt", top);
		CHECK("nothing is moved from one file system to another",
		      put(mine, "from the disk\n") == 0 &&
		      rename(mine, where) < 0 && errno == EXDEV &&
		      rename("Two.TXT", mine) < 0 && errno == EXDEV);
		CHECK("and nothing happened to it",
		      holds(mine, "from the disk\n") &&
		      holds("Two.TXT", "one\n"));
	}
	CHECK("the volume itself is neither removed nor renamed",
	      rmdir(top) < 0 && rename(top, "/media/OTHER") < 0 &&
	      in_listing("/media", top + 7) == 1);
	CHECK("nor is a volume made", mkdir("/media/OTHER", 0755) < 0);
}

static void many(const char *top)
{
	char name[300];
	int made = 0, right = 0, listed = 0;
	struct dirent *e;

	if (chdir(top) < 0 || mkdir("many", 0755) < 0 || chdir("many") < 0) {
		CHECK("a folder for many", 0);
		return;
	}
	for (int i = 0; i < 400; i++) {
		char text[32];
		snprintf(name, sizeof(name), "a longer name, number %d.txt", i);
		snprintf(text, sizeof(text), "file %d\n", i);
		made += put(name, text) == 0;
	}
	DIR *d = opendir(".");
	while (d && (e = readdir(d)))
		listed += !strncmp(e->d_name, "a longer", 8);
	if (d)
		closedir(d);
	for (int i = 0; i < 400; i += 2) {
		snprintf(name, sizeof(name), "a longer name, number %d.txt", i);
		unlink(name);
	}
	for (int i = 0; i < 400; i++) {
		char text[32];
		snprintf(name, sizeof(name), "a longer name, number %d.txt", i);
		snprintf(text, sizeof(text), "file %d\n", i);
		right += i & 1 ? holds(name, text) : access(name, F_OK) < 0;
	}
	/* as long a name as there is: 255 characters */
	memset(name, 'n', 255);
	name[255] = '\0';
	printf("[media] many: %d made, %d listed, %d right, the longest name "
	       "%s\n", made, listed, right,
	       put(name, "long\n") == 0 && holds(name, "long\n") ? "too" : "not");
}

static void copy(const char *from, const char *to)
{
	static unsigned char buf[4096];
	unsigned c = ~0u;
	long total = 0;
	ssize_t n;
	int in = open(from, O_RDONLY);
	int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	while (in >= 0 && out >= 0 && (n = read(in, buf, sizeof(buf))) > 0) {
		if (write(out, buf, (size_t)n) != n) {
			printf("[media] copy: write failed, errno %d\n", errno);
			break;
		}
		c = crc_more(c, buf, (size_t)n);
		total += n;
	}
	int r = close(out);
	close(in);
	printf("[media] copied %ld bytes, crc %08x, close %d\n", total, ~c, r);
}

/* The file is t_exfat's: five gigabytes, all of them written, with a word
   at its start, across 4 GiB and at its end, and zeros between them */
static void far(const char *path)
{
	static char buf[8192];
	const long gib = 1024L * 1024 * 1024;
	struct stat st;
	int fd = open(path, O_RDWR);

	CHECK("a file of five gigabytes opens", fd >= 0 &&
	      fstat(fd, &st) == 0 && st.st_size == 5 * gib);
	CHECK("its start", pread(fd, buf, 5, 0) == 5 && !memcmp(buf, "start", 5));
	CHECK("across 4 GiB", pread(fd, buf, 12, 4 * gib - 6) == 12 &&
	      !memcmp(buf, "ACROSS4GIB..", 12));
	CHECK("its end, by lseek from there", lseek(fd, -3, SEEK_END) == 5 * gib - 3
	      && read(fd, buf, 10) == 3 && !memcmp(buf, "end", 3));
	CHECK("written across 4 GiB", pwrite(fd, "written", 7, 4 * gib - 3) == 7 &&
	      pread(fd, buf, 12, 4 * gib - 6) == 12 &&
	      !memcmp(buf, "ACRwritten..", 12));
	CHECK("its start is as it was", pread(fd, buf, 7, 0) == 7 &&
	      !memcmp(buf, "start\0\0", 7));
	memset(buf, 'a', sizeof(buf));
	CHECK("and written on behind its end",
	      pwrite(fd, buf, sizeof(buf), 5 * gib) == (ssize_t)sizeof(buf) &&
	      fstat(fd, &st) == 0 && st.st_size == 5 * gib + 8192);
	/* longer by a gigabyte without a gigabyte being written */
	CHECK("made longer", ftruncate(fd, 6 * gib) == 0 &&
	      pread(fd, buf, 100, 5 * gib + 8192 - 50) == 100 &&
	      buf[49] == 'a' && !buf[50] && !buf[99] &&
	      pread(fd, buf, 100, 6 * gib - 30) == 30 && !buf[0] && !buf[29]);
	CHECK("and cut, beyond 4 GiB",
	      ftruncate(fd, 5 * gib + 100) == 0 && fsync(fd) == 0);
	close(fd);
	CHECK("its length by its name", stat(path, &st) == 0 &&
	      st.st_size == 5 * gib + 100);
}

static long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Refused, and with the one answer that says why: a program told "no
   permission" would send its user looking for whose the file is */
#define ROFS(what, call) (errno = 0, \
	CHECK(what, (call) == -1 && errno == EROFS))

static void sealed(const char *top, const char *home)
{
	char buf[64], was[64], other[600];
	struct stat st, now;
	int fd;

	CHECK("the volume can be entered", chdir(top) == 0);
	fd = open("hello.txt", O_RDONLY);
	int n = (int)read(fd, was, sizeof(was));
	CHECK("a file on it opens, for reading", fd >= 0 && n > 0 &&
	      fstat(fd, &st) == 0 && st.st_size == n);
	CHECK("and shows itself as one nobody may write to",
	      !(st.st_mode & 0222) && stat("Users", &now) == 0 &&
	      S_ISDIR(now.st_mode) && !(now.st_mode & 0222));
	void *m = mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 0);
	CHECK("it can be mapped", m != MAP_FAILED && !memcmp(m, was, n));
	/* (EACCES on Linux: the file was not opened for writing. ThreadOS
	   maps no volume for that, sealed or not, and says ENODEV) */
	errno = 0;
	CHECK("but not to be written through",
	      mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) ==
	      MAP_FAILED && (errno == EACCES || errno == ENODEV));
	CHECK("asked beforehand, it may be read", access("hello.txt", R_OK) == 0);
	ROFS("and not written", access("hello.txt", W_OK));
	ROFS("nor may the folder", access("Users", W_OK));
	ROFS("open for writing", open("hello.txt", O_WRONLY));
	ROFS("open for both", open("hello.txt", O_RDWR));
	ROFS("open to be cut", open("hello.txt", O_WRONLY | O_TRUNC));
	int again = open("hello.txt", O_RDONLY | O_CREAT, 0644);
	CHECK("open or make, of one that is there: opened", again >= 0);
	close(again);
	ROFS("a new file", open("new.txt", O_WRONLY | O_CREAT, 0644));
	ROFS("a new file further down", open("Users/new.txt",
	                                    O_WRONLY | O_CREAT | O_EXCL, 0644));
	ROFS("a new folder", mkdir("new", 0755));
	errno = 0;
	CHECK("a folder that is there already: that",
	      mkdir("Users", 0755) == -1 && errno == EEXIST);
	ROFS("another name", rename("hello.txt", "bye.txt"));
	ROFS("another place", rename("hello.txt", "Users/hello.txt"));
	ROFS("a file taken away", unlink("hello.txt"));
	ROFS("a folder taken away", rmdir("Users"));
	struct timespec t[2] = { { 1000000000, 0 }, { 1000000000, 0 } };
	ROFS("another time", utimensat(AT_FDCWD, "hello.txt", t, 0));
	ROFS("another time, of the open file", futimens(fd, t));
	errno = 0;
	snprintf(other, sizeof(other), "%s/hello.txt", home);
	CHECK("moved to the system's disk: not by a rename",
	      rename("hello.txt", other) == -1 && errno == EXDEV);
	CHECK("what is not there is not there",
	      open("none.txt", O_WRONLY) == -1 && errno == ENOENT);

	CHECK("and all is as it was", fstat(fd, &now) == 0 &&
	      now.st_size == st.st_size && now.st_mtime == st.st_mtime &&
	      pread(fd, buf, sizeof(buf), 0) == n && !memcmp(buf, was, n) &&
	      stat("new.txt", &now) == -1 && stat("new", &now) == -1 &&
	      stat("bye.txt", &now) == -1 && stat("Users/new.txt", &now) == -1);
	close(fd);

	copy("hello.txt", other);
	fd = open(other, O_RDWR);
	CHECK("copied off it, it is a file like any other", fd >= 0 &&
	      pread(fd, buf, sizeof(buf), 0) == n && !memcmp(buf, was, n) &&
	      pwrite(fd, "J", 1, 0) == 1 && close(fd) == 0 && unlink(other) == 0);
}

static void hold(const char *path)
{
	static char buf[4096];
	long n = 0, before, slowest = 0;
	ssize_t w;
	struct stat st;
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);

	if (fd < 0 || chdir("/media") < 0)
		return;
	memset(buf, 'h', sizeof(buf));
	for (;;) {
		before = now_ms();
		w = write(fd, buf, sizeof(buf));
		if (now_ms() - before > slowest)
			slowest = now_ms() - before;
		if (w != (ssize_t)sizeof(buf) || n > 200000)
			break;
		if (!(n++ % 64))
			printf("[media] holding, %ld written\n", n);
		if (n >= 256)
			usleep(10000);
	}
	int e = errno, r = pread(fd, buf, 1, 0) < 0 ? errno : 0;
	/* The socket is looked at twice a second: the folder goes then */
	int s = 0;
	for (int i = 0; i < 50 && !s; i++) {
		s = stat(path, &st) < 0 ? errno : 0;
		usleep(100000);
	}
	int c = close(fd);
	printf("[media] held: after %ld writes errno %d, reading %d, by name %d, "
	       "close %d, the longest write took %ld ms\n", n, e, r, s, c,
	       slowest);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, 0, _IOLBF, 0);
	const char *what = argc > 1 ? argv[1] : "", *top = argc > 2 ? argv[2] : "";
	if (!strcmp(what, "list"))
		list(top);
	else if (!strcmp(what, "work"))
		work(top, argc > 3 ? argv[3] : 0);
	else if (!strcmp(what, "many"))
		many(top);
	else if (!strcmp(what, "copy") && argc > 3)
		copy(top, argv[3]);
	else if (!strcmp(what, "far"))
		far(top);
	else if (!strcmp(what, "sealed") && argc > 3)
		sealed(top, argv[3]);
	else if (!strcmp(what, "hold"))
		hold(top);
	printf("[media] %s done, %d failed\n", what, failures);
	return failures != 0;
}
