#include "libmymalloc.h"

// Header of the linked list of regions
region *reg_start = NULL;

size_t total_given_bytes = 0;  // Adds on every malloc
size_t total_asked_bytes = 0; // Adds on every valid requested size
size_t live_bytes = 0; // Adds on every malloc, subtracts on every free
size_t total_mapped = 0; // Adds the region size every time we make a new region using mmap

// For external frag.
size_t total_free = 0;
size_t free_blocks = 0;
size_t largest_free = 0;
size_t num_regions = 0;
// Structure for a basic free block

/*
malloc:
1. Check the size
2. Check free list:
    - If there is an empty space:
    1. Remove from the free list (first fit-> pop())
    2. mark the space as not free in footer and header
    3. replace size in header
    4. Return the pointer starting at the data
      - If none: Take from a larger list
        - If there is none in larger list: MAKE NEW REGION helper (mmap)
3. Return pointer


make_new_region(size_t req):
This is called when there is no more space at all (ie all lists of larger size
is full).
1. mmap a new region
2. zero it out: mmap zeroes it out anyways
3. split it
4. Return (ie we retry the allocation)


realloc():
"creates a new allocation, copies as much of the old data pointed to by
ptr as will fit to the new allocation, frees the old allocation, and returns a
pointer to the allocated memory.  If ptr is NULL, realloc() is identical to a
call to malloc() for size bytes.  If size is zero and ptr is not NULL, a new,
minimum sized object is allocated and the original object is freed." from man realloc


*/

// This is if we run out free blocks completely
static int new_region(){
  // Each request maps one standard-sized region.
  char* hp = mmap(NULL, REG_SIZE, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (hp == MAP_FAILED) {
    return -1;
  }
  total_mapped += REG_SIZE;
  // Lay out [region metadata | allocated prologue | initial free block |
  // allocated epilogue]. free() uses allocated boundary tags to stop
  // coalescing at the beginning and end of this mapping.
  // Write region header:
  region* reg = (region*)hp;
  reg->len = REG_SIZE;
  reg->bytes_used = 0;
  // add it to the linked list of regions
  reg->next = reg_start;
  reg_start = reg;

  // Write the prologue:
  // Block of size 16, allocated true (16 bytes total)
  // 16 bytes: [header | footer]
  uint64_t* prologue_start = ((uint64_t*)((char*)reg + REG_HEADER_SIZE));
  *prologue_start = (PROL_SIZE) | 1u;
  *FOOTER_OF(prologue_start, PROL_SIZE) = (PROL_SIZE) | 1u;

  // The epilogue has no footer because it does not describe a real block.
  // Its allocated bit marks the end of the region for free().
  uint64_t* epilogue_start = ((uint64_t*)((char*)reg + REG_SIZE - EPIL_SIZE));
  *epilogue_start = 0u | 1u;

  // The initial free block uses all space between the prologue and epilogue.
  // free_blk points to its payload, where the free-list links are stored.
  free_block* free_blk =
      (free_block*)((char*)prologue_start + PROL_SIZE + HEADER_SIZE);
  // set its header and footer
  size_t blk_size = REG_SIZE - REG_OVERHEAD;
  *HEADER_OF(free_blk) = blk_size & BLOCK_SIZE_MASK;  // Size and allocated set to 0
  *FOOTER_OF(HEADER_OF(free_blk), blk_size) = (blk_size)&BLOCK_SIZE_MASK;
  // Add this region's initial free block so the pending allocation can retry.
  insert_free_block(free_blk);
  return 0;
}

// Removes a free block from list
static free_block *pop_from_list(size_t asize){
  size_t i;
  for (i = size_category(asize); i < SIZE_CATEGORIES; i++) {
    // Go through each free block and find the size and see if it fits
    for (free_block *it = free_lists[i]; it != NULL; it = it->next){
      size_t bsize = block_size(*HEADER_OF(it));
      // If we can split the block (to prevent internal frag. then do it)
      if (bsize < asize)
        continue;
      remove_from_free_list(it);
      if (bsize - asize >= MIN_SIZE) {
        // The extra block starts 16 bytes after the footer and header
        free_block* extra = (free_block*) ((char *)FOOTER_OF(HEADER_OF(it), asize) + FOOTER_SIZE + HEADER_SIZE);
        // Edit the extra block's header and footer accordingly
        *HEADER_OF(extra) = (bsize-asize) & BLOCK_SIZE_MASK; // Size and allocated set to 0
        *FOOTER_OF(HEADER_OF(extra), bsize - asize) = (bsize - asize) & BLOCK_SIZE_MASK;
        // Insert it in the free lists
        insert_free_block(extra);
      }
      else {
        // can't split, just make the size to nearest size class
        asize = bsize;
      }
      // Edit header and footer
      uint64_t to_put = asize | 1u;
      *HEADER_OF(it) = to_put;
      *FOOTER_OF(HEADER_OF(it), asize) = to_put;
      total_given_bytes += asize;
      live_bytes += asize;
      return it;
    }
  }
  // No existing free block fits. Map another standard region, then retry.
  if (new_region() != -1){
    // Retry the popping now that we have more regions
    return pop_from_list(asize);
  }
  // No more possible space in the heap, ie mmap failed
  return NULL;
}

// Add space for the tags, enforce the one-region request limit, and align the
// returned payload to 16 bytes.
#define BLOCK_ALIGNMENT 16u

static size_t adjust_size(size_t size) {
  // Requests larger than this region's usable block are rejected. Also check
  // that adding tags and alignment padding cannot overflow size_t.
  if (size > MAX_REQ_SIZE - HEADER_SIZE - FOOTER_SIZE)
    return (size_t)-1;
  if (size > SIZE_MAX - HEADER_SIZE - FOOTER_SIZE - (BLOCK_ALIGNMENT - 1)) {
    return (size_t) -1;
  }
  size_t asize = size + HEADER_SIZE + FOOTER_SIZE;
  asize = (asize + BLOCK_ALIGNMENT - 1) & ~(size_t)(BLOCK_ALIGNMENT - 1);
  if (asize > MAX_REQ_SIZE)
    return (size_t)-1;
  return asize;
}


// Allocates memory based on size asked, returns the pointer to the payload
void *malloc(size_t size) {
  // Keep the original request for statistics. For malloc(0), reserve one
  // payload byte so callers get a non-NULL pointer they can later free.
  size_t requested_size = size;
  if (size == 0)
    size = 1;

  // Include the tags and round up to the allocator's required alignment.
  size_t asize = adjust_size(size);
  if (asize == (size_t)-1) {
    // Requested size is too large
    errno = ENOMEM;
    return NULL;
  }
  pthread_mutex_lock(&allocator_lock);
  // Pop a block
  free_block* blk = pop_from_list(asize);
  if (!blk) {
    // Cannot map more regions, heap is at maximum size
    errno = ENOMEM;
    pthread_mutex_unlock(&allocator_lock);
    return NULL;
  }
  total_asked_bytes += requested_size;
  pthread_mutex_unlock(&allocator_lock);
  return blk;
}


// Realloc is malloc but with a free before it
void *realloc(void *src, size_t size) {
  if (src == NULL)
    // Treat like a malloc
    return malloc(size);

  if (size == 0) {
    // Treat it like freeing
    free(src);
    return NULL;
  }

  // Size of the payload of the source
  size_t src_blk_size = block_size(*HEADER_OF(src));
  size_t src_payload = src_blk_size - HEADER_SIZE - FOOTER_SIZE;

  // If the size is less than the src payload, then we don't need to move to a different block
  if (size <= src_payload) 
    return src; 

  // Otherwise, malloc and copy from the source
  void* dst = malloc(size);
  if (dst == NULL){
    // We don't delete the src just incase they need it
    // We already set errno in malloc
    return NULL; 
  }
  // Copy data into new pointer
  memcpy(dst, src, src_payload);  
  free(src);
  return dst;
}

// Same as malloc but set the payload data to 0
// Allocate zeroed-out "n" items of size "size"
void* calloc(size_t n, size_t size) {
  // A zero-byte calloc request still gets a usable pointer, matching malloc(0).
  if (n == 0 || size == 0) {
    return malloc(0);
  }
  // Check before multiplying so an overflowing product cannot wrap to a
  // smaller request and accidentally succeed.
  if (n > SIZE_MAX / size) {
    errno = ENOMEM;
    return NULL;
  }
  size_t total = n * size;

  void* ptr = malloc(total);
  if (ptr == NULL){
    // errno already set in malloc
    return NULL;
  }
  // This is the whole point of calloc:
  memset(ptr, 0, total);
  return ptr;
}



// Fill in the numbers for the benchmark table
void get_stats(void) {
  pthread_mutex_lock(&allocator_lock);

  // reset: these are recomputed on every call
  total_free = 0;
  free_blocks = 0;
  largest_free = 0;
  num_regions = 0;

  // Walk every free list
  for (size_t i = 0; i < SIZE_CATEGORIES; i++) {
    for (free_block* b = free_lists[i]; b != NULL; b = b->next) {
      size_t s = block_size(*HEADER_OF(b));
      total_free += s;
      free_blocks++;
      if (s > largest_free) largest_free = s;
    }
  }
  // Count regions
  for (region* r = reg_start; r != NULL; r = r->next) num_regions++;

  pthread_mutex_unlock(&allocator_lock);
}


// Prints the fragmentation and utilization at the end
// taken from benchmark
__attribute__((destructor)) static void print_stats_at_exit(void) {
    // If we didn't include it when making
    if (getenv("MALLOC_STATS") == NULL)
        return;
    // Fill in counters
    get_stats();

    double internal_frag = total_given_bytes ? (double)(total_given_bytes - total_asked_bytes) / total_given_bytes * 100: 0.0;
    double mem_util = total_mapped ? (double)live_bytes / total_mapped * 100 : 0.0;
    double external_frag = total_free ? (1.0 - (double)largest_free / total_free) * 100 : 0.0;

    char buf[512];
    // What we want to print: All the stats
    int n = snprintf(buf, sizeof(buf),
    "****INTERNAL FRAGMENTATION = %.1f%%\n"
    "****EXTERNAL FRAGMENTATION = %.1f%%\n"
    "****MEMORY UTILIZATION = %.1f%%\n"
    "(mymalloc: mapped=%zu live=%zu free=%zu largest_free=%zu "
    "blocks=%zu regions=%zu given=%zu asked=%zu)\n",
    internal_frag, external_frag, mem_util, total_mapped, live_bytes, total_free, largest_free,
    free_blocks, num_regions, total_given_bytes, total_asked_bytes);
    // if too large, just remove some of the counter outputs
    if (n > (int)sizeof(buf) - 1)
        n = sizeof(buf) - 1;
    // printf can call malloc
    // write to stderr to treat it as a non-program output
    write(2, buf, n);
}