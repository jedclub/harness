// Compile the kernels once. Define A64_RESEARCH_CHECK to build the separate Linux test driver.
#include <stddef.h>
#include <stdint.h>

#if defined(A64_RESEARCH_CHECK)
#include <bit>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
#if defined(A64_RESEARCH_SVE)
#include <sys/prctl.h>
#endif

extern "C" unsigned choose_value(bool, unsigned, unsigned);
extern "C" unsigned choose_bits(bool, unsigned, unsigned);
extern "C" unsigned first_bit_or_64(uint64_t);
extern "C" bool contains_neon(const uint8_t*, size_t, uint8_t);
#if defined(A64_RESEARCH_SVE)
extern "C" bool contains_sve(const uint8_t*, size_t, uint8_t);
#endif

int main()
{
    constexpr unsigned samples[]{0u, 1u, 0x80000000u, 0xffffffffu};
    for (unsigned a : samples) {
        for (unsigned b : samples) {
            for (unsigned flag = 0; flag < 2; ++flag) {
                const unsigned expected = flag ? a : b;
                if (choose_value(flag, a, b) != expected || choose_bits(flag, a, b) != expected)
                    return 1;
            }
        }
    }

    for (unsigned bit = 0; bit <= 64; ++bit) {
        const uint64_t value = bit == 64 ? 0 : UINT64_MAX << bit;
        if (first_bit_or_64(value) != static_cast<unsigned>(std::countr_zero(value)))
            return 2;
    }

    constexpr size_t max_length = 257;
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= static_cast<long>(max_length))
        return 3;
    const size_t page = static_cast<size_t>(page_size);
    void* mapping = mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED)
        return 4;
    uint8_t* const end = static_cast<uint8_t*>(mapping) + page;
    if (mprotect(end, page, PROT_NONE) != 0)
        return 5;

    constexpr uint8_t fill = 0x21;
    constexpr uint8_t needle = 0xe7;
    std::memset(mapping, fill, page);
    size_t cases = 0;
    for (size_t length = 0; length <= max_length; ++length) {
        uint8_t* const first = end - length;
        for (size_t position = 0; position <= length; ++position) {
            const bool present = position < length;
            if (present)
                first[position] = needle;
            const bool neon = contains_neon(first, length, needle);
#if defined(A64_RESEARCH_SVE)
            if (contains_sve(first, length, needle) != present)
                return 6;
#endif
            if (neon != present)
                return 7;
            if (present)
                first[position] = fill;
            ++cases;
        }
    }
    uint8_t* const block = end - 16;
    constexpr unsigned masks = 1u << 16;
    for (unsigned mask = 0; mask < masks; ++mask) {
        for (unsigned lane = 0; lane < 16; ++lane)
            block[lane] = (mask & (1u << lane)) ? needle : fill;
        if (contains_neon(block, 16, needle) != (mask != 0))
            return 10;
#if defined(A64_RESEARCH_SVE)
        if (contains_sve(block, 16, needle) != (mask != 0))
            return 11;
#endif
    }
    if (munmap(mapping, 2 * page) != 0)
        return 8;

    int vector_bytes = 0;
#if defined(A64_RESEARCH_SVE)
    const int vl = prctl(PR_SVE_GET_VL);
    if (vl < 0)
        return 9;
    vector_bytes = vl & PR_SVE_VL_LEN_MASK;
#endif
    std::printf("selection=32 bit_positions=65 search_cases=%zu masks=%u sve_bytes=%d\n",
                cases, masks, vector_bytes);
    return 0;
}

#else
#include <arm_neon.h>
#if defined(__ARM_FEATURE_SVE)
#include <arm_sve.h>
#endif

extern "C" unsigned choose_value(bool take_a, unsigned a, unsigned b)
{
    return take_a ? a : b;
}

extern "C" unsigned choose_bits(bool take_a, unsigned a, unsigned b)
{
    const unsigned mask = 0u - static_cast<unsigned>(take_a);
    return (a & mask) | (b & ~mask);
}

extern "C" unsigned first_bit_or_64(uint64_t value)
{
    return value == 0 ? 64u : static_cast<unsigned>(__builtin_ctzll(value));
}

extern "C" bool contains_neon(const uint8_t* data, size_t remaining, uint8_t needle)
{
    const uint8x16_t repeated = vdupq_n_u8(needle);
    while (remaining >= 16) {
        const uint8x16_t matches = vceqq_u8(vld1q_u8(data), repeated);
        if (vmaxvq_u8(matches) != 0)
            return true;
        data += 16;
        remaining -= 16;
    }
    for (size_t i = 0; i < remaining; ++i) {
        if (data[i] == needle)
            return true;
    }
    return false;
}

#if defined(__ARM_FEATURE_SVE)
extern "C" bool contains_sve(const uint8_t* data, size_t remaining, uint8_t needle)
{
    const size_t lanes = svcntb();
    while (remaining != 0) {
        const svbool_t active = svwhilelt_b8_u64(0, remaining);
        const svuint8_t values = svld1_u8(active, data);
        if (svptest_any(active, svcmpeq_n_u8(active, values, needle)))
            return true;
        if (remaining <= lanes)
            break;
        data += lanes;
        remaining -= lanes;
    }
    return false;
}
#endif
#endif
