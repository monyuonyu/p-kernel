/* ark_move.c - see ark_move.h. Empty for now: the tests come first. */
#include <string.h>
#include "ark_move.h"

int arkm_challenge(arkm_open *o, uint32_t src, const uint8_t ark_pub[32],
                   const uint8_t ed_pub[32], uint64_t now)
{ (void)o; (void)src; (void)ark_pub; (void)ed_pub; (void)now; return ARKM_E_ARG; }
int arkm_prove(uint8_t out[ARKM_PROOF_LEN], uint8_t msg[ARKM_MSG_LEN],
               const uint8_t wrap[ARKC_WRAP_LEN], const uint8_t ark_sk[32],
               uint32_t owner, uint32_t peer, uint32_t seq, const uint8_t ed_pub[32])
{ (void)out; (void)msg; (void)wrap; (void)ark_sk; (void)owner; (void)peer; (void)seq; (void)ed_pub; return ARKM_E_ARG; }
int arkm_verify(arkm_open *o, uint32_t src, uint32_t me,
                const uint8_t proof[ARKM_PROOF_LEN], uint64_t now, uint32_t *seq)
{ (void)o; (void)src; (void)me; (void)proof; (void)now; (void)seq; return ARKM_E_ARG; }
