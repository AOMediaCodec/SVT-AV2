/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <stdlib.h>
#include <stdint.h>

#include "pcs.h"
#include "utility.h"
#include "enc_mode_config.h"

void svt_aom_largest_coding_unit_dctor(Ptr p) {
    SuperBlock* obj = (SuperBlock*)p;
    for (int i = 0; i < 2; i++) {
        av2_free_ptree_recursive(obj->ptree_root[i]);
        obj->ptree_root[i] = NULL;
    }
    for (int i = 0; i < FINAL_BLK_MAX_CHUNKS; i++) {
        SVT_FREE_ARRAY(obj->final_blk_chunk[i]);
    }
}

/*
Tasks & Questions
    -Need a GetEmptyChain function for testing sub partitions.  Tie it to an Itr?
    -How many empty CUs do we need?  We need to have enough for the max CU count AND
       enough for temp storage when calculating a subdivision.
    -Where do we store temp reconstructed picture data while deciding to subdivide or not?
    -Need a ReconPicture for each candidate.
    -I don't see a way around doing the copies in temp memory and then copying it in...
*/
SvtErrorType svt_aom_largest_coding_unit_ctor(SuperBlock* larget_coding_unit_ptr, uint16_t sb_size_pix,
                                              uint16_t sb_origin_x, uint16_t sb_origin_y, uint16_t sb_index,
                                              EncMode enc_mode, bool rtc, bool allintra, PictureControlSet* pcs) {
    larget_coding_unit_ptr->dctor = svt_aom_largest_coding_unit_dctor;

    // ************ SB ***************
    // Which borderLargestCuSize is not a power of two

    // Which borderLargestCuSize is not a power of two
    larget_coding_unit_ptr->pcs = pcs;

    larget_coding_unit_ptr->org_x = sb_origin_x;
    larget_coding_unit_ptr->org_y = sb_origin_y;

    larget_coding_unit_ptr->index = sb_index;

    int            part_lvl   = allintra ? get_partition_level_allintra(enc_mode)
                   : rtc                 ? get_partition_level_rtc(enc_mode)
                                         : get_partition_level_default(enc_mode, INPUT_SIZE_240p_RANGE, 1, 1);
    PartitionCtrls part_ctrls = {0};
    set_partition_ctrls(NULL, &part_ctrls, part_lvl, NULL);

    uint32_t tot_blk_num;
    // Grid is 8x8 units if 4xN blocks are disallowed, else 4x4 units.
    if (sb_size_pix == 256) {
        tot_blk_num = !part_ctrls.enable_4xN_blocks ? 1024 : 4096;
    } else if (sb_size_pix == 128) {
        tot_blk_num = !part_ctrls.enable_4xN_blocks ? 256 : 1024;
    } else {
        tot_blk_num = !part_ctrls.enable_4xN_blocks ? 64 : 256;
    }
    // The chunk table holds the maximum 4xN partition capacity, so it holds every block if enc_mode changes later.
    if (tot_blk_num > FINAL_BLK_MAX_CNT) {
        return SVT_ErrorBadParameter;
    }
    // The final block chunks are allocated by the encode pass, on first use
    for (int i = 0; i < FINAL_BLK_MAX_CHUNKS; i++) {
        larget_coding_unit_ptr->final_blk_chunk[i] = NULL;
    }

    // ptree is allocated on the fly, one node at a time, via av2_alloc_ptree_node(); the root is
    // allocated before svt_aom_encode_sb starts for each SB (see enc_dec_process.c).
    larget_coding_unit_ptr->ptree_root[0] = NULL;
    larget_coding_unit_ptr->ptree_root[1] = NULL;

    return SVT_ErrorNone;
}
