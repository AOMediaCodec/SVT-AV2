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

#ifndef AVM_AV2_COMMON_BLOCKD_H_
#define AVM_AV2_COMMON_BLOCKD_H_

#include "../../config/avm_config.h"
#include "../../../../../API/EbDebugMacros.h"
#include "../../avm_ports/mem.h"
#include "../../av2/common/enums.h"
#include "../../avm_dsp/avm_dsp_common.h"
//#include "avm_scale/yv12config.h"

//#include "av2/common/alloccommon.h"
//#include "av2/common/cdef_block.h"
//#include "av2/common/common_data.h"
#include "quant_common.h"
//#include "av2/common/entropy.h"
//#include "av2/common/entropymode.h"
//#include "mv.h"
//#include "av2/common/scale.h"
#include "seg_common.h"
#include "tile_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define USE_B_QUANT_NO_TRELLIS 1

#define MAX_MB_PLANE 3

#define MAX_DIFFWTD_MASK_BITS 1

#define INTERINTRA_WEDGE_SIGN 0

#define MAX_NUM_NEIGHBORS 2

/*!\cond */

// DIFFWTD_MASK_TYPES should not surpass 1 << MAX_DIFFWTD_MASK_BITS
enum {
    DIFFWTD_38 = 0,
    DIFFWTD_38_INV,
    DIFFWTD_MASK_TYPES,
} UENUM1BYTE(DIFFWTD_MASK_TYPE);

enum {
    KEY_FRAME        = 0,
    INTER_FRAME      = 1,
    INTRA_ONLY_FRAME = 2, // replaces intra-only
    S_FRAME          = 3,
    FRAME_TYPES,
} UENUM1BYTE(FRAME_TYPE);

typedef FRAME_TYPE FrameType;

enum {
    REGULAR_S_FRAME = 0,
    RAS_FRAME       = 1,
    sframe_typeS,
} UENUM1BYTE(SFRAME_TYPE);

// Enum for valid chroma subsampling formats.
enum {
    CHROMA_FORMAT_420  = 0,
    CHROMA_FORMAT_400  = 1,
    CHROMA_FORMAT_444  = 2,
    CHROMA_FORMAT_422  = 3,
    NUM_CHROMA_FORMATS = 4
} UENUM1BYTE(CHROMA_FORMAT);

enum { LCR_GLOBAL = 0, LCR_LOCAL = 1, NUM_LCR_TYPES = 2 } UENUM1BYTE(LCR_TYPES);


/*! \brief Stores the coordinate/bsize for chroma plane. */
typedef struct CHROMA_REF_INFO {
  /*! \brief Whether the current luma block also contains chroma info. */
  int is_chroma_ref;
  /*! \brief Whether the luma and chroma block has different coordinate. */
  int offset_started;
  /*! \brief If offset_started, this stores the mi_row of the chroma block. */
  int mi_row_chroma_base;
  /*! \brief If offset_started, this stores the mi_row of the chroma block. */
  int mi_col_chroma_base;
  /*! \brief The block size of the current luma block. */
  BLOCK_SIZE bsize;
  /*! \brief Stores the size of that the current chroma block needs to be coded
   * at. */
  BLOCK_SIZE bsize_base;
} CHROMA_REF_INFO;

static INLINE void initialize_chroma_ref_info(int mi_row, int mi_col,
                                              BLOCK_SIZE bsize,
                                              CHROMA_REF_INFO *info) {
  info->is_chroma_ref = 1;
  info->offset_started = 0;
  info->mi_row_chroma_base = mi_row;
  info->mi_col_chroma_base = mi_col;
  info->bsize = bsize;
  info->bsize_base = bsize;
}

/*!\endcond */

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_AV2_COMMON_BLOCKD_H_
