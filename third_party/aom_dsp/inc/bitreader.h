/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#ifndef AVM_AVM_DSP_BITREADER_H_
#define AVM_AVM_DSP_BITREADER_H_

#include <assert.h>
#include <limits.h>

#include "entdec.h"

#define ACCT_INFO_PARAM
#define ACCT_INFO_ARG(s)

#define avm_read(r, prob, ACCT_INFO_NAME) \
  avm_read_(r, prob ACCT_INFO_ARG(ACCT_INFO_NAME))
#define avm_read_bypass(r, ACCT_INFO_NAME) \
  avm_read_bypass_(r ACCT_INFO_ARG(ACCT_INFO_NAME))
#define avm_read_bit(r, ACCT_INFO_NAME) \
  avm_read_bit_(r ACCT_INFO_ARG(ACCT_INFO_NAME))
#define avm_read_literal(r, bits, ACCT_INFO_NAME) \
  avm_read_literal_(r, bits ACCT_INFO_ARG(ACCT_INFO_NAME))
#define avm_read_cdf(r, cdf, nsymbs, ACCT_INFO_NAME) \
  avm_read_cdf_(r, cdf, nsymbs ACCT_INFO_ARG(ACCT_INFO_NAME))
#define avm_read_symbol(r, cdf, nsymbs, ACCT_INFO_NAME) \
  avm_read_symbol_(r, cdf, nsymbs ACCT_INFO_ARG(ACCT_INFO_NAME))

#ifdef __cplusplus
extern "C" {
#endif

struct avm_reader {
  const uint8_t *buffer;
  const uint8_t *buffer_end;
  od_ec_dec ec;
#if CONFIG_ACCOUNTING
  Accounting *accounting;
#endif
  uint8_t allow_update_cdf;
};

typedef struct avm_reader avm_reader;

int avm_reader_init(avm_reader *r, const uint8_t *buffer, size_t size);

const uint8_t *avm_reader_find_begin(avm_reader *r);

const uint8_t *avm_reader_find_end(avm_reader *r);

// Returns true if the bit reader has tried to decode more data from the buffer
// than was actually provided.
int avm_reader_has_overflowed(const avm_reader *r);

// Returns the position in the bit reader in bits.
uint32_t avm_reader_tell(const avm_reader *r);

// Returns the position in the bit reader in 1/65536th bits.
uint64_t avm_reader_tell_frac(const avm_reader *r);

static INLINE int avm_read_bypass_(avm_reader *r ACCT_INFO_PARAM) {
  int ret = od_ec_decode_literal_bypass(&r->ec, 1);
  return ret;
}

static INLINE int avm_read_(avm_reader *r, int prob ACCT_INFO_PARAM) {
  int p = (0x7FFFFF - (prob << 15) + prob) >> 8;
  int bit = avm_od_ec_decode_bool_q15(&r->ec, p);
  return bit;
}

static INLINE int avm_read_bit_(avm_reader *r ACCT_INFO_PARAM) {
  int ret;
  ret = avm_read_bypass(r, ACCT_INFO_NAME);
  return ret;
}

static INLINE int avm_read_literal_(avm_reader *r, int bits ACCT_INFO_PARAM) {
  int literal = 0;
  int n_bits = bits;
  int n;
  while (n_bits > 0) {
    n = n_bits >= 8 ? 8 : n_bits;
    literal <<= n;
    literal += od_ec_decode_literal_bypass(&r->ec, n);
    n_bits -= n;
  }
  return literal;
}

static INLINE int avm_read_cdf_(avm_reader *r, const avm_cdf_prob *cdf,
                                int nsymbs ACCT_INFO_PARAM) {
  int symb;
  assert(cdf != NULL);
  symb = avm_od_ec_decode_cdf_q15(&r->ec, cdf, nsymbs);
  return symb;
}

static INLINE int avm_read_symbol_(avm_reader *r, avm_cdf_prob *cdf,
                                   int nsymbs ACCT_INFO_PARAM) {
  int ret;
  ret = avm_read_cdf(r, cdf, nsymbs, ACCT_INFO_NAME);
  if (r->allow_update_cdf) update_cdf(cdf, ret, nsymbs);
  return ret;
}

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // AVM_AVM_DSP_BITREADER_H_
