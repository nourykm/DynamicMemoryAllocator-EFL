#include "libmymalloc.h"

// Global free-list heads.
free_block *free_lists[SIZE_CATEGORIES] = {NULL};
pthread_mutex_t allocator_lock = PTHREAD_MUTEX_INITIALIZER;

// A free block needs room for its two links as well as the boundary tags.
#define MIN_FREE_BLOCK_SIZE (HEADER_SIZE + sizeof(free_block) + FOOTER_SIZE)
#define BLOCK_ALIGNMENT 16u

static int valid_block_size(size_t size)
{
    return size >= MIN_FREE_BLOCK_SIZE && size % BLOCK_ALIGNMENT == 0;
}

// Remove the allocation flag from the size tag when using for calculation.
size_t block_size(uint64_t tag)
{
    return (size_t)(tag & BLOCK_SIZE_MASK);
}

// Choose a bucket from the total block size. Subtract the header and footer
// here so malloc and free can both pass the size encoded in a boundary tag.
size_t size_category(size_t size)
{
    // Return 0 if the size is less than the amount requested for metadata
    if (size < HEADER_SIZE + FOOTER_SIZE)
        return 0;

    // Size of the paylod is the requested size minus the metadata
    size_t payload = size - HEADER_SIZE - FOOTER_SIZE;

    // Case statements for a return to know which size is allocated
    if (payload <= 32)
        return 0;
    if (payload <= 64)
        return 1;
    if (payload <= 128)
        return 2;
    if (payload <= 256)
        return 3;
    if (payload <= 512)
        return 4;
    if (payload <= 1024)
        return 5;
    if (payload <= 2048)
        return 6;
    if (payload <= 4096)
        return 7;
    return 8;
}

// Unlinks a block before it is merged with a neighbor, since it cant stay in its own ist depending on size
void remove_from_free_list(free_block *block)
{
    // Block points to the free link stod in the payload
    uint64_t *header = (uint64_t *)((char *)block - HEADER_SIZE);
    size_t category = size_category(block_size(*header));

    // Unlink this node and update the head if needed.
    if (block->prev != NULL)
        block->prev->next = block->next;
    else
        free_lists[category] = block->next;

    if (block->next != NULL)
        block->next->prev = block->prev;
}

void insert_free_block(free_block *block)
{
    uint64_t *header =
        (uint64_t *)((char *)block - HEADER_SIZE);
    size_t category =
        size_category(block_size(*header));

    // Insert at the head of its size-class list.
    block->next = free_lists[category];
    block->prev = NULL;

    if (block->next != NULL)
        block->next->prev = block;
    free_lists[category] = block;
}

void free(void *ptr)
{
    if (ptr == NULL)
        return;

    pthread_mutex_lock(&allocator_lock);

    // The allocation's header is immediately before the returned pointer.
    uint64_t *header = (uint64_t *)((char *)ptr - HEADER_SIZE);
    uint64_t tag = *header;

    // Ignore a block already marked free.
    if ((tag & 1u) == 0) {
        pthread_mutex_unlock(&allocator_lock);
        return;
    }

    size_t size = block_size(tag);
    if (!valid_block_size(size)) {
        pthread_mutex_unlock(&allocator_lock);
        return;
    }

    uint64_t *footer = (uint64_t *)((char *)header + size - FOOTER_SIZE);
    if (*footer != tag) {
        pthread_mutex_unlock(&allocator_lock);
        return;
    }
    // Added for checks
    live_bytes -= size;

    // Clear the allocated bit in both boundary tags.
    *header = size;
    *footer = size;

    // The prologue footer is the first block's previous tag. It is allocated,
    // so the first block does not merge beyond the region. malloc must create
    // this prologue inside every mapping.
    uint64_t *previous_footer =
        (uint64_t *)((char *)header - FOOTER_SIZE);
    uint64_t previous_footer_tag = *previous_footer;
    size_t previous_size = block_size(previous_footer_tag);

    if ((previous_footer_tag & 1u) == 0 &&
        valid_block_size(previous_size)) {
        uint64_t *previous_header =
            (uint64_t *)((char *)header - previous_size);

        // Check both tags before trusting the neighbor or changing its list.
        uint64_t *previous_block_footer =
            (uint64_t *)((char *)header - FOOTER_SIZE);
        if (*previous_header == previous_size &&
            *previous_block_footer == previous_size) {
            free_block *previous =
                (free_block *)((char *)previous_header + HEADER_SIZE);

            remove_from_free_list(previous);
            size += previous_size;
            header = previous_header;
            *header = size;
            *(uint64_t *)((char *)header + size - FOOTER_SIZE) = size;
        }
    }

    // At a region's end, the epilogue header is the next tag. Its allocated
    // bit prevents merging past the mapping. malloc must keep it in bounds.
    uint64_t *next_header =
        (uint64_t *)((char *)header + size);

    uint64_t next_tag = *next_header;
    if ((next_tag & 1u) == 0) {
        size_t next_size = block_size(next_tag);
        if (valid_block_size(next_size)) {
            uint64_t *next_footer =
                (uint64_t *)((char *)next_header + next_size - FOOTER_SIZE);
            if (*next_footer == next_size) {
                free_block *next =
                    (free_block *)((char *)next_header + HEADER_SIZE);

                remove_from_free_list(next);
                size += next_size;
                *header = size;
                *(uint64_t *)((char *)header + size - FOOTER_SIZE) = size;
            }
        }
    }

    // Add the merged block to the list matching its new size.
    insert_free_block((free_block *)((char *)header + HEADER_SIZE));
    pthread_mutex_unlock(&allocator_lock);
}
