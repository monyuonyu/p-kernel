/* ark_shamir.h - Shamir's secret sharing over GF(2^8) for the ark's handover
 * (30-module/ark-handover.md §1, H1). The record key K is split into n shares
 * so that any k of them give K back and k-1 of them say nothing about it.
 *
 * Field: GF(2^8) with the AES polynomial x^8+x^4+x^3+x+1 (0x11B), multiplied
 * without tables (no secret-dependent memory index). Share i (0-based) is the
 * polynomial's value at x = i+1, byte by byte; the constant term is the
 * secret's byte. Pure functions, no randomness inside: the caller hands in
 * the (k-1)*len random coefficient bytes (getrandom in the product), so the
 * tests are deterministic. Not yet called by the product (first slice). */
#ifndef PKERNEL_ARK_SHAMIR_H
#define PKERNEL_ARK_SHAMIR_H

#include <stddef.h>
#include <stdint.h>

#define ARKS_OK     0
#define ARKS_E_ARG  (-1)   /* NULL, len 0, k < 2, k > n, n > ARKS_N_MAX, bad x */

#define ARKS_N_MAX  255

/* GF(2^8) product (0x11B), exposed for the test's FIPS-197 vectors */
uint8_t ark_gf256_mul(uint8_t a, uint8_t b);

/* Split secret[0..len) into n shares of len bytes, shares[i*len ..], share i
 * at x = i+1. coef holds (k-1)*len bytes: coefficient j (1..k-1) of byte b is
 * coef[(j-1)*len + b]. Returns ARKS_OK or ARKS_E_ARG (nothing written). */
int ark_shamir_split(const uint8_t *secret, size_t len, int n, int k,
                     const uint8_t *coef, uint8_t *shares);

/* Give back the secret from m shares: xs[i] is share i's x (1..255, all
 * different), share i is shares[i][0..len). out gets len bytes. With fewer
 * than k shares the result is some other value (not detected: the shares
 * carry no k). Returns ARKS_OK or ARKS_E_ARG (m < 1, x 0, a repeated x). */
int ark_shamir_combine(const uint8_t *xs, const uint8_t *const *shares, int m,
                       size_t len, uint8_t *out);

#endif /* PKERNEL_ARK_SHAMIR_H */
