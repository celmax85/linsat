// SPDX-License-Identifier: MIT
/* Unit tests: make check */
#define LINSAT_TEST
#include "linsat.c"
#undef NDEBUG
#include <assert.h>

/* measure, score: published WinSAT outputs */
static const struct pt SEQ[] = {
	{ 128.59, 7.0 },  { 850.72, 8.3 },  { 988.37, 8.4 },  { 1578.14, 8.8 },
	{ 1642.33, 8.9 }, { 2344.55, 9.1 }, { 2369.77, 9.1 }, { 2390.54, 9.1 },
	{ 2488.73, 9.1 }, { 3091.58, 9.2 }, { 3353.96, 9.3 }, { 3400.59, 9.3 },
	{ 3413, 9.3 },	  { 6224.73, 9.9 }
};

static const struct pt RND[] = {
	{ 1.75, 4.1 },	  { 114.07, 7.2 },  { 116.72, 7.2 },  { 158.98, 7.5 },
	{ 237.77, 7.9 },  { 276.28, 8.0 },  { 398.34, 8.2 },  { 656.37, 8.4 },
	{ 681.72, 8.5 },  { 1001.42, 8.8 }, { 1194.21, 9.0 }, { 1397.21, 9.1 },
	{ 1623.38, 9.1 }, { 1667.38, 9.1 }, { 1686.09, 9.2 }
};

int main(void)
{
	static const uint32_t abc[8] = { 0xba7816bf, 0x8f01cfea, 0x414140de,
					 0x5dae2223, 0xb00361a3, 0x96177a9c,
					 0xb410ff61, 0xf20015ad };
	const struct pt *all[] = { S_CPU, S_MEM, S_SEQ, S_RND, S_GPU }, *p;
	uint8_t b[64] = { 'a', 'b', 'c', 0x80 };
	uint32_t h[8];
	struct stat st;
	dev_t dev;
	int i;

	b[63] = 24;
	memcpy(h, SHA_INIT, sizeof(h));
	sha256_block(h, b);
	assert(!memcmp(h, abc, sizeof(h)));
	for (i = 0; i < 5; i++) {
		assert(score(all[i], 0) == 1);
		assert(fabs(score(all[i], 1e12) - 9.9) < 0.001);
		for (p = all[i]; p->x > 0; p++) {
			assert(fabs(score(all[i], p->x) - p->y) < 0.001);
			if (p[1].x > 0)
				assert(p[1].x > p->x && p[1].y > p->y);
		}
	}
	for (i = 0; i < (int)(sizeof(SEQ) / sizeof(*SEQ)); i++)
		assert(fabs(score(S_SEQ, SEQ[i].x) - SEQ[i].y) <= .1);
	for (i = 0; i < (int)(sizeof(RND) / sizeof(*RND)); i++)
		assert(fabs(score(S_RND, RND[i].x) - RND[i].y) <= .1);
	/* the mount table must agree with stat on ordinary filesystems */
	assert(!stat(".", &st));
	dev = mount_dev(".");
	assert(!major(st.st_dev) || !dev || dev == st.st_dev);
	(void)full_run;
	(void)show;
	(void)usage;
	puts("ok");
	return 0;
}
