import ctypes
import errno
import gc

allocator = ctypes.CDLL(None, use_errno=True)
allocator.malloc.argtypes = [ctypes.c_size_t]
allocator.malloc.restype = ctypes.c_void_p
allocator.calloc.argtypes = [ctypes.c_size_t, ctypes.c_size_t]
allocator.calloc.restype = ctypes.c_void_p
allocator.realloc.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
allocator.realloc.restype = ctypes.c_void_p
allocator.free.argtypes = [ctypes.c_void_p]
allocator.free.restype = None

SIZES = [1, 15, 16, 17, 31, 32, 64, 128, 256, 1024, 4096, 16384]


def test_calloc_realloc():
    count, item_size = 257, 17
    ptr = allocator.calloc(count, item_size)
    if not ptr:
        raise AssertionError("calloc returned NULL for a valid request")
    try:
        if ctypes.string_at(ptr, count * item_size) != bytes(count * item_size):
            raise AssertionError("calloc did not return zeroed memory")
    finally:
        allocator.free(ptr)

    size_max = (1 << (ctypes.sizeof(ctypes.c_size_t) * 8)) - 1
    ctypes.set_errno(0)
    ptr = allocator.calloc(size_max, 2)
    if ptr:
        allocator.free(ptr)
        raise AssertionError("calloc should reject an overflowing request")
    if ctypes.get_errno() != errno.ENOMEM:
        raise AssertionError("overflowing calloc did not set errno to ENOMEM")

    ptr = allocator.malloc(64)
    if not ptr:
        raise AssertionError("malloc failed before realloc test")
    ctypes.memset(ptr, 0x3C, 64)
    grown = allocator.realloc(ptr, 4096)
    if not grown:
        allocator.free(ptr)
        raise AssertionError("realloc failed while growing a valid block")
    ptr = grown
    try:
        if ctypes.string_at(ptr, 64) != bytes([0x3C]) * 64:
            raise AssertionError("realloc growth did not preserve existing data")
        shrunk = allocator.realloc(ptr, 32)
        if not shrunk:
            raise AssertionError("realloc failed while shrinking a valid block")
        ptr = shrunk
        if ctypes.string_at(ptr, 32) != bytes([0x3C]) * 32:
            raise AssertionError("realloc shrink did not preserve existing data")
    finally:
        allocator.free(ptr)

    ptr = allocator.realloc(None, 128)
    if not ptr:
        raise AssertionError("realloc(NULL, size) did not allocate")
    allocator.free(ptr)

    ptr = allocator.malloc(64)
    if not ptr:
        raise AssertionError("malloc failed before realloc-zero test")
    zero_result = allocator.realloc(ptr, 0)
    if zero_result:
        allocator.free(zero_result)
        raise AssertionError("realloc(ptr, 0) should return NULL in this allocator")


def make_block(size, pattern):
    block = bytearray(size)
    block[:] = bytes([pattern]) * size
    return block


def check_block(entry):
    block, size, pattern = entry
    if len(block) != size:
        raise AssertionError(f"Block length changed: expected {size}, got {len(block)}")
    if block.count(pattern) != size:
        raise AssertionError(f"Data corrupted: size={size}, expected byte={pattern}")


def test_allocation_stress():
    for round_num in range(20):
        blocks = []

        for i in range(200):
            size = SIZES[(i * 7 + round_num) % len(SIZES)]
            pattern = i + 1
            blocks.append((make_block(size, pattern), size, pattern))

        for entry in blocks:
            check_block(entry)

        for i in range(0, len(blocks), 2):
            blocks[i] = None

        replacements = []
        for i in range(0, len(blocks), 2):
            size = SIZES[(i * 3 + round_num) % len(SIZES)]
            pattern = i + 1
            replacements.append((make_block(size, pattern), size, pattern))

        for entry in blocks:
            if entry is not None:
                check_block(entry)
        for entry in replacements:
            check_block(entry)

        del entry, blocks, replacements
        gc.collect()

def test_free_reuse():
    import resource

    # Measure this process's current virtual address space on Linux.
    with open("/proc/self/status") as status:
        for line in status:
            if line.startswith("VmSize:"):
                current_bytes = int(line.split()[1]) * 1024
                break
        else:
            raise RuntimeError("Cannot determine process memory size")

    old_soft, old_hard = resource.getrlimit(resource.RLIMIT_AS)
    limit = current_bytes + 64 * 1024 * 1024

    for existing_limit in (old_soft, old_hard):
        if existing_limit != resource.RLIM_INFINITY:
            limit = min(limit, existing_limit)

    resource.setrlimit(resource.RLIMIT_AS, (limit, old_hard))
    try:
        # 512 MiB allocated over time, but only 512 KiB live at once.
        for iteration in range(1024):
            ptr = allocator.malloc(512 * 1024)
            if not ptr:
                raise AssertionError(
                    f"Allocation failed at iteration {iteration}: "
                    "freed memory may not be getting reused"
                )

            ctypes.memset(ptr, 0x5A, 512 * 1024)
            allocator.free(ptr)
    finally:
        resource.setrlimit(resource.RLIMIT_AS, (old_soft, old_hard))

def main():
    test_calloc_realloc()
    print("CALLOC/REALLOC TESTS PASSED")
    test_allocation_stress()
    print("FULL-BLOCK STRESS PASSED")
    test_free_reuse()
    print("FREE REUSE TEST PASSED")

if __name__ == "__main__":
    main()