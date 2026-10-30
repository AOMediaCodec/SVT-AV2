/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2019, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef ec_object_h
#define ec_object_h

#include "definitions.h"
#include "avm_compat/av2/common/entropymode.h"
#include "bitstream_unit.h"
#include "object.h"
#include "avm_compat/avm_dsp/bitwriter.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct Bitstream {
    Dctor                dctor;
    OutputBitstreamUnit* output_bitstream_ptr;
} Bitstream;

typedef struct EntropyCoder {
    Dctor          dctor;
    FRAME_CONTEXT* fc; /* this frame entropy */
    avm_writer     ec_writer;
    Ptr            ec_output_bitstream_ptr;
    uint64_t       ec_frame_size;
} EntropyCoder;

typedef struct EntropyTileInfo {
    Dctor         dctor;
    EntropyCoder* ec;
    bool          entropy_coding_tile_done;
    // Tile size in bytes when coded from each candidate primary ref frame context (primary ref frame search);
    // UINT32_MAX for the refs that are not candidates
    uint32_t pri_ref_cand_size[INTER_REFS_PER_FRAME];
} EntropyTileInfo;

SvtErrorType svt_aom_entropy_tile_info_ctor(EntropyTileInfo* entropy_tile_info_ptr, uint32_t buf_size);

SvtErrorType svt_aom_bitstream_ctor(Bitstream* bitstream_ptr, uint32_t buffer_size);

void svt_aom_bitstream_reset(Bitstream* bitstream_ptr);

int svt_aom_bitstream_get_bytes_count(const Bitstream* bitstream_ptr);

// copy size bytes from bistream_ptr to dst
void svt_aom_bitstream_copy(const Bitstream* bitstream_ptr, void* dest, int size);

SvtErrorType svt_aom_entropy_coder_ctor(EntropyCoder* ec, uint32_t buffer_size);

#ifdef __cplusplus
}
#endif
#endif // ec_object_h
