/* pread and pwrite from several threads at once (t_libc)
 *
 * Four threads read pieces of one file through one descriptor, each at
 * offsets of its own choosing, and every byte that comes back is
 * checked against the offset it should have come from; four more write
 * a second file, each its own quarter, in pieces. The descriptor's own
 * place is set before and must be where it was after: pread and pwrite
 * leave it alone. Then the edges - the end of the file, a negative
 * offset, a pipe, a closed descriptor, a write past the end.
 *
 * With pread made of lseek, read and lseek in the C library, a thread
 * stopped between them went on reading where another thread had just
 * put the place: HotSpot, loading classes from several threads out of
 * one archive (lib/modules), got bytes of the wrong class. Built on
 * Linux with glibc too, it prints the same lines there.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SIZE    (1 << 20)
#define THREADS 4
#define READS   3000
#define MOST    9000                 /* more than two pages a read */
#define PLACE   12345

static int fd;

/* The byte at an offset: a read from anywhere else shows */
static unsigned char byte_at(unsigned long off)
{
	return (unsigned char)((off * 2654435761UL) >> 13);
}

static unsigned long next(unsigned long *s)
{
	*s = *s * 6364136223846793005UL + 1442695040888963407UL;
	return *s >> 33;
}

static const char *err_name(int e)
{
	switch (e) {
	case EINVAL: return "EINVAL";
	case ESPIPE: return "ESPIPE";
	case EBADF:  return "EBADF";
	default:     return "another error";
	}
}

static void *reader(void *arg)
{
	unsigned long seed = (unsigned long)arg * 977 + 1;
	unsigned char *buf = malloc(MOST);
	long wrong = 0;
	for (int i = 0; i < READS; i++) {
		unsigned long off = next(&seed) % (SIZE - MOST);
		size_t len = 1 + next(&seed) % MOST;
		ssize_t n = pread(fd, buf, len, off);
		int bad = n != (ssize_t)len;
		for (ssize_t k = 0; !bad && k < n; k++)
			bad = buf[k] != byte_at(off + k);
		wrong += bad;
	}
	free(buf);
	return (void *)wrong;
}

static void *writer(void *arg)
{
	unsigned long t = (unsigned long)arg, seed = t * 31 + 7;
	unsigned long at = t * (SIZE / THREADS), end = at + SIZE / THREADS;
	unsigned char *buf = malloc(MOST);
	long failed = 0;
	while (at < end) {
		size_t len = 1 + next(&seed) % MOST;
		if (len > end - at)
			len = end - at;
		for (size_t k = 0; k < len; k++)
			buf[k] = byte_at(at + k) ^ 0x5A;
		failed += pwrite(fd, buf, len, at) != (ssize_t)len;
		at += len;
	}
	free(buf);
	return (void *)failed;
}

static long run(void *(*fn)(void *))
{
	pthread_t th[THREADS];
	long sum = 0;
	for (long t = 0; t < THREADS; t++)
		pthread_create(&th[t], 0, fn, (void *)t);
	for (int t = 0; t < THREADS; t++) {
		void *r;
		pthread_join(th[t], &r);
		sum += (long)r;
	}
	return sum;
}

int main(void)
{
	static unsigned char block[65536];
	const char *name = "preadrace.dat";

	fd = open(name, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		perror(name);
		return 1;
	}
	for (unsigned long at = 0; at < SIZE; at += sizeof block) {
		for (size_t k = 0; k < sizeof block; k++)
			block[k] = byte_at(at + k);
		if (write(fd, block, sizeof block) != sizeof block) {
			perror("write");
			return 1;
		}
	}
	lseek(fd, PLACE, SEEK_SET);
	long wrong = run(reader);
	printf("pread: %d threads, %d reads each of up to %d bytes: %ld wrong\n",
	       THREADS, READS, MOST, wrong);
	printf("the descriptor's place after them: %ld\n",
	       (long)lseek(fd, 0, SEEK_CUR));

	/* the edges, on the same file */
	unsigned char small[200];
	printf("pread at the end: %ld; across it: %ld; of nothing: %ld\n",
	       (long)pread(fd, small, 100, SIZE),
	       (long)pread(fd, small, 200, SIZE - 100),
	       (long)pread(fd, small, 0, 5));
	errno = 0;
	long r = pread(fd, small, 10, -1);
	printf("pread at -1: %ld, %s\n", r, err_name(errno));
	int p[2];
	if (pipe(p) == 0) {
		errno = 0;
		r = pread(p[0], small, 10, 0);
		int e1 = errno;
		errno = 0;
		long w = pwrite(p[1], "x", 1, 0);
		printf("a pipe: pread %ld, %s; pwrite %ld, %s\n", r, err_name(e1),
		       w, err_name(errno));
		close(p[0]);
		close(p[1]);
	}
	close(fd);

	errno = 0;
	r = pread(fd, small, 10, 0);
	printf("a closed descriptor: %ld, %s\n", r, err_name(errno));

	fd = open(name, O_RDWR | O_TRUNC);
	if (fd < 0) {
		perror(name);
		return 1;
	}
	lseek(fd, 777, SEEK_SET);
	long failed = run(writer);
	long place = (long)lseek(fd, 0, SEEK_CUR);
	long bad = 0;
	for (unsigned long at = 0; at < SIZE; at += sizeof block) {
		if (pread(fd, block, sizeof block, at) != sizeof block) {
			bad += sizeof block;
			continue;
		}
		for (size_t k = 0; k < sizeof block; k++)
			bad += block[k] != (byte_at(at + k) ^ 0x5A);
	}
	printf("pwrite: %d threads, each its quarter in pieces: %ld failed, "
	       "%ld wrong bytes in the file\n", THREADS, failed, bad);
	printf("the descriptor's place after them: %ld\n", place);

	/* past the end: the file grows, and what lies between reads as 0 */
	long w = pwrite(fd, "tail", 4, SIZE + 100);
	long size = (long)lseek(fd, 0, SEEK_END);
	int zeros = pread(fd, small, 100, SIZE) == 100;
	for (int k = 0; zeros && k < 100; k++)
		zeros = small[k] == 0;
	printf("pwrite past the end: %ld; the file is %ld bytes, the gap reads "
	       "zeros: %s\n", w, size, zeros ? "yes" : "no");
	close(fd);
	unlink(name);
	printf("the end\n");
	return 0;
}
