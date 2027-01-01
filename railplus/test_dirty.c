/* Offline tests for xf_dirty_merge (railplus rp8). No X11/display/session needed. */
#include <stdio.h>
#include <string.h>
#include "xf_dirty.h"

#define CHECK(expr)                                                            \
	do                                                                         \
	{                                                                          \
		if (!(expr))                                                           \
		{                                                                      \
			fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #expr);       \
			return 1;                                                          \
		}                                                                      \
	} while (0)

static RECTANGLE_16 R(UINT16 l, UINT16 t, UINT16 r, UINT16 b)
{
	RECTANGLE_16 x = { l, t, r, b };
	return x;
}

/* Pixel coverage bitmap over [0,64)x[0,64). */
#define GRID 64
static unsigned char cover[GRID][GRID];

static void cover_clear(void)
{
	memset(cover, 0, sizeof(cover));
}

static void cover_add(const RECTANGLE_16* rs, UINT32 n)
{
	for (UINT32 i = 0; i < n; i++)
	{
		for (UINT32 y = rs[i].top; y < rs[i].bottom; y++)
			for (UINT32 x = rs[i].left; x < rs[i].right; x++)
			{
				if ((x < GRID) && (y < GRID))
					cover[y][x]++;
			}
	}
}

/* Check that merged output covers exactly the same pixels as the input,
 * with no pixel painted twice and none outside the input union. */
static int check_exact_cover(const RECTANGLE_16* in, UINT32 inCount, const RECTANGLE_16* out,
                             UINT32 outCount)
{
	static unsigned char want[GRID][GRID];
	cover_clear();
	cover_add(in, inCount);
	memcpy(want, cover, sizeof(want));
	cover_clear();
	cover_add(out, outCount);
	for (UINT32 y = 0; y < GRID; y++)
		for (UINT32 x = 0; x < GRID; x++)
		{
			if ((want[y][x] > 0) != (cover[y][x] > 0))
				return 0;
			if (cover[y][x] > 1)
				return 0;
			if ((cover[y][x] > 0) && (want[y][x] == 0))
				return 0;
		}
	return 1;
}

static int test_horizontal(void)
{
	const RECTANGLE_16 in[] = { R(0, 0, 10, 5), R(10, 0, 25, 5), R(25, 0, 30, 5) };
	RECTANGLE_16 out[4];
	UINT32 n = xf_dirty_merge(in, 3, out, 4);
	CHECK(n == 1);
	CHECK(out[0].left == 0 && out[0].top == 0 && out[0].right == 30 && out[0].bottom == 5);
	CHECK(check_exact_cover(in, 3, out, n));

	/* Same, out of order */
	const RECTANGLE_16 shuffled[] = { R(25, 0, 30, 5), R(0, 0, 10, 5), R(10, 0, 25, 5) };
	n = xf_dirty_merge(shuffled, 3, out, 4);
	CHECK(n == 1);
	CHECK(out[0].left == 0 && out[0].right == 30 && out[0].bottom == 5);
	CHECK(check_exact_cover(shuffled, 3, out, n));
	return 0;
}

static int test_vertical_multiline(void)
{
	/* 4 rows of the same columns, handed in a scrambled order. */
	const RECTANGLE_16 in[] = { R(5, 20, 40, 30), R(5, 0, 40, 10), R(5, 30, 40, 45),
		                        R(5, 10, 40, 20) };
	RECTANGLE_16 out[4];
	UINT32 n = xf_dirty_merge(in, 4, out, 4);
	CHECK(n == 1);
	CHECK(out[0].left == 5 && out[0].top == 0 && out[0].right == 40 && out[0].bottom == 45);
	CHECK(check_exact_cover(in, 4, out, n));

	/* Vertical merge of just two, adjacent upwards */
	const RECTANGLE_16 up[] = { R(1, 10, 3, 20), R(1, 0, 3, 10) };
	n = xf_dirty_merge(up, 2, out, 4);
	CHECK(n == 1);
	CHECK(out[0].top == 0 && out[0].bottom == 20 && out[0].left == 1 && out[0].right == 3);
	return 0;
}

static int test_sparse_no_merge(void)
{
	const RECTANGLE_16 in[] = { R(0, 0, 5, 5), R(20, 20, 25, 25), R(0, 30, 5, 35) };
	RECTANGLE_16 out[3] = { R(99, 99, 99, 99), R(99, 99, 99, 99), R(99, 99, 99, 99) };
	CHECK(xf_dirty_merge(in, 3, out, 3) == 0);
	/* dst must be untouched on 0 */
	CHECK(out[0].left == 99 && out[1].left == 99 && out[2].left == 99);

	/* Only touching at a corner is NOT adjacent */
	const RECTANGLE_16 corner[] = { R(0, 0, 5, 5), R(5, 5, 10, 10) };
	CHECK(xf_dirty_merge(corner, 2, out, 3) == 0);
	/* Diagonal */
	const RECTANGLE_16 diag[] = { R(0, 0, 5, 5), R(5, 0, 10, 5), R(5, 5, 10, 10) };
	CHECK(xf_dirty_merge(diag, 3, out, 3) > 0); /* first two merge */
	/* Gap of one pixel: no merge */
	const RECTANGLE_16 gap[] = { R(0, 0, 5, 5), R(7, 0, 12, 5) };
	CHECK(xf_dirty_merge(gap, 2, out, 3) == 0);
	const RECTANGLE_16 vgap[] = { R(0, 0, 5, 5), R(0, 7, 5, 12) };
	CHECK(xf_dirty_merge(vgap, 2, out, 3) == 0);
	/* Same columns, adjacent vertically, but overlap -> no merge */
	const RECTANGLE_16 overlap[] = { R(0, 0, 5, 8), R(0, 4, 5, 12) };
	CHECK(xf_dirty_merge(overlap, 2, out, 3) == 0);
	/* Partially overlapping columns -> cannot merge */
	const RECTANGLE_16 partial[] = { R(0, 0, 10, 5), R(0, 5, 8, 10) };
	CHECK(xf_dirty_merge(partial, 2, out, 3) == 0);
	return 0;
}

static int test_boundaries_and_errors(void)
{
	RECTANGLE_16 out[8];

	/* count 0 / 1: nothing to merge */
	RECTANGLE_16 one[] = { R(0, 0, 5, 5) };
	CHECK(xf_dirty_merge(one, 0, out, 8) == 0);
	CHECK(xf_dirty_merge(one, 1, out, 8) == 0);
	/* NULL pointers */
	CHECK(xf_dirty_merge(NULL, 1, out, 8) == 0);
	CHECK(xf_dirty_merge(one, 1, NULL, 8) == 0);
	/* Zero capacity */
	const RECTANGLE_16 pairo[] = { R(0, 0, 5, 5), R(5, 0, 10, 5) };
	CHECK(xf_dirty_merge(pairo, 2, out, 0) == 0);
	/* Capacity smaller than merged count: 3 disjoint rects fit only in 2 slots */
	const RECTANGLE_16 three[] = { R(0, 0, 5, 5), R(20, 0, 25, 5), R(40, 0, 45, 5) };
	CHECK(xf_dirty_merge(three, 3, out, 2) == 0);
	/* Capacity counts only merged output: 3 rects merge to 1, capacity 1 is fine */
	RECTANGLE_16 cap1[2] = { R(99, 99, 99, 99), R(99, 99, 99, 99) };
	CHECK(xf_dirty_merge(pairo, 2, cap1, 1) == 2 - 1);
	CHECK(cap1[0].left == 0 && cap1[0].right == 10);
	CHECK(cap1[1].left == 99); /* canary untouched */

	/* Over limit */
	RECTANGLE_16 many[XF_DIRTY_LIMIT + 1];
	for (UINT32 i = 0; i < XF_DIRTY_LIMIT + 1; i++)
		many[i] = R(0, 0, 1, 1);
	RECTANGLE_16 bigOut[XF_DIRTY_LIMIT + 1];
	CHECK(xf_dirty_merge(many, XF_DIRTY_LIMIT + 1, bigOut, XF_DIRTY_LIMIT + 1) == 0);
	/* Exactly at limit is accepted and dedupes to 1 */
	CHECK(xf_dirty_merge(many, XF_DIRTY_LIMIT, bigOut, XF_DIRTY_LIMIT) == 1);
	CHECK(bigOut[0].left == 0 && bigOut[0].top == 0 && bigOut[0].right == 1 &&
	      bigOut[0].bottom == 1);

	/* Degenerate rectangles reject the whole batch */
	const RECTANGLE_16 zeroW[] = { R(5, 0, 5, 5), R(0, 0, 5, 5) };
	CHECK(xf_dirty_merge(zeroW, 2, out, 8) == 0);
	const RECTANGLE_16 invW[] = { R(10, 0, 5, 5) };
	CHECK(xf_dirty_merge(invW, 1, out, 8) == 0);
	const RECTANGLE_16 zeroH[] = { R(0, 5, 5, 5) };
	CHECK(xf_dirty_merge(zeroH, 1, out, 8) == 0);
	const RECTANGLE_16 invH[] = { R(0, 10, 5, 5) };
	CHECK(xf_dirty_merge(invH, 1, out, 8) == 0);

	/* Extreme coordinates: merge stays within UINT16, no overflow */
	const RECTANGLE_16 huge[] = { R(65530, 65530, 65535, 65535), R(65530, 65520, 65535, 65530) };
	RECTANGLE_16 hout[2];
	CHECK(xf_dirty_merge(huge, 2, hout, 2) == 1);
	CHECK(hout[0].left == 65530 && hout[0].right == 65535 && hout[0].top == 65520 &&
	      hout[0].bottom == 65535);
	return 0;
}

static int test_dedupe_and_immutability(void)
{
	const RECTANGLE_16 in[] = { R(0, 0, 5, 5), R(0, 0, 5, 5), R(5, 0, 10, 5) };
	RECTANGLE_16 copy[3];
	memcpy(copy, in, sizeof(in));
	RECTANGLE_16 out[3];
	UINT32 n = xf_dirty_merge(in, 3, out, 3);
	CHECK(n == 1);
	CHECK(out[0].left == 0 && out[0].right == 10 && out[0].top == 0 && out[0].bottom == 5);
	CHECK(memcmp(copy, in, sizeof(in)) == 0); /* input read-only */

	/* Duplicates only: still counts as a merge (returns deduped count) */
	const RECTANGLE_16 onlyDup[] = { R(3, 4, 8, 9), R(3, 4, 8, 9) };
	CHECK(xf_dirty_merge(onlyDup, 2, out, 2) == 1);
	CHECK(out[0].left == 3 && out[0].top == 4 && out[0].right == 8 && out[0].bottom == 9);

	/* Output buffer independent of input */
	RECTANGLE_16 srcBuf[2] = { R(0, 0, 5, 5), R(5, 0, 10, 5) };
	RECTANGLE_16 dstBuf[2];
	CHECK(xf_dirty_merge(srcBuf, 2, dstBuf, 2) == 1);
	CHECK(srcBuf[0].right == 5 && srcBuf[1].left == 5); /* src unchanged */
	CHECK(dstBuf[0].right == 10);
	return 0;
}

static int test_coverage(void)
{
	/* Mixed: horizontal strip, vertical stack, sparse rect, duplicate. */
	const RECTANGLE_16 in[] = { R(0, 0, 8, 4),  R(8, 0, 16, 4), R(0, 4, 16, 8),
		                        R(0, 8, 16, 12), R(30, 30, 40, 40), R(30, 30, 40, 40) };
	RECTANGLE_16 out[XF_DIRTY_LIMIT];
	UINT32 n = xf_dirty_merge(in, 6, out, XF_DIRTY_LIMIT);
	CHECK(n > 0);
	CHECK(n < 6);
	CHECK(check_exact_cover(in, 6, out, n));
	/* Verify merged output area equals input union area */
	UINT32 inArea = 0, outArea = 0;
	cover_clear();
	for (UINT32 i = 0; i < 6; i++)
		cover_add(&in[i], 1);
	for (UINT32 y = 0; y < GRID; y++)
		for (UINT32 x = 0; x < GRID; x++)
			if (cover[y][x])
				inArea++;
	for (UINT32 i = 0; i < n; i++)
		outArea += (UINT32)(out[i].right - out[i].left) * (UINT32)(out[i].bottom - out[i].top);
	CHECK(inArea == outArea);
	/* Two rectangles remain: the 16x12 block and the 10x10 block */
	CHECK(n == 2);
	BOOL foundBig = FALSE, foundSmall = FALSE;
	for (UINT32 i = 0; i < n; i++)
	{
		if (out[i].left == 0 && out[i].top == 0 && out[i].right == 16 && out[i].bottom == 12)
			foundBig = TRUE;
		if (out[i].left == 30 && out[i].top == 30 && out[i].right == 40 && out[i].bottom == 40)
			foundSmall = TRUE;
	}
	CHECK(foundBig && foundSmall);
	return 0;
}

static int test_out_of_bounds(void)
{
	/* Guard slots around dst must never be written by the merge. */
	RECTANGLE_16 guard[XF_DIRTY_LIMIT + 2];
	for (UINT32 i = 0; i < XF_DIRTY_LIMIT + 2; i++)
		guard[i] = R(1, 1, 2, 2);
	RECTANGLE_16 in[] = { R(0, 0, 5, 5), R(5, 0, 10, 5), R(10, 0, 15, 5) };
	UINT32 n = xf_dirty_merge(in, 3, &guard[1], 3);
	CHECK(n == 1);
	CHECK(guard[0].left == 1 && guard[0].right == 2);
	CHECK(guard[2].left == 1 && guard[2].right == 2);
	/* Capacity exactly equals output size must not write past it. */
	RECTANGLE_16 tiny[1] = { R(0, 0, 0, 0) };
	CHECK(xf_dirty_merge(in, 3, tiny, 1) == 1);
	CHECK(tiny[0].left == 0 && tiny[0].right == 15);
	return 0;
}

int main(void)
{
	int rc = 0;
	if ((rc = test_horizontal()) != 0)
		return rc;
	if ((rc = test_vertical_multiline()) != 0)
		return rc;
	if ((rc = test_sparse_no_merge()) != 0)
		return rc;
	if ((rc = test_boundaries_and_errors()) != 0)
		return rc;
	if ((rc = test_dedupe_and_immutability()) != 0)
		return rc;
	if ((rc = test_coverage()) != 0)
		return rc;
	if ((rc = test_out_of_bounds()) != 0)
		return rc;
	printf("xf_dirty_merge: all offline tests passed\n");
	return 0;
}
