/**
 * \file	    rng.h
 * \ingroup     RNG
 */

/**
 * \defgroup    RNG Linear Congruential Generator (LCG)
 * \brief       Inline Linear Congruential Generator (LCG) Library in C
 * \details     Implements a stateless, struct-based LCG using the glibc \c rand() constants
 *              (multiplier 1103515245, increment 12345), producing full 32-bit output values 
 *              in [0, UINT32_MAX].
 * 
 *              A single global \c RNG instance is seeded once in \c send_file() with the
 *              caller-supplied \p SEED before the XOR-packet thread is spawned. On each
 *              encoded packet, \c rng_next() is called to produce the seed passed to
 *              \c sample_indices(), which drives the Robust Soliton block selection.
 *              
 *              Because the global state advances monotonically and deterministically, the
 *              receiver can reproduce the exact sequence of block selections for any
 *              transmission by replaying from the same \p SEED.
 * \warning     The global \c RNG state is written exclusively by
 *              \c thread_routine_sending_xored(). No mutex protects it — correct
 *              behaviour depends on only one thread ever calling \c rng_next()
 *              concurrently. This invariant is upheld by the current design but
 *              must be preserved in any future refactoring.
 * \warning     This generator is <b>not</b> cryptographically secure. It is intended
 *              solely for reproducible pseudorandom block selection in the LT
 *              encoding/decoding pipeline.
 */
#ifndef __GLIBC_RNG_RBS_H__
#define __GLIBC_RNG_RBS_H__

#include <stdint.h>

/**
 * \ingroup     RNG
 * \brief       LCG state container; must be initialised before use with \ref rng_seed.
 * \details     Keeping the state in a struct allows multiple independent RNG streams
 *              to run concurrently — one per encoded packet — without interfering
 *              with each other.
 */
typedef struct {
    uint32_t state;
} RNG;

/**
 * \ingroup     RNG
 * \brief       Seed the generator.
 * \param[out]  rng   - Pointer to the RNG instance to initialise.
 * \param[in]   seed  - Initial state value. Using the packet seed field here
 *                      guarantees the receiver can reproduce the same sequence
 *                      from the same seed.
 * \note        A seed of 0 is valid but produces a fixed, easily predictable sequence.
 *              Avoid it unless intentional.
 */
static inline void rng_seed(RNG *rng, uint32_t seed) {
    rng->state = seed;
}

/**
 * \ingroup         RNG
 * \brief           Advance the generator state and return the next value.
 * \param[in,out]   rng - Pointer to the RNG instance.
 * \return          Next pseudorandom value in [0, UINT32_MAX].
 * \details         Applies the LCG recurrence:
 *                  \f$ s_{n+1} = 1103515245 \cdot s_n + 12345 \pmod{2^{32}} \f$
 *                  The upper bits of an LCG carry better statistical properties
 *                  than the lower bits; the full 32-bit state is returned directly.
 */
static inline uint32_t rng_next(RNG *rng) {
    rng->state = rng->state * 1103515245 + 12345;
    return rng->state; 
}

/**
 * \ingroup         RNG
 * \brief           Advance the generator state \p n times, discarding output.
 * \param[in,out]   rng - Pointer to the RNG instance.
 * \param[in]       n   - Number of steps to skip.
 * \details         Used to fast-forward past RNG output that has already been
 *                  consumed by a previous stage, keeping independent encoding
 *                  streams aligned to their expected positions.
 * \note            Runs in O(n) time. For very large skip distances consider
 *                  replacing this with the closed-form LCG jump-ahead formula.
 */
static inline void rng_skip(RNG *rng, uint32_t n) {
    for(uint32_t i = 0; i < n; i++)
        rng_next(rng);
}

#endif