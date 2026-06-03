/**
 * \file	    rbsoliton.h
 * \ingroup     RBSOLITON
 */

/**
 * \defgroup    RBSOLITON Robust Soliton Distribution (RSD)
 * \brief       Robust Soliton Distribution Generation and Sampling Library
 * \details     This module implements the Robust Soliton Distribution (RSD) used by
 *              Fountain Codes, particularly LT (Luby Transform) Codes. The distribution
 *              determines the degree of encoded symbols and is designed to provide
 *              efficient and reliable recovery of the original source symbols with high probability.
 *              
 *              The implementation provides:
 *              - Ideal Soliton Distribution evaluation
 *              - Robust correction distribution evaluation
 *              - Distribution construction and normalization
 *              - Degree sampling using inverse-CDF binary search
 *              - Source-symbol subset generation using Fisher-Yates shuffling
 *              - Diagnostic and validation utilities.
 * 
 *              References:
 *              - M. Luby, "LT Codes", Proceedings of the 43rd Annual IEEE Symposium on
 *              Foundations of Computer Science (FOCS), 2002.
 */
#ifndef _ROBUST_SOLITON_H_
#define _ROBUST_SOLITON_H_

#include <stdio.h>
#include <stdlib.h>
#include <math.h> 
#include <stdint.h>
#include <time.h>
#include <string.h>

/**
 * \ingroup     RBSOLITON
 * \brief       Represents a Robust Soliton Distribution.
 * \details     This structure stores all parameters and precomputed data required
 *              to efficiently sample degrees according to the Robust Soliton Distribution.
 * 
 *              The PMF and CDF arrays are indexed from 1 to k, where:
 *              - PMF[d] stores the probability of degree d.
 *              - CDF[d] stores the cumulative probability up to degree d.
 * 
 *              Components:
 *              - k      - number of source symbols
 *              - c      - spike-height tuning constant (typically 0.1 to 0.5)
 *              - delta  - failure probability target
 *              - R      - robust correction term computed as:
 *                         \f$ R = c \cdot \ln\left(\frac{k}{\delta}\right)\sqrt{k} \f$
 *              - pmf    - probability mass function (pmf), indices 1..k
 *              - cdf    - cumulative distribution function (cdf), indices 1..k
 *                         and is used to construct the robust correction term.
 */
typedef struct {
    int     k;          
    double  c;          
    double  delta;      
    double  R;          
    double *pmf;        
    double *cdf;        
} RobustSoliton;

double rho(int d, int k);
double tau(int d, int k, double R, double delta);

RobustSoliton *rs_create(int k, double c, double delta);
void rs_free(RobustSoliton *rs);

double uniform(void);
int rs_sample(const RobustSoliton *rs);

void rs_print_summary(const RobustSoliton *rs);
void rs_histogram(const RobustSoliton *rs, int n_samples);

int *sample_indices(uint32_t seed, uint32_t k, RobustSoliton *rs, uint32_t *degree);

#endif