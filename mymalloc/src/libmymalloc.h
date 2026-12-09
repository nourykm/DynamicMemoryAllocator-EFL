#ifndef LIBMYMALLOC_H
#define LIBMYMALLOC_H

#include <stdlib.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define REG_SIZE (1024u * 1024u) // Make region to add 1MB so we dont mmap often
#define HEADER_SIZE 8u
#define FOOTER_SIZE 8u
#define SIZE_CATEGORIES 9u
#define BLOCK_SIZE_MASK (~(size_t)1)
#define HEADER_OF(b) ((uint64_t*)((char*)(b) - HEADER_SIZE)) // Take payload, get back header
#define FOOTER_OF(hdr, asize) ((uint64_t*)((char*)hdr + asize - FOOTER_SIZE)) // Get back footer
#define MIN_SIZE 32u // Smallest size class 

// Each mmap region uses this layout:
// [region metadata | allocated prologue | free/allocated blocks | allocated epilogue]
// The prologue is a 16-byte block with allocated header and footer tags.
// The epilogue is an allocated 8-byte header tag with value 1. free() relies
// on these tags to stop coalescing at the region boundaries.
typedef struct region {
    struct region *next;
    size_t len;
    // Not used, is there for padding (because free block should be 16 byte aligned like with malloc)
    size_t bytes_used;
} region;

#define REG_HEADER_SIZE (sizeof(region))
#define PROL_SIZE (HEADER_SIZE + FOOTER_SIZE)
#define EPIL_SIZE (HEADER_SIZE)
#define REG_OVERHEAD (REG_HEADER_SIZE + PROL_SIZE + EPIL_SIZE) // Size of a region's meta data
#define MAX_REQ_SIZE (REG_SIZE - REG_OVERHEAD) // Largest block that fits in one region

typedef struct free_block {
    struct free_block *next;
    struct free_block *prev;
} free_block;

// Shared lock protecting allocator metadata and free_lists.
extern pthread_mutex_t allocator_lock;
// Heads of the free-block lists, one head for each size category.
extern free_block *free_lists[SIZE_CATEGORIES];
// Calculating fragmentation and performance:
// utilization/efficiency is live_bytes / total_mapped 
// internal fragmentation is (total_given_bytes-total_asked_bytes / total_given_bytes)

extern size_t total_given_bytes;  
extern size_t total_asked_bytes;
extern size_t live_bytes;
extern size_t total_mapped;
extern size_t total_free;
extern size_t free_blocks;
extern size_t largest_free;
extern size_t num_regions;

// Return the total block size in tag, with the allocated flag removed.
size_t block_size(uint64_t tag);

// Return the free-list category for a block's total size in bytes, including
// its header and footer. Callers must pass total block size, not payload size.
size_t size_category(size_t total_block_size);

// Hold allocator_lock when reading block tags or modifying the free lists.
// block points to the payload where the free-list links are stored.
// Remove block from its size-class list. Returns nothing.
void remove_from_free_list(free_block *block);

// Insert block in the size-class list matching its size. Returns nothing.
void insert_free_block(free_block *block);

// Free the allocation at ptr. Has no return value. free(NULL) does nothing.
void free(void* ptr);

void *malloc(size_t size);

#endif
