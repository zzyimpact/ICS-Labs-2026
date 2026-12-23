/*
 * mm.c - A dynamic storage allocator built on segregated free lists.
 *
 * Name:       <REDACTED>
 * Student ID: <REDACTED>
 *
 * ---------------------------------------------------------------------------
 * Block layout
 * ---------------------------------------------------------------------------
 * Every block starts at an address congruent to 4 (mod 8), so the payload that
 * follows the 4-byte header is always 8-byte aligned.  Block sizes are always
 * multiples of 8, which preserves that congruence for every subsequent block.
 * The heap is page aligned, and mm_init lays out a prefix whose length is
 * congruent to 4 (mod 8) to establish the invariant.
 *
 *   Allocated block of size s (s >= 16, s % 8 == 0):
 *
 *     bp + 0     : header, uint32_t = s | PREV_ALLOC | ALLOC
 *     bp + 4     : payload, s - 4 usable bytes, 8-byte aligned
 *     bp + s     : header of the next block
 *
 *   Free block of size s:
 *
 *     bp + 0     : header, uint32_t = s | PREV_ALLOC        (ALLOC clear)
 *     bp + 4     : next, uint32_t offset of the next block in its free list
 *     bp + 8     : prev, uint32_t offset of the previous block in that list
 *     bp + 12 .. : unused
 *     bp + s - 4 : footer, an exact copy of the header
 *     bp + s     : header of the next block
 *
 * The header packs the block size into bits 31..3 (sizes are multiples of 8)
 * plus two status bits: ALLOC (bit 0) and PREV_ALLOC (bit 1), which records
 * whether the physically preceding block is allocated.  The lab guarantees the
 * heap is smaller than 2^32 bytes, so a block size always fits in those 29
 * bits.  Only *sizes* and *offsets from the heap base* are stored in 32 bits;
 * every address computation uses full 64-bit pointers, so nothing here assumes
 * where the heap happens to be mapped.
 *
 * An allocated block has no footer: its last four bytes belong to the payload.
 * A free block does keep a footer, and that footer is exactly the word its
 * successor reads to locate the predecessor's start.  Backward coalescing only
 * ever reads a footer known to exist, because it is guarded by the successor's
 * PREV_ALLOC bit.  Per-allocation metadata therefore costs four bytes, not
 * eight, which matters a great deal for workloads of small blocks.
 *
 * ---------------------------------------------------------------------------
 * Free list organization
 * ---------------------------------------------------------------------------
 * Free blocks live in NUM_CLASSES doubly linked segregated lists.  The array of
 * list heads is placed at the very beginning of the heap (the programming rules
 * forbid global arrays), right after a 4-byte prologue header:
 *
 *   heap_base + 0      : prologue header (always allocated)
 *   heap_base + 4      : seg_heads[NUM_CLASSES], uint32_t
 *   heap_base + prefix : first real block
 *   ...
 *   heap_end           : epilogue header (always allocated)
 *   heap_end + 4       : one past the last heap byte
 *
 * List links are 32-bit offsets from heap_base rather than pointers, halving
 * the link footprint and making the minimum block size 16 bytes:
 * 4 header + 4 next + 4 prev + 4 footer.  Offset 0 is the null link, which is
 * unambiguous because offset 0 is the prologue and the prologue is never free.
 *
 * Size classes: blocks of size 16..128 get one exact class per 8-byte step, so
 * common small requests never suffer within-class fragmentation.  Larger blocks
 * are grouped one class per power-of-two octave, and the final class is a
 * catch-all so the mapping is total for any size the heap can hold.  Because
 * the classes partition the size space in increasing order, walking them upward
 * from the request's class visits candidate blocks in increasing size order.
 *
 * The prologue and epilogue are permanent sentinels.  The epilogue's PREV_ALLOC
 * bit doubles as a record of whether the last real block is allocated, which is
 * precisely what a freshly extended heap region needs in order to coalesce
 * backwards.  Every block, including the last one, thus always has a readable
 * successor header, and no special case is needed at the top of the heap.
 *
 * ---------------------------------------------------------------------------
 * Allocation policy
 * ---------------------------------------------------------------------------
 * malloc rounds a request up to a block size, then examines that size class with
 * a bounded best-fit scan: it keeps the tightest fit seen and stops early on an
 * exact match.  If the class yields nothing, it advances to the next class,
 * where every block is already large enough.  Failing that, the heap grows.
 * A fit is split only when the remainder can form a legal block (>= MIN_BLOCK);
 * the remainder is published immediately.
 *
 * free marks the block free and immediately coalesces it with any free
 * neighbour, using the PREV_ALLOC bit and the predecessor's footer.  Immediate
 * coalescing keeps external fragmentation low, and O(1) list unlinking keeps it
 * cheap.
 *
 * Heap growth is proportional to the current heap size, clamped to a modest
 * floor and ceiling.  Each mem_sbrk performs a real system call, so extending in
 * tiny increments is slow; extending in huge increments strands unused space at
 * the top of the heap and depresses utilization.  A small fraction of the
 * current heap balances the two, and the ceiling bounds the stranded space.
 *
 * realloc stays in place whenever it can: shrinking splits the tail off, growing
 * absorbs a free successor.  Only otherwise does it allocate, copy and free.
 * calloc checks the multiplication for overflow and zeroes the result.
 *
 * mm_checkheap validates every invariant described above.  It is silent unless
 * it finds a violation, in which case it reports diagnostics and exits.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "mm.h"
#include "memlib.h"

/* Do not change the following: the driver renames the public entry points. */
#ifdef DRIVER
#define malloc  mm_malloc
#define free    mm_free
#define realloc mm_realloc
#define calloc  mm_calloc
#endif

#define ALIGNMENT   8
#define WSIZE       4                 /* header, footer or list link size   */
#define MIN_BLOCK   16                /* header + next + prev + footer      */
#define MAX_REQUEST ((size_t)1 << 28) /* beyond this the heap cannot serve  */

/* Size classes: exact 8-byte steps up to SMALL_MAX, then one per octave. */
#define SMALL_MAX   128
#define NUM_SMALL   ((SMALL_MAX / 8) - 1)  /* classes for 16, 24, ... 128   */
#define NUM_OCTAVES 21                     /* covers block sizes up to 2^28 */
#define NUM_CLASSES (NUM_SMALL + NUM_OCTAVES)

/* Header status bits; the block size occupies bits 31..3. */
#define ALLOC       1u
#define PREV_ALLOC  2u
#define SIZE_MASK   (~(uint32_t)7)

/* Heap growth: chunk = clamp(heapsize / CHUNK_DIV, CHUNK_MIN, CHUNK_MAX). */
#define CHUNK_DIV   48
#define CHUNK_MIN   1024
#define CHUNK_MAX   12288

/* Candidates examined inside the starting size class before advancing to a
 * larger class.  Bounds the search cost while retaining best-fit quality. */
#define SCAN_LIMIT  8

/* Development-only sizing experiment: round request payloads up to a general
 * size-class step above a threshold.  Zero preserves the exact baseline. */
#ifndef ROUND_STEP
#define ROUND_STEP  0
#endif
#ifndef ROUND_MIN
#define ROUND_MIN   129
#endif
#ifndef ROUND_MAX
#define ROUND_MAX   ((size_t)-1)
#endif
#ifndef SMALL_STEP
#define SMALL_STEP  0
#endif
#ifndef SMALL_MIN
#define SMALL_MIN   32
#endif
#ifndef GROWTH_GAP
#define GROWTH_GAP  0
#endif
#ifndef FULL_FALLBACK
#define FULL_FALLBACK 0
#endif
#ifndef LIST_ORDER
#define LIST_ORDER 0
#endif
#ifndef REALLOC_PREV
#define REALLOC_PREV 0
#endif
#ifndef REALLOC_TOP
#define REALLOC_TOP 0
#endif
#ifndef REALLOC_EXACT
#define REALLOC_EXACT 0
#endif
#ifndef SPLIT_DIRECTION
#define SPLIT_DIRECTION 0
#endif

/* ---------------------------------------------------------------------------
 * Global state.  Only scalars and pointers are global; every structure that
 * grows with the workload (list heads and the blocks themselves) lives inside
 * the simulated heap so the driver can account for it.
 * ------------------------------------------------------------------------ */
static char *heap_base;          /* mem_heap_lo(), cached by mm_init          */
static char *heap_first;         /* first real block                          */
static char *heap_end;           /* epilogue header, one past the last block  */
static uint32_t *seg_heads;      /* segregated list heads, stored in the heap */

/* ---------------------------------------------------------------------------
 * Offset <-> pointer conversion.  The heap is guaranteed to be smaller than
 * 2^32 bytes, so an offset from its base always fits in a uint32_t.
 * ------------------------------------------------------------------------ */

/* Byte offset of a block from the heap base. */
static inline uint32_t offset_of(const char *bp)
{
    return (uint32_t)(bp - heap_base);
}

/* Block address for a stored offset. */
static inline char *block_at(uint32_t off)
{
    return heap_base + off;
}

/* ---------------------------------------------------------------------------
 * Block field access.  All pointer arithmetic is confined to these helpers.
 * ------------------------------------------------------------------------ */

/* Raw header word of a block. */
static inline uint32_t block_hdr(const char *bp)
{
    return *(const uint32_t *)bp;
}

/* Overwrite the header word of a block. */
static inline void block_set_hdr(char *bp, uint32_t val)
{
    *(uint32_t *)bp = val;
}

/* Total block size in bytes, including header and (for free blocks) footer. */
static inline size_t block_size(const char *bp)
{
    return (size_t)(block_hdr(bp) & SIZE_MASK);
}

/* Non-zero if the block is allocated. */
static inline int block_alloc(const char *bp)
{
    return (block_hdr(bp) & ALLOC) != 0;
}

/* Non-zero if the physically preceding block is allocated. */
static inline int block_prev_alloc(const char *bp)
{
    return (block_hdr(bp) & PREV_ALLOC) != 0;
}

/* First usable payload byte; always 8-byte aligned. */
static inline char *block_payload(const char *bp)
{
    return (char *)bp + WSIZE;
}

/* Successor's header: a real block, or the epilogue for the last block. */
static inline char *block_next(const char *bp)
{
    return (char *)bp + block_size(bp);
}

/* Start of the predecessor.  Only valid when PREV_ALLOC is clear, because it
 * reads the predecessor's footer, which only free blocks maintain. */
static inline char *block_prev(const char *bp)
{
    uint32_t prev_size = *(const uint32_t *)(bp - WSIZE) & SIZE_MASK;
    return (char *)bp - prev_size;
}

/* Successor link of a free block, stored in the first payload word. */
static inline uint32_t *link_next(char *bp)
{
    return (uint32_t *)(bp + WSIZE);
}

/* Predecessor link of a free block, stored in the second payload word. */
static inline uint32_t *link_prev(char *bp)
{
    return (uint32_t *)(bp + 2 * WSIZE);
}

/* Install a free block's header and its matching footer. */
static inline void set_free_block(char *bp, size_t size, int prev_alloc)
{
    uint32_t val = (uint32_t)size | (prev_alloc ? PREV_ALLOC : 0u);
    block_set_hdr(bp, val);
    *(uint32_t *)(bp + size - WSIZE) = val;
}

/* Record in the successor's header whether bp is allocated.  The successor
 * always exists: for the last real block it is the epilogue, whose PREV_ALLOC
 * bit is how extend_heap learns the state of the old last block. */
static inline void set_next_prev_alloc(char *bp, int alloc)
{
    char *nb = block_next(bp);
    uint32_t h = block_hdr(nb);
    block_set_hdr(nb, alloc ? (h | PREV_ALLOC) : (h & ~PREV_ALLOC));
}

/* ---------------------------------------------------------------------------
 * Size classes
 * ------------------------------------------------------------------------ */

/* Index of the segregated list holding blocks of the given size. */
static inline unsigned class_of(size_t size)
{
    if (size <= SMALL_MAX)
        return (unsigned)(size / 8) - 2;
    /* floor(log2(size - 1)) is constant on (2^k, 2^(k+1)], so the octave
     * classes partition the size space without gaps or overlap. */
    unsigned k = 31u - (unsigned)__builtin_clz((unsigned)(size - 1));
    unsigned idx = NUM_SMALL + (k - 7);
    return idx < NUM_CLASSES ? idx : NUM_CLASSES - 1;
}

/* ---------------------------------------------------------------------------
 * Segregated list maintenance.  Both operations are O(1).
 * ------------------------------------------------------------------------ */

/* Push a free block onto the head of its class list. */
static void list_insert(char *bp)
{
    unsigned c = class_of(block_size(bp));
    uint32_t head = seg_heads[c];
#if LIST_ORDER
    if (LIST_ORDER == 1 || c >= NUM_SMALL) {
        /* Address order keeps neighbours close in the list, which makes
         * subsequent coalescing and tight-fit searches more effective. */
        uint32_t cur = head, prev = 0, me = offset_of(bp);
        while (cur != 0 && cur < me) {
            prev = cur;
            cur = *link_next(block_at(cur));
        }
        *link_next(bp) = cur;
        *link_prev(bp) = prev;
        if (cur != 0) *link_prev(block_at(cur)) = me;
        if (prev != 0) *link_next(block_at(prev)) = me;
        else seg_heads[c] = me;
        return;
    }
#endif
    *link_next(bp) = head;
    *link_prev(bp) = 0;
    if (head != 0)
        *link_prev(block_at(head)) = offset_of(bp);
    seg_heads[c] = offset_of(bp);
}

/* Unlink a free block from its class list.  Must run while the block's header
 * still describes its current size and free state. */
static void list_remove(char *bp)
{
    uint32_t nx = *link_next(bp);
    uint32_t pv = *link_prev(bp);
    if (pv != 0)
        *link_next(block_at(pv)) = nx;
    else
        seg_heads[class_of(block_size(bp))] = nx;
    if (nx != 0)
        *link_prev(block_at(nx)) = pv;
}

/* ---------------------------------------------------------------------------
 * Coalescing, placement and heap growth
 * ------------------------------------------------------------------------ */

/* Merge the free block bp with any free neighbours, publish the result in its
 * size class and return the merged block.  bp's header must already describe it
 * as free, with the correct size and PREV_ALLOC bit. */
static char *coalesce(char *bp)
{
    size_t size = block_size(bp);
    int prev_alloc = block_prev_alloc(bp);
    char *nb = block_next(bp);

    if (nb != heap_end && !block_alloc(nb)) {
        list_remove(nb);
        size += block_size(nb);
    }
    if (!prev_alloc) {
        char *pb = block_prev(bp);
        list_remove(pb);
        prev_alloc = block_prev_alloc(pb);
        size += block_size(pb);
        bp = pb;
    }
    set_free_block(bp, size, prev_alloc);
    set_next_prev_alloc(bp, 0);
    list_insert(bp);
    return bp;
}

/* Carve an allocation of asize bytes out of the free block bp, which must fit.
 * Returns the allocated block; a usable remainder goes back to the lists. */
static char *place(char *bp, size_t asize)
{
    size_t size = block_size(bp);
    uint32_t prev_flag = block_prev_alloc(bp) ? PREV_ALLOC : 0u;
    size_t rem = size - asize;

    list_remove(bp);
    if (rem >= MIN_BLOCK) {
#if SPLIT_DIRECTION
        /* Allocate from the high end, leaving the remainder at the low end. */
        char *ap = bp + rem;
        set_free_block(bp, rem, prev_flag != 0);
        block_set_hdr(ap, (uint32_t)asize | ALLOC);
        set_next_prev_alloc(ap, 1);
        list_insert(bp);
        return ap;
#else
        block_set_hdr(bp, (uint32_t)asize | ALLOC | prev_flag);
        char *rp = bp + asize;
        set_free_block(rp, rem, 1);
        set_next_prev_alloc(rp, 0);
        list_insert(rp);
#endif
    } else {
        /* Remainder too small to be a block: keep it as internal slack. */
        block_set_hdr(bp, (uint32_t)size | ALLOC | prev_flag);
        set_next_prev_alloc(bp, 1);
    }
    return bp;
}

/* Grow the heap by size bytes (a multiple of ALIGNMENT) and coalesce the fresh
 * region with a free predecessor.  Returns the resulting free block, or NULL if
 * the heap cannot grow. */
static char *extend_heap(size_t size)
{
    char *old_brk = (char *)mem_sbrk((int)size);
    if ((long)old_brk == -1)
        return NULL;

    /* The new block starts one word below the old break, absorbing the old
     * epilogue word; that keeps every block header at 4 (mod 8).  The old
     * epilogue's PREV_ALLOC bit says whether the previous last block was
     * allocated, which is exactly what backward coalescing needs. */
    char *bp = old_brk - WSIZE;
    int prev_alloc = (block_hdr(bp) & PREV_ALLOC) != 0;
    heap_end = bp + size;
    block_set_hdr(heap_end, ALLOC);      /* epilogue; the new last block is free */
    set_free_block(bp, size, prev_alloc);
    return coalesce(bp);
}

/* ---------------------------------------------------------------------------
 * Request sizing and search
 * ------------------------------------------------------------------------ */

/* Block size needed for a request, or 0 if the request cannot be served. */
static inline size_t adjust_request(size_t size)
{
    if (size > MAX_REQUEST)
        return 0;
#if ROUND_STEP > 1
    if (size >= ROUND_MIN && size <= ROUND_MAX)
        size = (size + (ROUND_STEP - 1)) & ~(size_t)(ROUND_STEP - 1);
#endif
#if SMALL_STEP > 1
    if (size >= SMALL_MIN && size < ROUND_MIN)
        size = (size + (SMALL_STEP - 1)) & ~(size_t)(SMALL_STEP - 1);
#endif
    size_t asize = (size + WSIZE + (ALIGNMENT - 1)) & ~(size_t)(ALIGNMENT - 1);
    return asize < MIN_BLOCK ? MIN_BLOCK : asize;
}

/* Find a free block of at least asize bytes.  Classes are ordered by size, so
 * the first class with a fit holds the smallest available candidates; within it
 * a bounded scan keeps the tightest fit.  In later classes the class minimum
 * already exceeds asize, so no size test is needed there. */
static char *find_fit(size_t asize)
{
    unsigned start = class_of(asize);
    for (unsigned c = start; c < NUM_CLASSES; c++) {
        uint32_t off = seg_heads[c];
        char *best = NULL;
        size_t best_size = 0;
        unsigned scanned = 0;
        while (off != 0) {
            char *bp = block_at(off);
            size_t sz = block_size(bp);
            if (c != start || sz >= asize) {
                if (best == NULL || sz < best_size) {
                    best = bp;
                    best_size = sz;
                    if (sz == asize)
                        break;
                }
            }
            if (++scanned >= SCAN_LIMIT)
                break;
            off = *link_next(bp);
        }
        if (best != NULL)
            return best;
    }
    return NULL;
}

#if FULL_FALLBACK
/* Last-chance exact search before paying for a system call.  The bounded
 * search may stop before a fitting block deep in the starting class; later
 * classes need no scan because every block there already fits. */
static char *find_fit_complete(size_t asize)
{
    unsigned c = class_of(asize);
    char *best = NULL;
    size_t best_size = 0;
    for (uint32_t off = seg_heads[c]; off != 0; ) {
        char *bp = block_at(off);
        size_t sz = block_size(bp);
        if (sz >= asize && (best == NULL || sz < best_size)) {
            best = bp;
            best_size = sz;
        }
        off = *link_next(bp);
    }
    return best;
}
#endif

/* Bytes to request from mem_sbrk for a allocation of asize bytes. */
static inline size_t growth_size(size_t asize)
{
    size_t chunk = mem_heapsize() / CHUNK_DIV;
    if (chunk < CHUNK_MIN)
        chunk = CHUNK_MIN;
    if (chunk > CHUNK_MAX)
        chunk = CHUNK_MAX;
    chunk = (chunk + (ALIGNMENT - 1)) & ~(size_t)(ALIGNMENT - 1);
    return asize > chunk ? asize : chunk;
}

/* ---------------------------------------------------------------------------
 * Public interface
 * ------------------------------------------------------------------------ */

/*
 * mm_init - Reset the allocator to an empty heap and build the heap prefix
 * (prologue, segregated list heads, epilogue).  Returns 0, or -1 if the initial
 * heap region cannot be obtained.  The driver calls this before every trace, so
 * all global state is reinitialized here.  Calling mem_init is the driver's job.
 */
int mm_init(void)
{
    heap_base = (char *)mem_heap_lo();

    /* The prefix length must be congruent to 4 (mod 8) so the first real block
     * header sits at 4 (mod 8) and its payload is 8-byte aligned. */
    size_t prefix = WSIZE + NUM_CLASSES * WSIZE;
    if ((prefix & (ALIGNMENT - 1)) != WSIZE)
        prefix += WSIZE;

    if ((long)mem_sbrk((int)(prefix + WSIZE)) == -1)
        return -1;

    block_set_hdr(heap_base, ALLOC | PREV_ALLOC);        /* prologue */
    seg_heads = (uint32_t *)(heap_base + WSIZE);
    for (unsigned c = 0; c < NUM_CLASSES; c++)
        seg_heads[c] = 0;

    heap_first = heap_base + prefix;
    heap_end = heap_first;                               /* no real blocks yet */
    block_set_hdr(heap_end, ALLOC | PREV_ALLOC);         /* epilogue */
    return 0;
}

/*
 * malloc - Return an 8-byte aligned payload of at least size bytes, or NULL if
 * the request cannot be satisfied.  A zero-size request yields a minimum block,
 * so the returned pointer is unique and can be freed.
 */
void *malloc(size_t size)
{
    size_t asize = adjust_request(size);
    if (asize == 0)
        return NULL;

    char *bp = find_fit(asize);
#if FULL_FALLBACK
    if (bp == NULL)
        bp = find_fit_complete(asize);
#endif
    if (bp == NULL) {
#if GROWTH_GAP
        /* The last block is also the wilderness.  find_fit failed, but if it
         * is free its bytes already pay part of the growth: extending by the
         * full chunk again would count those bytes twice. */
        if (!block_prev_alloc(heap_end)) {
            char *last = block_prev(heap_end);
            size_t avail = block_size(last);
            if (avail >= asize) {
                bp = last;
            } else {
                size_t target = GROWTH_GAP == 2 ? asize : growth_size(asize);
                bp = extend_heap(target - avail);
                if (bp == NULL)
                    return NULL;
            }
        } else
#endif
        {
            bp = extend_heap(growth_size(asize));
            if (bp == NULL)
                return NULL;
        }
    }
    return block_payload(place(bp, asize));
}

/*
 * free - Release a block returned by malloc/calloc/realloc and coalesce it with
 * its free neighbours.  free(NULL) is a no-op.
 */
void free(void *ptr)
{
    if (ptr == NULL)
        return;
    char *bp = (char *)ptr - WSIZE;
    set_free_block(bp, block_size(bp), block_prev_alloc(bp));
    coalesce(bp);
}

/*
 * realloc - Resize a block, preserving the first min(old payload, size) bytes.
 * A zero size frees the block and returns NULL; a NULL pointer behaves like
 * malloc.  Stays in place when the block can shrink by splitting or grow into a
 * free successor, and only otherwise allocates, copies and frees.  On failure
 * the original block is left untouched.
 */
void *realloc(void *ptr, size_t size)
{
    if (size == 0) {
        free(ptr);
        return NULL;
    }
    if (ptr == NULL)
        return malloc(size);

    char *bp = (char *)ptr - WSIZE;
    size_t oldsize = block_size(bp);
    size_t asize = adjust_request(size);
    if (asize == 0)
        return NULL;
    uint32_t prev_flag = block_prev_alloc(bp) ? PREV_ALLOC : 0u;

    if (asize <= oldsize) {
        /* Shrink in place; hand the tail back if it can form a block. */
        if (oldsize - asize >= MIN_BLOCK) {
            char *rp = bp + asize;
            block_set_hdr(bp, (uint32_t)asize | ALLOC | prev_flag);
            set_free_block(rp, oldsize - asize, 1);
            coalesce(rp);
        }
        return ptr;
    }

    /* Grow in place if the successor is free and the union is big enough. */
    char *nb = block_next(bp);
    if (nb != heap_end && !block_alloc(nb)) {
        size_t combined = oldsize + block_size(nb);
        if (combined >= asize) {
            list_remove(nb);
            size_t rem = combined - asize;
            if (rem >= MIN_BLOCK) {
                block_set_hdr(bp, (uint32_t)asize | ALLOC | prev_flag);
                char *rp = bp + asize;
                set_free_block(rp, rem, 1);
                set_next_prev_alloc(rp, 0);
                list_insert(rp);
            } else {
                block_set_hdr(bp, (uint32_t)combined | ALLOC | prev_flag);
                set_next_prev_alloc(bp, 1);
            }
            return ptr;
        }
    }

#if REALLOC_PREV
    /* A free predecessor can host the resized block.  Absorb a free successor
     * as well when that avoids relocation; only this realloc target moves. */
    if (!block_prev_alloc(bp)) {
        char *pb = block_prev(bp);
        int use_next = nb != heap_end && !block_alloc(nb);
        size_t combined = block_size(pb) + oldsize +
                          (use_next ? block_size(nb) : 0);
        if (combined >= asize) {
            uint32_t new_prev = block_prev_alloc(pb) ? PREV_ALLOC : 0u;
            list_remove(pb);
            if (use_next)
                list_remove(nb);
            memmove(block_payload(pb), ptr, oldsize - WSIZE);
            size_t rem = combined - asize;
            if (rem >= MIN_BLOCK) {
                block_set_hdr(pb, (uint32_t)asize | ALLOC | new_prev);
                char *rp = pb + asize;
                set_free_block(rp, rem, 1);
                set_next_prev_alloc(rp, 0);
                list_insert(rp);
            } else {
                block_set_hdr(pb, (uint32_t)combined | ALLOC | new_prev);
                set_next_prev_alloc(pb, 1);
            }
            return block_payload(pb);
        }
    }
#endif

#if REALLOC_TOP
    /* A last allocated block can grow into a fresh wilderness without moving
     * its payload.  If a free successor reaches the top but is too small, grow
     * only by the remaining deficit; extend_heap coalesces it for us. */
    if (nb == heap_end ||
        (!block_alloc(nb) && block_next(nb) == heap_end)) {
        size_t have = oldsize + (nb == heap_end ? 0 : block_size(nb));
        size_t goal = REALLOC_EXACT ? asize : growth_size(asize);
        if (goal - have < MIN_BLOCK)
            goal = have + MIN_BLOCK;
#ifdef REALLOC_DEBUG
        fprintf(stderr, "RTOP ptr=%p old=%zu next=%p end=%p have=%zu goal=%zu asize=%zu\n", ptr, oldsize, (void*)nb, (void*)heap_end, have, goal, asize);
#endif
        char *fresh = extend_heap(goal - have);
        if (fresh != NULL) {
            size_t combined = oldsize + block_size(fresh);
#ifdef REALLOC_DEBUG
            fprintf(stderr, "  fresh=%p size=%zu combined=%zu\n", (void*)fresh, block_size(fresh), combined);
#endif
            list_remove(fresh);
            size_t rem = combined - asize;
            if (rem >= MIN_BLOCK) {
                block_set_hdr(bp, (uint32_t)asize | ALLOC | prev_flag);
                char *rp = bp + asize;
                set_free_block(rp, rem, 1);
                set_next_prev_alloc(rp, 0);
                list_insert(rp);
            } else {
                block_set_hdr(bp, (uint32_t)combined | ALLOC | prev_flag);
                set_next_prev_alloc(bp, 1);
            }
            return ptr;
        }
    }
#endif

    /* Relocate: allocate, copy the surviving prefix, release the old block. */
    void *np = malloc(size);
    if (np == NULL)
        return NULL;
    size_t oldpayload = oldsize - WSIZE;
    memcpy(np, ptr, oldpayload < size ? oldpayload : size);
    free(ptr);
    return np;
}

/*
 * calloc - Allocate nmemb * size bytes, zeroed.  Returns NULL on multiplication
 * overflow or if the allocation fails.  Not graded on throughput.
 */
void *calloc(size_t nmemb, size_t size)
{
    size_t total = nmemb * size;
    if (nmemb != 0 && total / nmemb != size)
        return NULL;
    void *p = malloc(total);
    if (p != NULL)
        memset(p, 0, total);
    return p;
}

/* ---------------------------------------------------------------------------
 * Heap consistency checker
 * ------------------------------------------------------------------------ */

/* Report a violated invariant and terminate, as the lab requires. */
static void check_fail(int lineno, const char *what, const void *bp)
{
    fprintf(stderr, "mm_checkheap (called from line %d): %s at %p\n",
            lineno, what, bp);
    fprintf(stderr, "  heap [%p, %p], first block %p, epilogue %p\n",
            (void *)heap_base, (void *)mem_heap_hi(), (void *)heap_first,
            (void *)heap_end);
    /* Only read the header when the address is inside the initialized heap:
     * a corrupted link can point anywhere, and the checker must report and
     * exit rather than fault while printing. */
    if (bp != NULL) {
        const char *p = (const char *)bp;
        if (p >= heap_base && p <= heap_end)
            fprintf(stderr,
                    "  header 0x%08x (size %zu, alloc %d, prev_alloc %d)\n",
                    block_hdr(p), block_size(p), block_alloc(p),
                    block_prev_alloc(p));
        else
            fprintf(stderr, "  address lies outside the initialized heap\n");
    }
    exit(1);
}

/* Verify one free-list link target: in range, aligned, free, right class. */
static void check_link(int lineno, uint32_t off, unsigned c, const char *what)
{
    if (off == 0)
        return;
    char *bp = block_at(off);
    if (bp < heap_first || bp >= heap_end)
        check_fail(lineno, what, bp);
    if (((uintptr_t)bp & (ALIGNMENT - 1)) != WSIZE)
        check_fail(lineno, "free list target misaligned", bp);
    if (block_alloc(bp))
        check_fail(lineno, "free list holds an allocated block", bp);
    if (class_of(block_size(bp)) != c)
        check_fail(lineno, "free block in wrong size class", bp);
}

/*
 * mm_checkheap - Validate every invariant of the heap and of the segregated
 * lists.  Silent on success; on the first violation prints diagnostics and
 * exits.  lineno is the call site, forwarded by the driver.
 *
 * Checked: heap boundaries and prefix geometry; prologue and epilogue; block
 * alignment, minimum size and size alignment; header/footer agreement; the
 * PREV_ALLOC chain; absence of adjacent free blocks; every free-list pointer
 * being in range, free, correctly classed and mutually consistent; list
 * linearity (no cycles); and agreement between the free blocks counted by
 * walking the heap and by walking the lists, which rules out both duplicate and
 * missing entries.
 */
void mm_checkheap(int lineno)
{
    /* Heap boundaries and prefix geometry. */
    if (heap_base != (char *)mem_heap_lo())
        check_fail(lineno, "heap base does not match mem_heap_lo", heap_base);
    if (heap_end + WSIZE != (char *)mem_heap_hi() + 1)
        check_fail(lineno, "epilogue is not at the top of the heap", heap_end);
    if (heap_first < heap_base || heap_first > heap_end)
        check_fail(lineno, "first block outside heap", heap_first);
    if (((uintptr_t)heap_first & (ALIGNMENT - 1)) != WSIZE)
        check_fail(lineno, "first block header misaligned", heap_first);
    if ((size_t)(heap_first - heap_base) < WSIZE + NUM_CLASSES * WSIZE)
        check_fail(lineno, "heap prefix too small for list heads", heap_first);
    if (seg_heads != (uint32_t *)(heap_base + WSIZE))
        check_fail(lineno, "list head array misplaced", seg_heads);

    /* Sentinels. */
    if (!block_alloc(heap_base) || !block_prev_alloc(heap_base))
        check_fail(lineno, "bad prologue", heap_base);
    if (!block_alloc(heap_end))
        check_fail(lineno, "epilogue not marked allocated", heap_end);

    /* Walk every block, counting free blocks per class. */
    size_t free_seen[NUM_CLASSES];
    for (unsigned c = 0; c < NUM_CLASSES; c++)
        free_seen[c] = 0;
    size_t total_free = 0;
    int prev_alloc = 1;                    /* the prologue is allocated */
    char *bp = heap_first;
    while (bp != heap_end) {
        if (bp < heap_first || bp > heap_end)
            check_fail(lineno, "block outside heap", bp);
        if (((uintptr_t)bp & (ALIGNMENT - 1)) != WSIZE)
            check_fail(lineno, "block header misaligned", bp);
        size_t size = block_size(bp);
        if (size < MIN_BLOCK || (size & (ALIGNMENT - 1)) != 0)
            check_fail(lineno, "illegal block size", bp);
        if (bp + size > heap_end)
            check_fail(lineno, "block runs past the epilogue", bp);
        if (block_prev_alloc(bp) != prev_alloc)
            check_fail(lineno, "PREV_ALLOC disagrees with predecessor", bp);
        if ((uintptr_t)block_payload(bp) & (ALIGNMENT - 1))
            check_fail(lineno, "payload misaligned", bp);

        if (block_alloc(bp)) {
            prev_alloc = 1;
        } else {
            if (prev_alloc == 0)
                check_fail(lineno, "two adjacent free blocks (uncoalesced)", bp);
            if (*(uint32_t *)(bp + size - WSIZE) != block_hdr(bp))
                check_fail(lineno, "footer does not match header", bp);
            unsigned c = class_of(size);
            check_link(lineno, *link_next(bp), c, "bad next link");
            check_link(lineno, *link_prev(bp), c, "bad prev link");
            free_seen[c]++;
            total_free++;
            prev_alloc = 0;
        }
        bp += size;
    }
    if (bp != heap_end)
        check_fail(lineno, "block walk overran the epilogue", bp);
    if (block_prev_alloc(heap_end) != prev_alloc)
        check_fail(lineno, "epilogue PREV_ALLOC disagrees with last block",
                   heap_end);

    /* Walk every list and cross-check against the heap walk. */
    size_t listed = 0;
    for (unsigned c = 0; c < NUM_CLASSES; c++) {
        uint32_t off = seg_heads[c];
        uint32_t prev = 0;
        size_t count = 0;
        while (off != 0) {
            if (count > total_free)
                check_fail(lineno, "free list cycle detected", block_at(off));
            char *node = block_at(off);
            check_link(lineno, off, c, "bad list entry");
            if (*link_prev(node) != prev)
                check_fail(lineno, "prev link is not the predecessor", node);
            uint32_t nx = *link_next(node);
            if (nx != 0 && *link_prev(block_at(nx)) != off)
                check_fail(lineno, "next link's prev does not point back", node);
            prev = off;
            off = nx;
            count++;
        }
        if (count != free_seen[c])
            check_fail(lineno, "list length differs from heap free count",
                       heap_first);
        listed += count;
    }
    if (listed != total_free)
        check_fail(lineno, "free blocks missing from or duplicated in lists",
                   heap_first);
}
