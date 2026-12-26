// SPDX-License-Identifier: MIT
/*
 * linsat - rate a Linux machine from 1.0 to 9.9, in the spirit of WinSAT.
 */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <libintl.h>
#include <locale.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define VERSION "0.1.0"
#define SCALE_VERSION 3 /* bump whenever a scale or a workload changes */
#define MIB ((size_t)1 << 20)

#ifndef LOCALEDIR
#define LOCALEDIR "/usr/local/share/locale"
#endif
#define _(s) gettext(s)
#define N_(s) s /* marks a string for xgettext, translated later */

/* ---- scales: (measure, score) points, log-interpolated ---- */
struct pt {
	double x, y;
};

static const struct pt S_CPU[] = { { 120, 1 },	   { 600, 3 },	{ 1800, 5 },
				   { 4800, 7 },	   { 9600, 8 }, { 18000, 9 },
				   { 36000, 9.9 }, { 0, 0 } };
static const struct pt S_MEM[] = { { 1, 1 },	 { 4, 4 },    { 10, 6 },
				   { 20, 7.5 },	 { 40, 8.5 }, { 80, 9.3 },
				   { 150, 9.9 }, { 0, 0 } }; /* GB/s */
/*
 * Disk, MB/s: fitted to published WinSAT results (see README). The first point
 * of each, and the last one of S_RND, are extrapolated.
 */
static const struct pt S_SEQ[] = { { 5, 1 },	  { 128.6, 7 },	  { 850, 8.3 },
				   { 988, 8.4 },  { 1600, 8.85 }, { 2400, 9.1 },
				   { 3090, 9.2 }, { 3400, 9.3 },  { 6225, 9.9 },
				   { 0, 0 } };
static const struct pt S_RND[] = { { .3, 1 },	 { 1.75, 4.1 },	 { 115, 7.2 },
				   { 159, 7.5 }, { 238, 7.9 },	 { 276, 8 },
				   { 398, 8.2 }, { 670, 8.45 },	 { 1001, 8.8 },
				   { 1194, 9 },	 { 1680, 9.15 }, { 4000, 9.9 },
				   { 0, 0 } };
/* frames per second in 4K, geometric mean of the scenes */
static const struct pt S_GPU[] = { { 4, 1 },	  { 20, 3 },	 { 60, 5 },
				   { 200, 6.8 },  { 500, 7.7 },	 { 1000, 8.3 },
				   { 2500, 9.1 }, { 8000, 9.9 }, { 0, 0 } };

static double score(const struct pt *p, double v)
{
	if (!(v > p->x))
		return p->y;
	for (; p[1].x > 0; p++)
		if (v <= p[1].x)
			return p->y + (p[1].y - p->y) * log(v / p->x) /
					      log(p[1].x / p->x);
	return p->y;
}

/* ---- output: terminal, plus the saved report on a full run ---- */
static FILE *report;

__attribute__((format(printf, 1, 2))) static void out(const char *f, ...)
{
	va_list a;

	va_start(a, f);
	vprintf(f, a);
	va_end(a);
	fflush(stdout);
	if (report) {
		va_start(a, f);
		vfprintf(report, f, a);
		va_end(a);
	}
}

/* printf pads bytes: allow for UTF-8 continuation bytes */
static int pad(const char *s)
{
	int n = 10;

	for (; *s; s++)
		n += (*s & 0xc0) == 0x80;
	return n;
}

static double result(const char *name, double s)
{
	char bar[21];
	int n = (int)(s * 2 + .5);

	memset(bar, '#', sizeof(bar));
	bar[n > 20 ? 20 : n] = 0;
	out("%-*s %.1f  %s\n", pad(name), name, s, bar);
	return s;
}

static double skip(const char *name, const char *why)
{
	out("%-*s --   %s\n", pad(name), name, why);
	return 0;
}

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static uint32_t rnd(uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

static int ncpu(void)
{
	long n = sysconf(_SC_NPROCESSORS_ONLN);

	return n < 1 ? 1 : n > 1024 ? 1024 : (int)n;
}

/* ---- hardware names: models only, never serial numbers ---- */

/* value of the first line starting with key; an empty key reads any line */
static int read_value(const char *file, const char *key, char *buf, size_t n)
{
	char l[512], *v;
	size_t len = strlen(key);
	FILE *f = fopen(file, "r");

	*buf = 0;
	if (!f)
		return 0;
	while (!*buf && fgets(l, sizeof(l), f)) {
		if (strncmp(l, key, len))
			continue;
		v = l + len;
		v += strspn(v, " \t:=\"");
		len = strlen(v);
		while (len && strchr(" \t\r\n\"", v[len - 1]))
			len--;
		v[len] = 0;
		snprintf(buf, n, "%s", v);
		break;
	}
	fclose(f);
	return *buf != 0;
}

static void cpu_name(char *buf, size_t n)
{
	/* x86 and some ARM, MIPS, Raspberry Pi, RISC-V */
	static const char *const KEYS[] = { "model name", "cpu model",
					    "Model\t", "uarch" };
	struct utsname u;
	size_t i;

	for (i = 0; i < sizeof(KEYS) / sizeof(*KEYS); i++)
		if (read_value("/proc/cpuinfo", KEYS[i], buf, n))
			return;
	snprintf(buf, n, "%s", uname(&u) ? "?" : u.machine);
}

/* btrfs reports a virtual device: find the real one in the mount table */
static dev_t mount_dev(const char *dir)
{
	char l[4096], at[1024], src[1024], real[4096], *sep;
	size_t len, best = 0;
	struct stat st;
	dev_t dev = 0;
	FILE *f;

	if (!realpath(dir, real))
		return 0;
	f = fopen("/proc/self/mountinfo", "r");
	if (!f)
		return 0;
	while (fgets(l, sizeof(l), f)) {
		sep = strstr(l, " - ");
		if (!sep || sscanf(l, "%*s %*s %*s %*s %1023s", at) != 1 ||
		    sscanf(sep, " - %*s %1023s", src) != 1)
			continue;
		len = strlen(at);
		if (len < best || strncmp(real, at, len) ||
		    (len > 1 && real[len] && real[len] != '/'))
			continue;
		best = len;
		dev = !stat(src, &st) && S_ISBLK(st.st_mode) ? st.st_rdev : 0;
	}
	fclose(f);
	return dev;
}

static int disk_name(dev_t dev, char *buf, size_t n)
{
	/* whole disk, partition, then the same for memory cards */
	static const char *const FILES[] = { "device/model", "../device/model",
					     "device/name", "../device/name" };
	char dir[512], path[600];
	size_t i;
	int depth, found;
	glob_t g;

	snprintf(dir, sizeof(dir), "/sys/dev/block/%u:%u", major(dev),
		 minor(dev));
	/* encryption, LVM and RAID: follow the first underlying device */
	for (depth = 0; depth < 5; depth++) {
		for (i = 0; i < sizeof(FILES) / sizeof(*FILES); i++) {
			snprintf(path, sizeof(path), "%s/%s", dir, FILES[i]);
			if (read_value(path, "", buf, n))
				return 1;
		}
		snprintf(path, sizeof(path), "%s/slaves/*", dir);
		found = !glob(path, 0, NULL, &g);
		if (found)
			snprintf(dir, sizeof(dir), "%s", g.gl_pathv[0]);
		globfree(&g);
		if (!found)
			break;
	}
	return 0;
}

/* ---- CPU: hashing, compression, floating point ---- */
#define BUF (256 * 1024)
#define HBITS 13

static const uint32_t K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
	0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
	0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
	0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
	0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
	0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
	0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
	0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
	0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static const uint32_t SHA_INIT[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372,
				      0xa54ff53a, 0x510e527f, 0x9b05688c,
				      0x1f83d9ab, 0x5be0cd19 };

static inline uint32_t ror(uint32_t x, int n)
{
	return x >> n | x << (32 - n);
}

static void sha256_block(uint32_t h[8], const uint8_t *p)
{
	uint32_t w[64], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4],
			f = h[5], g = h[6], k = h[7], x, y;
	int i;

	for (i = 0; i < 16; i++, p += 4)
		w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
		       (uint32_t)p[2] << 8 | p[3];
	for (; i < 64; i++) {
		x = w[i - 15];
		y = w[i - 2];
		w[i] = w[i - 16] + w[i - 7] +
		       (ror(x, 7) ^ ror(x, 18) ^ x >> 3) +
		       (ror(y, 17) ^ ror(y, 19) ^ y >> 10);
	}
	for (i = 0; i < 64; i++) {
		x = k + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) +
		    ((e & f) ^ (~e & g)) + K[i] + w[i];
		y = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) +
		    ((a & b) ^ (a & c) ^ (b & c));
		k = g;
		g = f;
		f = e;
		e = d + x;
		d = c;
		c = b;
		b = a;
		a = x + y;
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
	h[5] += f;
	h[6] += g;
	h[7] += k;
}

static double k_sha(uint8_t *b, uint32_t *tab)
{
	uint32_t h[8];
	size_t i;
	(void)tab;
	memcpy(h, SHA_INIT, sizeof(h));
	for (i = 0; i < BUF; i += 64)
		sha256_block(h, b + i);
	b[0] ^= h[0] & 1; /* keep the result alive */
	return BUF / 1e6;
}

/* greedy LZ77 match search: branches and cache accesses */
static double k_lz(uint8_t *b, uint32_t *tab)
{
	size_t i = 0, len;
	uint32_t v, c, h, size = 0;

	memset(tab, 0, sizeof(*tab) << HBITS);
	while (i + 4 < BUF) {
		memcpy(&v, b + i, 4);
		h = v * 2654435761u >> (32 - HBITS);
		c = tab[h];
		tab[h] = (uint32_t)i;
		for (len = 0;
		     c < i && i + len < BUF && b[c + len] == b[i + len]; len++)
			;
		if (len >= 4) {
			i += len;
			size += 3;
		} else {
			i++;
			size++;
		}
	}
	b[0] ^= size & 1;
	return BUF / 1e6;
}

static double k_float(uint8_t *b, uint32_t *tab)
{
	int x, y, i;
	long n = 0;
	(void)tab;
	for (y = 0; y < 48; y++)
		for (x = 0; x < 48; x++) {
			double cr = x / 24.0 - 1.5, ci = y / 24.0 - 1.0, r = 0,
			       m = 0, t;
			for (i = 0; i < 500 && r * r + m * m < 4; i++) {
				t = r * r - m * m + cr;
				m = 2 * r * m + ci;
				r = t;
			}
			n += i;
		}
	b[0] ^= n & 1;
	return n / 1e6;
}

/* ref: rate of one thread of a Core i7-12700H, worth 1000 points */
static const struct kernel {
	const char *name, *unit;
	double (*f)(uint8_t *buf, uint32_t *tab);
	double ref;
} KERNELS[] = { { N_("SHA-256 hashing"), N_("MB/s"), k_sha, 377 },
		{ N_("LZ compression"), N_("MB/s"), k_lz, 1260 },
		{ N_("Floating point"), N_("Miter/s"), k_float, 480 } };
#define NK 3

struct job {
	pthread_t t;
	const struct kernel *k;
	double rate;
};

static void *cpu_worker(void *arg)
{
	struct job *j = arg;
	uint8_t *b = malloc(BUF);
	uint32_t *tab = malloc(sizeof(*tab) << HBITS), s = 42, w;
	double t0, t, work = 0;
	size_t i = 0;

	if (b && tab) {
		while (i <
		       BUF) /* pseudo-text: words from a 512-word vocabulary */
			for (w = (rnd(&s) & 511) * 7919 + 1; i < BUF; w /= 26) {
				b[i++] = w ? 'a' + w % 26 : ' ';
				if (!w)
					break;
			}
		t0 = now();
		do
			work += j->k->f(b, tab);
		while ((t = now() - t0) < 1);
		j->rate = work / t;
	}
	free(b);
	free(tab);
	return NULL;
}

static double cpu_rate(const struct kernel *k, int n)
{
	struct job *j = calloc(n, sizeof(*j));
	double sum = 0;
	int i, started = 0;

	if (!j)
		return 0;
	for (i = 0; i < n; i++, started++) {
		j[i].k = k;
		if (pthread_create(&j[i].t, NULL, cpu_worker, &j[i]))
			break;
	}
	for (i = 0; i < started; i++) {
		pthread_join(j[i].t, NULL);
		sum += j[i].rate;
	}
	free(j);
	return sum;
}

static double test_cpu(void)
{
	const char *name = _("CPU");
	double one[NK], all[NK], p1 = 0, pn = 0, s;
	char model[256];
	int i, n = ncpu();

	for (i = 0; i < NK; i++) {
		one[i] = cpu_rate(&KERNELS[i], 1);
		all[i] = n > 1 ? cpu_rate(&KERNELS[i], n) : one[i];
		if (one[i] <= 0 || all[i] <= 0)
			return skip(name, _("not enough memory"));
		p1 += log(one[i] / KERNELS[i].ref) / NK;
		pn += log(all[i] / KERNELS[i].ref) / NK;
	}
	p1 = 1000 * exp(p1);
	pn = 1000 * exp(pn);
	s = result(name, score(S_CPU, pn));
	cpu_name(model, sizeof(model));
	out("    %s\n", model);
	out(_("    1 thread: %.0f pts, %d threads: %.0f pts\n"), p1, n, pn);
	for (i = 0; i < NK; i++)
		out("    %s: %.0f / %.0f %s\n", _(KERNELS[i].name), one[i],
		    all[i], _(KERNELS[i].unit));
	return s;
}

/* ---- memory: STREAM-like triad, then random-access latency ---- */
static size_t mem_available(void)
{
	char l[128];
	unsigned long long v, avail = 0, old = 0;
	FILE *f = fopen("/proc/meminfo", "r");

	if (!f)
		return 0;
	while (fgets(l, sizeof(l), f)) {
		if (sscanf(l, "MemAvailable: %llu", &v) == 1)
			avail = v;
		if (sscanf(l, "MemFree: %llu", &v) == 1 ||
		    sscanf(l, "Cached: %llu", &v) == 1)
			old += v;
	}
	fclose(f);
	if (!avail)
		avail = old; /* kernels before 3.14 */
	if (avail > 3145728)
		avail = 3145728; /* 3 GiB is all we need, and fits a 32-bit size_t */
	return (size_t)(avail / 1024) * MIB;
}

struct triad {
	pthread_t t;
	double *a, *b, *c;
	size_t n;
	int runs;
};

static void *triad_worker(void *arg)
{
	struct triad *j = arg;

	double *restrict a = j->a;
	const double *restrict b = j->b, *restrict c = j->c;
	size_t i, n = j->n;
	int r;

	for (r = 0; r < j->runs; r++) {
		for (i = 0; i < n; i++)
			a[i] = b[i] + 3.0 * c[i];
		__asm__ volatile("" : : "r"(a) : "memory");
	}
	return NULL;
}

static double triad_run(struct triad *j, int nt, int runs)
{
	double t = now();
	int i, ok = 0;

	for (i = 0; i < nt; i++, ok++) {
		j[i].runs = runs;
		if (pthread_create(&j[i].t, NULL, triad_worker, &j[i]))
			break;
	}
	for (i = 0; i < ok; i++)
		pthread_join(j[i].t, NULL);
	return ok ? 24.0 * j[0].n * ok * runs / (now() - t) / 1e9 : 0;
}

static double test_mem(void)
{
	const char *name = _("Memory");
	struct triad j[8];
	size_t total = mem_available() / 4, n, i, k, *p;
	int nt = ncpu() > 8 ? 8 : ncpu(), t, r;
	double best = 0, v, t0, ns, s;
	void *m;
	uint32_t seed = 42;

	if (total > 768 * MIB)
		total = 768 * MIB;
	if (total < 24 * MIB || posix_memalign(&m, 4096, total))
		return skip(name, _("not enough free memory"));
	memset(m, 0, total);
	n = total / 24 / nt / 512 * 512;
	for (t = 0; t < nt; t++) {
		j[t].a = (double *)m + 3 * n * t;
		j[t].b = j[t].a + n;
		j[t].c = j[t].b + n;
		j[t].n = n;
	}
	for (r = 0, t0 = now(); r < 3 || (r < 200 && now() - t0 < 2); r++) {
		v = triad_run(j, nt, 2);
		if (v > best)
			best = v;
	}

	/* one random cycle over cache lines (Sattolo), then follow it */
	n = (total < 256 * MIB ? total : 256 * MIB) / 64;
	p = m;
#define P(x) p[(x) * (64 / sizeof(*p))]
	for (i = 0; i < n; i++)
		P(i) = i;
	for (i = n - 1; i > 0; i--) {
		k = rnd(&seed) % i;
		size_t x = P(i);

		P(i) = P(k);
		P(k) = x;
	}
	for (i = 0, k = 0, t0 = now(); i < 5000000; i++)
		k = P(k);
	ns = (now() - t0) / i * 1e9;
	__asm__ volatile("" : : "r"(k));
	free(m);
	s = result(name, score(S_MEM, best));
	out(_("    %.1f GiB usable\n"), (double)sysconf(_SC_PHYS_PAGES) *
						sysconf(_SC_PAGESIZE) /
						(1 << 30));
	out(_("    Bandwidth: %.1f GB/s, latency: %.0f ns\n"), best, ns);
	return s;
}

/* ---- disk: the scratch file is unlinked as soon as it is open ---- */
static double test_disk(const char *dir)
{
	const char *name = _("Disk");
	char path[4096], *b;
	void *m = NULL;
	char model[256];
	struct statvfs v;
	struct stat st;
	const size_t B = 4 * MIB;
	off_t size, len = 0, o;
	double t0, t, w, r = 0, rr, s;
	long n;
	int fd, fl, direct;
	uint32_t seed = 7;

	if (!dir)
		dir = getenv("HOME");
	if (!dir || !*dir)
		dir = "/var/tmp";
	if (snprintf(path, sizeof(path), "%s/.linsat-XXXXXX", dir) >=
	    (int)sizeof(path))
		return skip(name, dir);
	fd = mkstemp(path);
	if (fd < 0)
		return skip(name, strerror(errno));
	unlink(path);
	if (fstatvfs(fd, &v) || fstat(fd, &st))
		goto fail;
	size = (off_t)v.f_bavail * v.f_frsize / 4 / B * B;
	if (size > (off_t)(1024 * MIB))
		size = (off_t)(1024 * MIB);
	if (size < (off_t)(64 * MIB)) {
		close(fd);
		return skip(name, _("not enough free space"));
	}
	errno = posix_memalign(&m, 4096, B);
	if (errno)
		goto fail;
	b = m;
	for (o = 0; o < (off_t)(B / 4); o++)
		((uint32_t *)m)[o] = rnd(&seed); /* incompressible */

	fl = fcntl(fd, F_GETFL);
	direct = !fcntl(fd, F_SETFL, fl | O_DIRECT);
	if (direct && pwrite(fd, b, B, 0) != (ssize_t)B)
		direct = 0;
	if (!direct)
		fcntl(fd, F_SETFL, fl);

	for (t0 = now();
	     len < size && (len < (off_t)(64 * MIB) || now() - t0 < 10);
	     len += B) {
		memcpy(b, &len, sizeof(len));
		errno = ENOSPC;
		if (pwrite(fd, b, B, len) != (ssize_t)B)
			goto fail;
	}
	if (fsync(fd))
		goto fail;
	w = len / (now() - t0) / 1e6;

	posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
	for (o = 0, t0 = now(); (t = now() - t0) < 3; o += B) {
		if (o == len) {
			if (!direct)
				break;
			o = 0;
		}
		if (pread(fd, b, B, o) != (ssize_t)B)
			goto fail;
		r += B / 1e6;
	}
	r /= t;

	posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
	posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM);
	for (n = 0, t0 = now(); (t = now() - t0) < 3; n++)
		if (pread(fd, b, 16384,
			  (off_t)(rnd(&seed) % (uint32_t)(len / 16384)) *
				  16384) != 16384)
			goto fail;
	rr = n * 16384 / t / 1e6;
	close(fd);
	free(m);

	s = result(name, (score(S_SEQ, r) + score(S_RND, rr)) / 2);
	if (disk_name(major(st.st_dev) ? st.st_dev : mount_dev(dir), model,
		      sizeof(model)))
		out("    %s\n", model);
	out(_("    Read: %.0f MB/s, write: %.0f MB/s, random 16K read: %.1f MB/s\n"),
	    r, w, rr);
	if (!direct)
		out("    %s\n",
		    _("no direct I/O here: approximate, the cache may inflate it"));
	return s;
fail:
	n = errno;
	close(fd);
	free(m);
	return skip(name, strerror((int)n));
}

/* ---- graphics: optional, through glmark2 ---- */
#define SCENES 3

/* returns frames per second, 0 on failure */
static double glmark2(const char *bin, char *const env[], char *gpu, size_t gsz)
{
	int p[2], n = 0, st;
	double fps = 0;
	char l[512], *v;
	pid_t pid;
	FILE *f;

	if (pipe(p))
		return 0;
	fflush(NULL);
	pid = fork();
	if (pid < 0) {
		close(p[0]);
		close(p[1]);
		return 0;
	}
	if (!pid) {
		int nul = open("/dev/null", O_RDWR);

		dup2(nul, 0);
		dup2(p[1], 1);
		dup2(nul, 2);
		close(p[0]);
		close(p[1]);
		for (; *env; env++)
			putenv(*env);
		alarm(60); /* survives exec: a stuck driver cannot hang us */
		execlp(bin, bin, "--off-screen", "-s", "3840x2160", "-b",
		       "terrain:duration=3", "-b", "refract:duration=3", "-b",
		       "effect2d:kernel=1,1,1,1,1;1,1,1,1,1;1,1,1,1,1;"
		       "1,1,1,1,1;1,1,1,1,1;:duration=3",
		       (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	f = fdopen(p[0], "r");
	if (f) {
		while (fgets(l, sizeof(l), f)) {
			l[strcspn(l, "\r\n")] = 0;
			v = strstr(l, "GL_RENDERER:");
			if (v) {
				v += 12;
				snprintf(gpu, gsz, "%s", v + strspn(v, " "));
			}
			v = strstr(l, " FPS: ");
			if (v) {
				fps += log(fmax(atoi(v + 6), 1)) / SCENES;
				n++;
			}
		}
		fclose(f);
	} else {
		close(p[0]);
	}
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	/* a scene the card cannot draw counts as 1 frame per second */
	return n ? exp(fps) : 0;
}

static double test_gpu(void)
{
	static const char *const BINS[] = { "glmark2-wayland",
					    "glmark2-es2-wayland", "glmark2",
					    "glmark2-es2" };
	static const char *const ICD[] = {
		"/usr/share/glvnd/egl_vendor.d/10_nvidia.json",
		"/etc/glvnd/egl_vendor.d/10_nvidia.json"
	};
	const char *name = _("Graphics");
	char egl[128], gpu[2][256] = { "?", "?" };
	char *none[] = { NULL }, *prime[] = { "DRI_PRIME=1", NULL };
	char *nv[] = { "__NV_PRIME_RENDER_OFFLOAD=1",
		       "__GLX_VENDOR_LIBRARY_NAME=nvidia", NULL, NULL };
	const char *w = getenv("WAYLAND_DISPLAY"), *x = getenv("DISPLAY");
	double fps[2] = { 0, 0 }, s;
	int i, k;

	if (!(w && *w) && !(x && *x))
		return skip(name, _("no graphical session"));
	for (i = w && *w ? 0 : 2; i < 4; i++) {
		fps[0] = glmark2(BINS[i], none, gpu[0], sizeof(gpu[0]));
		if (fps[0])
			break;
	}
	if (i == 4)
		return skip(name, _("glmark2 is missing or failed"));
	/* second GPU of a hybrid laptop */
	if (!access("/proc/driver/nvidia/version", F_OK)) {
		for (k = 0; k < 2; k++)
			if (!nv[2] && !access(ICD[k], R_OK)) {
				snprintf(egl, sizeof(egl),
					 "__EGL_VENDOR_LIBRARY_FILENAMES=%s",
					 ICD[k]);
				nv[2] = egl;
			}
		if (!strstr(gpu[0], "NVIDIA"))
			fps[1] = glmark2(BINS[i], nv, gpu[1], sizeof(gpu[1]));
	} else if (!access("/dev/dri/renderD129", F_OK)) {
		fps[1] = glmark2(BINS[i], prime, gpu[1], sizeof(gpu[1]));
	}

	s = result(name, score(S_GPU, fmax(fps[0], fps[1])));
	for (k = 0; k < 2; k++)
		if (fps[k] && (!k || strcmp(gpu[0], gpu[1])))
			out(_("    %s: %.0f FPS in 4K\n"), gpu[k], fps[k]);
	return s;
}

/* ---- command line ---- */
static int data_path(char *p, size_t n, int create)
{
	const char *d = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
	char *c;
	int len;

	if (d && *d == '/')
		len = snprintf(p, n, "%s/linsat/last.txt", d);
	else if (h && *h)
		len = snprintf(p, n, "%s/.local/share/linsat/last.txt", h);
	else
		return -1;
	if (len < 0 || (size_t)len >= n)
		return -1;
	if (create)
		for (c = p + 1; (c = strchr(c, '/')); c++) {
			*c = 0;
			mkdir(p, 0755);
			*c = '/';
		}
	return 0;
}

static int full_run(void)
{
	char path[4096], tmp[4200], date[32], os[256];
	struct utsname u;
	time_t t = time(NULL);
	double s[4], base = 10;
	int i, n = 0, saved = 0;

	if (!data_path(path, sizeof(path), 1)) {
		snprintf(tmp, sizeof(tmp), "%s.%ld", path, (long)getpid());
		report = fopen(tmp, "w");
	}
	strftime(date, sizeof(date), "%Y-%m-%d %H:%M", localtime(&t));
	out(_("linsat %s (scale %d) - %s\n"), VERSION, SCALE_VERSION, date);
	if (!read_value("/etc/os-release", "PRETTY_NAME", os, sizeof(os)))
		snprintf(os, sizeof(os), "Linux");
	if (!uname(&u))
		out("%s, %s %s\n", os, u.release, u.machine);
	out("\n");
	/* one at a time: parallel tests would disturb each other */
	s[0] = test_cpu();
	s[1] = test_mem();
	s[2] = test_gpu();
	s[3] = test_disk(NULL);
	for (i = 0; i < 4; i++)
		if (s[i] > 0) {
			n++;
			if (s[i] < base)
				base = s[i];
		}
	if (n)
		out(_("\nBASE SCORE %.1f  (lowest of %d tests out of 4)\n"),
		    base, n);
	if (report) {
		saved = !ferror(report);
		saved = !fclose(report) && saved && !rename(tmp, path);
		if (!saved)
			unlink(tmp);
	}
	if (!saved)
		fprintf(stderr, "linsat: %s\n", _("could not save the report"));
	return n ? 0 : 1;
}

static int show(void)
{
	char p[4096];
	int c;
	FILE *f = data_path(p, sizeof(p), 0) ? NULL : fopen(p, "r");

	if (!f) {
		fprintf(stderr, "linsat: %s\n",
			_("no saved report, run linsat first"));
		return 1;
	}
	while ((c = getc(f)) != EOF)
		putchar(c);
	fclose(f);
	return 0;
}

static int usage(FILE *f)
{
	fputs(_("Usage: linsat [cpu | mem | gpu | disk [DIR] | show]\n"
		"Rate this machine from 1.0 to 9.9. Without argument, run every test.\n"
		"  show   print the last full report\n  -h     help\n  -V     version\n"),
	      f);
	return f == stdout ? 0 : 2;
}

#ifndef LINSAT_TEST
int main(int argc, char **argv)
{
	const char *c = argc > 1 ? argv[1] : "";

	/* not LC_NUMERIC: numbers keep a dot whatever the language */
	setlocale(LC_CTYPE, "");
	setlocale(LC_MESSAGES, "");
	bindtextdomain("linsat", LOCALEDIR);
	textdomain("linsat");

	if (argc < 2)
		return full_run();
	if (!strcmp(c, "disk") && argc <= 3)
		return !(test_disk(argv[2]) > 0);
	if (argc > 2)
		return usage(stderr);
	if (!strcmp(c, "cpu"))
		return !(test_cpu() > 0);
	if (!strcmp(c, "mem"))
		return !(test_mem() > 0);
	if (!strcmp(c, "gpu"))
		return !(test_gpu() > 0);
	if (!strcmp(c, "show"))
		return show();
	if (!strcmp(c, "-h") || !strcmp(c, "--help"))
		return usage(stdout);
	if (!strcmp(c, "-V") || !strcmp(c, "--version"))
		return puts("linsat " VERSION) < 0;
	return usage(stderr);
}
#endif
