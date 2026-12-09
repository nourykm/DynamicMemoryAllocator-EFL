#include "../src/libmymalloc.h"
#include <stddef.h>

/*
The same as libmymalloc, except
1. One free list only
2. No coalescing
*/

// Head of the free list
static free_block* simple_list = NULL;
// Header of the linked list of regions
static region* simple_reg_start = NULL;
static pthread_mutex_t simple_lock = PTHREAD_MUTEX_INITIALIZER;

// The same four counters as libmymalloc
size_t s_total_given_bytes = 0;  // For calculating fragmentation
size_t s_total_asked_bytes = 0;  // For calculating fragmentation
size_t s_live_bytes = 0; // Bytes in allocated blocks right now
size_t s_total_mapped = 0; // Bytes taken from mmap

// borrowed from free.c
static size_t bm_block_size(uint64_t tag) {
  return (size_t)(tag & BLOCK_SIZE_MASK);
}
// For external frag.
size_t s_total_free = 0;
size_t s_free_blocks = 0;
size_t s_largest_free = 0;
size_t s_regions = 0;


// Same as insert_free_block, but there is only one list
static void simple_insert_free_block(free_block* block) {
    // We insert at head
    block->next = simple_list;
    block->prev = NULL;
    if (block->next != NULL) block->next->prev = block;
    simple_list = block;
}

// From myfree.c
static void simple_remove_from_free_list(free_block* block) {
    if (block->prev != NULL)
        block->prev->next = block->next;
    else
        simple_list = block->next;
    if (block->next != NULL) block->next->prev = block->prev;
}

// From mymalloc.c
static int simple_new_region(void) {
    char* hp = mmap(NULL, REG_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (hp == MAP_FAILED) {
        return -1;
    }
    s_total_mapped += REG_SIZE;
    // [region header | prologue | free block | epilogue]
    // Write region header:
    region* reg = (region*)hp;
    reg->len = REG_SIZE;
    reg->bytes_used = 0;
    // add it to the linked list of regions
    reg->next = simple_reg_start;
    simple_reg_start = reg;

    // Write the prologue:
    // Block of size 16, allocated true (16 bytes total)
    // 16 bytes: [header | footer]
    uint64_t* prologue_start = ((uint64_t*)((char*)reg + REG_HEADER_SIZE));
    *prologue_start = (PROL_SIZE) | 1u;
    *FOOTER_OF(prologue_start, PROL_SIZE) = (PROL_SIZE) | 1u;

    // Write the epilogue:
    // Only has a header as there is no block after it
    // size must be 0 to indicate end of region
    uint64_t* epilogue_start = ((uint64_t*)((char*)reg + REG_SIZE - EPIL_SIZE));
    *epilogue_start = 0u | 1u;

    // Write the free block:
    // This pointer is pointing to the payload
    free_block* free_blk = (free_block*)((char*)prologue_start + PROL_SIZE + HEADER_SIZE);
    // set its header and footer
    size_t blk_size = (REG_SIZE - REG_OVERHEAD);
    *HEADER_OF(free_blk) = blk_size & BLOCK_SIZE_MASK;  // Size and allocated set to 0
    *FOOTER_OF(HEADER_OF(free_blk), blk_size) = (blk_size)&BLOCK_SIZE_MASK;
    // Insert into freelist
    simple_insert_free_block(free_blk);
    return 0;
}

// Same as pop_from_list in mymalloc.c, but walks the one list
static free_block* simple_pop_from_list(size_t asize) {
    // Go through each free block and find the size and see if it fits
    for (free_block* it = simple_list; it != NULL; it = it->next) {
        size_t bsize = bm_block_size(*HEADER_OF(it));
        if (bsize < asize) 
            continue;
        simple_remove_from_free_list(it);
        // If we can split the block (to prevent internal frag. then do it)
        if (bsize - asize >= MIN_SIZE) {
            // The extra block starts 16 bytes after the footer and header
            free_block* extra = (free_block*)((char*)FOOTER_OF(HEADER_OF(it), asize) + FOOTER_SIZE + HEADER_SIZE);
            // Edit the extra block's header and footer accordingly
            *HEADER_OF(extra) = (bsize - asize) & BLOCK_SIZE_MASK;  // Size and allocated set to 0
            *FOOTER_OF(HEADER_OF(extra), bsize-asize) = (bsize-asize) & BLOCK_SIZE_MASK;
            // Insert it in the free list
            simple_insert_free_block(extra);
        } 
        else {
            // leftover too small to split: hand out the whole block
            asize = bsize;
        }
        // Edit header and footer
        uint64_t to_put = asize | 1u;
        *HEADER_OF(it) = to_put;
        *FOOTER_OF(HEADER_OF(it), asize) = to_put;
        s_total_given_bytes += asize;
        s_live_bytes += asize;
        return it;
    }
    // No block fits: mmap a new region
    if (simple_new_region() != -1) {
        // Retry the popping now that we have more regions
        return simple_pop_from_list(asize);
    }
    // No more possible space in the heap, ie mmap failed
    return NULL;
}

// Same as adjust_size in mymalloc.c
static size_t simple_adjust_size(size_t size) {
    // Check if it will overflow our asize calculation
    // And check if over the maximum allowed size
    if (size > MAX_REQ_SIZE - HEADER_SIZE - FOOTER_SIZE) {
        return (size_t)-1;
    }
    size_t asize = size + HEADER_SIZE + FOOTER_SIZE;

    // round to nearest multiple of 16: malloc is 16-byte aligned
    // Adding 15 byes and clearing the remainder
    return ((asize + 15) >> 4u) << 4u;
}

// Same as malloc in mymalloc.c
void* malloc(size_t size) {
    if (size == 0) return NULL;

    // Size needs enough space for header and footer
    size_t asize = simple_adjust_size(size);
    if (asize == (size_t)-1) {
        // Requested size is too large
        errno = ENOMEM;
        return NULL;
    }
    pthread_mutex_lock(&simple_lock);
    // Pop a block
    free_block* blk = simple_pop_from_list(asize);
    if (!blk) {
        // Cannot map more regions, heap is at maximum size
        errno = ENOMEM;
        pthread_mutex_unlock(&simple_lock);
        return NULL;
    }
    s_total_asked_bytes += size;
    pthread_mutex_unlock(&simple_lock);
    return blk;
}

// Like free in myfree.c, but with NO coalescing:
// mark the block free and put it back on the list
void free(void* ptr) {
    if (ptr == NULL) return;

    pthread_mutex_lock(&simple_lock);
    // The allocation's header is immediately before the returned pointer.
    uint64_t* header = HEADER_OF(ptr);
    uint64_t tag = *header;

    // Ignore a block already marked free.
    if ((tag & 1u) == 0) {
        pthread_mutex_unlock(&simple_lock);
        return;
    }

    size_t size = bm_block_size(tag);
    s_live_bytes -= size;

    // Clear the allocated bit in both boundary tags.
    *header = size;
    *FOOTER_OF(header, size) = size;

    simple_insert_free_block((free_block*)ptr);
    pthread_mutex_unlock(&simple_lock);
}

// Same as calloc in mymalloc.c
void *calloc(size_t n, size_t size) {
  // n * size can overflow: check before multiplying
  if (size != 0 && n > SIZE_MAX/size) {
    errno = ENOMEM;
    return NULL;
  }
  size_t total = n*size;

  void *ptr = malloc(total); // NULL for 0 bytes, ENOMEM if too large
  if (ptr != NULL)
    memset(ptr, 0, total); // zeroed out
  return ptr;
}

// Same as realloc in mymalloc.c
void *realloc(void *src, size_t size) {
  if (src == NULL)
    return malloc(size); // realloc(NULL, n) acts like malloc(n)

  if (size == 0) {
    free(src); // matches malloc(0) == NULL
    return NULL;
  }

  // How much the old block can hold
  size_t old_payload = bm_block_size(*HEADER_OF(src)) - HEADER_SIZE - FOOTER_SIZE;

  if (size <= old_payload)
    return src; // it already fits: keep it

  void *dst = malloc(size);
  if (dst == NULL)
    return NULL; // on failure the old block stays valid

  memcpy(dst, src, old_payload); // copy everything the old block held
  free(src);
  return dst;
}

// Fill in the numbers for the benchmark table
void get_stats() {
    pthread_mutex_lock(&simple_lock);
    s_total_free = 0;
    s_free_blocks = 0;
    s_largest_free = 0;
    s_regions = 0;
    // Walk the free list for total free and largest free block: For calculating external frag.
    for (free_block* b = simple_list; b != NULL; b = b->next) {
        size_t s = bm_block_size(*HEADER_OF(b));
        s_total_free += s;
        s_free_blocks++;
        if (s > s_largest_free) s_largest_free = s;
    }
    // Count regions
    for (region* r = simple_reg_start; r != NULL; r = r->next) s_regions++;
    pthread_mutex_unlock(&simple_lock);
}

// Prints the fragmentation and utilization at the end
__attribute__((destructor)) static void print_stats_at_exit(void) {
    // If we didn't include it when making
    if (getenv("MALLOC_STATS") == NULL)
        return;
    // Fill in counters
    get_stats();

    double internal_frag = s_total_given_bytes ? (double)(s_total_given_bytes - s_total_asked_bytes) / s_total_given_bytes * 100: 0.0;
    double mem_util = s_total_mapped ? (double)s_live_bytes / s_total_mapped * 100 : 0.0;
    double external_frag = s_total_free ? (1.0 - (double)s_largest_free / s_total_free) * 100 : 0.0;

    char buf[512];
    // What we want to print: All the stats
    int n = snprintf(buf, sizeof(buf),
    "****INTERNAL FRAGMENTATION = %.1f%%\n"
    "****EXTERNAL FRAGMENTATION = %.1f%%\n"
    "****MEMORY UTILIZATION = %.1f%%\n"
    "(simple benchmark: mapped=%zu live=%zu free=%zu largest_free=%zu "
    "blocks=%zu regions=%zu given=%zu asked=%zu)\n",
    internal_frag, external_frag, mem_util, s_total_mapped, s_live_bytes, s_total_free, s_largest_free,
    s_free_blocks, s_regions, s_total_given_bytes, s_total_asked_bytes);
    // if too large, just remove some of the counter outputs
    if (n > (int)sizeof(buf) - 1)
        n = sizeof(buf) - 1;
    // printf can call malloc
    // write to stderr to treat it as a non-program output
    write(2, buf, n);
}