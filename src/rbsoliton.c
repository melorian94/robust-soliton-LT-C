/**
 * \file        rbsoliton.c
 * \ingroup     RBSOLITON
 */

#include "rbsoliton.h"

/**
 * \ingroup     RBSOLITON
 * \brief       Compute the Ideal Soliton probability for a given degree.
 * \param       d - Degree value.
 * \param       k - Number of source symbols.
 * \return      Probability mass associated with degree \p d.
 */
double rho(int d, int k)
{
    if (d == 1)
        return 1.0 / k;
    if (d >= 2 && d <= k)
        return 1.0 / ((double)d * (d - 1));
    return 0.0;
}

/**
 * \ingroup     RBSOLITON
 * \brief       Compute the Robust Soliton correction term.
 *              Evaluates the auxiliary distribution \f$\tau(d)\f$ used to augment
 *              the Ideal Soliton Distribution and improve decoder performance.
 *              
 *              The correction introduces additional probability mass at low degrees
 *              and a spike at:
 *              \f$ \left\lfloor \frac{k}{R} \right\rfloor \f$
 * \param       d     - Degree value.
 * \param       k     - Number of source symbols.
 * \param       R     - Robustness parameter.
 * \param       delta - Target decoding failure probability.
 * \return      Correction probability associated with degree \p d.
 */
double tau(int d, int k, double R, double delta)
{
    int pivot = (int)(k / R);   

    if (d >= 1 && d <= pivot - 1)
        return R / ((double)d * k);
    if (d == pivot)
        return R * log(R / delta) / k;
    return 0.0;
}

/**
 * \ingroup     RBSOLITON
 * \brief       Create and initialize a Robust Soliton Distribution.
 *              Allocates memory for the distribution object, computes the robustness
 *              parameter, generates the probability mass function (PMF), normalizes
 *              the distribution, and builds the cumulative distribution function (CDF).
 * \param       k     - Number of source symbols.
 * \param       c     - Spike-height tuning parameter.
 * \param       delta - Target decoding failure probability.
 * \return      Pointer to an initialized RobustSoliton structure.
 * \retval      NULL Invalid parameters / Memory allocation failure.
 * \note        The returned object must be released using rs_free().
 */
RobustSoliton *rs_create(int k, double c, double delta)
{
    if (k < 2 || c <= 0.0 || delta <= 0.0 || delta >= 1.0) {
        fprintf(stderr, "rs_create: invalid parameters\n");
        return NULL;
    }

    RobustSoliton *rs = malloc(sizeof *rs);
    if (!rs) return NULL;

    rs->k     = k;
    rs->c     = c;
    rs->delta = delta;
    rs->R     = c * log(k / delta) * sqrt((double)k);

    // allocate 1-indexed arrays (index 0 unused) 
    rs->pmf = calloc(k + 1, sizeof(double));
    rs->cdf = calloc(k + 1, sizeof(double));
    if (!rs->pmf || !rs->cdf) {
        free(rs->pmf);
        free(rs->cdf);
        free(rs);
        return NULL;
    }

    // compute unnormalised weights mu(d) = rho(d) + tau(d) 
    double Z = 0.0;
    for (int d = 1; d <= k; d++) {
        rs->pmf[d] = rho(d, k) + tau(d, k, rs->R, delta);
        Z += rs->pmf[d];
    }

    // normalise so weights sum to 1, then build CDF
    double cumulative = 0.0;
    for (int d = 1; d <= k; d++) {
        rs->pmf[d] /= Z;
        cumulative  += rs->pmf[d];
        rs->cdf[d]   = cumulative;
    }

    return rs;
}

/**
 * \ingroup     RBSOLITON
 * \brief       Release a Robust Soliton Distribution object.
 *              Frees all memory associated with the distribution, including the PMF and CDF tables.
 * \param       rs - Distribution instance to destroy.
 */
void rs_free(RobustSoliton *rs)
{
    if (rs) {
        free(rs->pmf);
        free(rs->cdf);
        free(rs);
    }
}

/**
 * \ingroup     RBSOLITON
 * \brief       Generate a pseudo-random value in the interval [0,1).
 *              Uses the standard C library random number generator.
 * \return      Uniformly distributed random value in [0,1).
 * \warning     This implementation is not cryptographically secure.
 */
double uniform(void)
{
    return (double)rand() / ((double)RAND_MAX + 1.0);
}

/**
 * \ingroup     RBSOLITON
 * \brief       Sample a degree from the Robust Soliton Distribution.
 *              Uses inverse-CDF sampling with binary search to efficiently select
 *              a degree according to the configured probability distribution.
 * \param       rs - Initialized Robust Soliton Distribution.
 * \return      Sampled degree in the range [1,k].
 * \pre         rs != NULL
 * \par         Complexity: O(log k)
 */
int rs_sample(const RobustSoliton *rs)
{
    double u   = uniform();
    int    lo  = 1;
    int    hi  = rs->k;

    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (rs->cdf[mid] < u)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/**
 * \ingroup     RBSOLITON
 * \brief       Print a summary of the distribution.
 *              Displays configuration parameters, derived values, and selected
 *              PMF/CDF entries for inspection and debugging.
 * \param       rs - Distribution to display.
 */
void rs_print_summary(const RobustSoliton *rs)
{
    int k = rs->k;
    printf("Robust Soliton Distribution\n");
    printf("  k     = %d\n",   k);
    printf("  c     = %.4f\n", rs->c);
    printf("  delta = %.4f\n", rs->delta);
    printf("  R     = %.4f\n", rs->R);
    printf("  spike at d = %d\n\n", (int)(k / rs->R));

    printf("  %-6s  %-12s  %-12s\n", "degree", "P(d)", "CDF(d)");
    printf("  %-6s  %-12s  %-12s\n", "------", "------------", "------------");

    int pivot = (int)(k / rs->R);
    for (int d = 1; d <= k; d++) {
        int near_start = (d <= 8);
        int near_spike = (abs(d - pivot) <= 2);
        int near_end   = (d >= k - 2);

        if (near_start || near_spike || near_end)
            printf("  %-6d  %-12.6f  %-12.6f\n", d, rs->pmf[d], rs->cdf[d]);
        else if (d == 9 || (d == pivot - 3 && d > 9))
            printf("  ...    ...           ...\n");
    }
}

/**
 * \ingroup     RBSOLITON
 * \brief       Generate a sampling histogram.
 *              Repeatedly samples the distribution and displays the empirical
 *              degree frequencies as an ASCII histogram.   
 * \param       rs        - Distribution to sample.
 * \param       n_samples - Number of samples to generate.
 * \pre         n_samples > 0
 */
void rs_histogram(const RobustSoliton *rs, int n_samples)
{
    int k = rs->k;
    int *counts = calloc(k + 1, sizeof(int));
    if (!counts) return;

    for (int i = 0; i < n_samples; i++)
        counts[rs_sample(rs)]++;

    printf("\nHistogram (n=%d samples, degrees 1..20):\n", n_samples);
    printf("  %-6s  %-10s  %-10s  %s\n", "degree", "count", "freq", "bar");
    for (int d = 1; d <= (k < 20 ? k : 20); d++) {
        double freq = (double)counts[d] / n_samples;
        int    bars = (int)(freq * 400);
        printf("  %-6d  %-10d  %-10.4f  ", d, counts[d], freq);
        for (int b = 0; b < bars; b++) putchar('#');
        printf("\n");
    }

    free(counts);
}

/**
 * \ingroup     RBSOLITON
 * \brief       Generate a random set of source-symbol indices.
 *              Samples a degree from the Robust Soliton Distribution and selects
 *              a corresponding number of unique source-symbol indices using a
 *              partial Fisher-Yates shuffle.
 *              The selected indices identify the source symbols that participate
 *              in the generation of a single encoded symbol.
 * \param       seed      - Seed used to initialize the pseudo-random generator.
 * \param       k         - Number of source symbols.
 * \param       rs        - Initialized Robust Soliton Distribution.
 * \param       degree    - Output parameter receiving the generated degree.
 * \return      Dynamically allocated array containing exactly \c *degree unique source-symbol indices.
 * \retval      NULL Memory allocation failure.
 * \pre         rs != NULL
 * \pre         degree != NULL
 * \post        *degree contains the number of returned indices.
 * \note        The caller assumes ownership of the returned memory and must
 *              release it using free().
 * \warning     This function reseeds the global rand() state on every call.
 * \par         Complexity: O(k)
 */
int *sample_indices(uint32_t seed, uint32_t k, RobustSoliton *rs, uint32_t *degree)
{
    srand(seed);   

    // get the new degree
    *degree = rs_sample(rs);

    // build unique value index pool
    int *pool = malloc(k * sizeof(int));
    int *indices = malloc ((*degree) * sizeof(int));
    for (uint32_t i = 0; i < k; i++) pool[i] = i;

    for (uint32_t i = 0; i < *degree; i++) {
        int j = i + rand() % (k - i);
        int tmp = pool[i]; pool[i] = pool[j]; pool[j] = tmp;
    }

    memcpy(indices, pool, (*degree) * sizeof(int));
    free(pool);

    // return set of indices for current group
    return indices;
}