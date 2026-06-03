/**
 * \file rs_example.c
 * \ingroup EXAMPLES
 * \author Petra CSEREOKA
 */

/**
 * \defgroup EXAMPLES Examples
 * \brief Example programs demonstrating APIs.
 * \details
 * Example program demonstrating the Robust Soliton Distribution API.
 */

/**
 * \ingroup EXAMPLES 
 * \brief Example program demonstrating the Robust Soliton Distribution API.
 *
 * This example shows how to:
 * - Initialize a pseudo-random generator
 * - Create a Robust Soliton Distribution using rs_create()
 * - Sample a degree using rs_sample / sample_indices
 * - Retrieve a set of source-symbol indices for LT encoding
 * - Properly free allocated memory and destroy the distribution
 *
 * The program generates a single encoded symbol neighborhood based on the Robust Soliton Distribution.
 *
 * \note This example is intended for educational and testing purposes.
 *       It is not designed for cryptographic randomness.
 *
 * \warning The program uses rand() and srand(), which are not
 *          suitable for production-grade randomness requirements.
 */

#include "rbsoliton.h"

int main(void) {
    
    srand(128);

    uint32_t k = 1000;
 
    RobustSoliton *rs = rs_create(
        k,
        0.1,
        0.01
    );
    if (!rs) { fputs("allocation failed\n", stderr); return 1; }
    
    uint32_t degree;
    int *indices = sample_indices(rand(), k, rs, &degree);
    printf("degree = %d   *** ", degree);
    for(uint32_t j=0; j<degree; j++)
        printf("%d ", indices[j]);
    printf("\n");
    free(indices);
    printf("\n");
 
    rs_free(rs);
}