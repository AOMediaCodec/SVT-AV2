#include <stdio.h>
#include <stdlib.h>

#include "pcs.h"
#include "resize.h"
#include "enc_dec_process.h"
#include "pd_process.h"
#include "pic_buffer_desc.h"

uint16_t svt_aom_get_max_can_count(EncMode enc_mode);
uint16_t svt_aom_get_ref_sb_min_sq_size(PictureControlSet* pcs, uint32_t sb_index);
void     svt_aom_md_pme_search_controls(ModeDecisionContext* ctx, uint8_t md_pme_level);

void    svt_aom_set_txt_controls(ModeDecisionContext* ctx, uint8_t txt_level, uint32_t encoder_bit_depth);
uint8_t svt_aom_get_inter_ist_level_default(EncMode enc_mode);
void    svt_aom_set_ist_controls(ModeDecisionContext* ctx, uint8_t inter_ist_level);
void    svt_aom_set_wm_controls(ModeDecisionContext* ctx, uint8_t wm_level, uint8_t temporal_layer_index);
uint8_t svt_aom_get_wm_level_default(EncMode enc_mode, uint8_t is_base, uint8_t is_not_last_layer, uint8_t sc_class1,
                                     int32_t qp, uint32_t encoder_bit_depth, uint8_t seq_qp_mod);
void    svt_aom_set_cwp_controls(ModeDecisionContext* ctx, uint8_t cwp_level);
uint8_t svt_aom_get_cwp_level_default(EncMode enc_mode, uint8_t sc_class1);
uint8_t svt_aom_get_cwp_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_cwp_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_bawp_level_default(EncMode enc_mode, uint8_t sc_class1);
uint8_t svt_aom_get_bawp_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_bawp_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_tip_level(EncMode enc_mode);
uint8_t svt_aom_get_refinemv_level(EncMode enc_mode, uint8_t fast_decode, ResolutionRange input_resolution);
uint8_t svt_aom_get_implicit_ref_level_default(EncMode enc_mode);
uint8_t svt_aom_get_implicit_ref_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_implicit_ref_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_sdp_level(EncMode enc_mode);
void    svt_aom_set_mrls_controls(ModeDecisionContext* ctx, uint8_t mrls_level);
uint8_t svt_aom_get_mrls_level_default(EncMode enc_mode);
uint8_t svt_aom_get_intra_max_size_level(EncMode enc_mode, const SequenceControlSet* scs);
uint8_t svt_aom_get_mrls_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_mrls_level_allintra(EncMode enc_mode);
void    svt_aom_set_intra_dip_controls(ModeDecisionContext* ctx, uint8_t dip_level);
uint8_t svt_aom_get_intra_dip_level_default(EncMode enc_mode);
uint8_t svt_aom_get_intra_dip_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_intra_dip_level_allintra(EncMode enc_mode);
void    svt_aom_set_fsc_controls(ModeDecisionContext* ctx, uint8_t fsc_level);
uint8_t svt_aom_get_fsc_level_default(EncMode enc_mode);
uint8_t svt_aom_get_fsc_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_fsc_level_allintra(EncMode enc_mode);
void    svt_aom_set_flex_mv_controls(ModeDecisionContext* ctx, uint8_t flex_mv_level);
uint8_t svt_aom_get_flex_mv_level_default(EncMode enc_mode, ResolutionRange input_resolution);
uint8_t svt_aom_get_flex_mv_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_flex_mv_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_jmvd_level_default(EncMode enc_mode, uint8_t is_base, ResolutionRange input_resolution);
uint8_t svt_aom_get_jmvd_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_jmvd_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_mvd_sign_derive_level(EncMode enc_mode);
uint8_t svt_aom_get_comp_mv_search_level_default(EncMode enc_mode);
uint8_t svt_aom_get_comp_mv_search_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_comp_mv_search_level_allintra(EncMode enc_mode);
void    svt_aom_set_amvd_controls(PictureControlSet* pcs, ModeDecisionContext* ctx, uint8_t amvd_level);
uint8_t svt_aom_get_amvd_level_default(EncMode enc_mode);
uint8_t svt_av2_get_md_dlk_rd(EncMode enc_mode);
uint8_t svt_aom_get_amvd_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_amvd_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_max_drl_bits_default(EncMode enc_mode);
uint8_t svt_aom_get_max_drl_bits_rtc(EncMode enc_mode);
uint8_t svt_aom_get_max_drl_bits_allintra(EncMode enc_mode);
uint8_t svt_aom_get_cfl_level_default(EncMode enc_mode);
uint8_t svt_aom_get_mhccp_level_default(EncMode enc_mode);
void    svt_aom_set_cctx_controls(ModeDecisionContext* ctx, uint8_t cctx_level);
uint8_t svt_aom_get_cctx_level_default(EncMode enc_mode, uint8_t is_base);
uint8_t svt_aom_get_cctx_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_cctx_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_txs_level_default(EncMode enc_mode, uint8_t is_base, uint8_t is_not_last_layer, int32_t qp,
                                      int32_t frame_qp, uint32_t encoder_bit_depth, uint8_t seq_qp_mod,
                                      uint8_t sc_class1);
uint8_t svt_aom_get_txs_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_txs_level_allintra(EncMode enc_mode, int32_t qp, uint32_t encoder_bit_depth, uint8_t seq_qp_mod);
uint8_t svt_aom_set_nic_controls(ModeDecisionContext* ctx, uint8_t nic_level);
uint8_t svt_aom_get_update_cdf_level_default(EncMode enc_mode, ResolutionRange input_resolution, uint8_t sc_class1);
uint8_t svt_aom_get_update_cdf_level_rtc(EncMode enc_mode, SliceType is_islice, uint8_t is_base);
uint8_t svt_aom_get_update_cdf_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_imp_msk_bld_level(EncMode enc_mode);
uint8_t svt_aom_get_mv_traj_level(EncMode enc_mode, uint8_t fast_decode, ResolutionRange input_resolution);
uint8_t svt_aom_get_cdef_on_skip_txfm_level(EncMode enc_mode, uint8_t fast_decode, ResolutionRange input_resolution);
uint8_t svt_aom_get_avg_cdf_level(EncMode enc_mode);
uint8_t svt_aom_get_refmvbank_level(EncMode enc_mode);
bool    svt_aom_global_intrabc_on_intra_only(const SequenceControlSet* scs);
uint8_t svt_aom_get_bypass_encdec_default(EncMode enc_mode, uint8_t encoder_bit_depth);
uint8_t svt_aom_get_bypass_encdec_rtc(EncMode enc_mode, uint8_t encoder_bit_depth);
uint8_t svt_aom_get_bypass_encdec_allintra(EncMode enc_mode);
uint8_t svt_aom_get_nic_level_default(EncMode enc_mode, uint8_t is_base);
uint8_t svt_aom_get_nic_level_rtc(EncMode enc_mode, bool use_flat_ipp);
uint8_t svt_aom_get_nic_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_enable_me_16x16(EncMode enc_mode);
uint8_t svt_aom_get_enable_me_8x8(EncMode enc_mode, ResolutionRange input_resolution, const bool rtc_tune,
                                  const bool flat_rtc_tune);
void    svt_aom_sig_deriv_mode_decision_config_default(SequenceControlSet* scs, PictureControlSet* pcs);
void    svt_aom_sig_deriv_mode_decision_config_rtc(SequenceControlSet* scs, PictureControlSet* pcs);
void    svt_aom_sig_deriv_mode_decision_config_allintra(SequenceControlSet* scs, PictureControlSet* pcs);
void    svt_aom_sig_deriv_block(PictureControlSet* pcs, ModeDecisionContext* ctx);
void    svt_aom_sig_deriv_pre_analysis_pcs(PictureParentControlSet* pcs);
void    svt_aom_sig_deriv_pre_analysis_scs(SequenceControlSet* scs, int8_t enc_mode);
void    svt_aom_sig_deriv_multi_processes_default(SequenceControlSet* scs, PictureParentControlSet* pcs);
void    svt_aom_sig_deriv_multi_processes_rtc(SequenceControlSet* scs, PictureParentControlSet* pcs);
void    svt_aom_sig_deriv_multi_processes_allintra(SequenceControlSet* scs, PictureParentControlSet* pcs);
void    svt_aom_sig_deriv_me_tf(PictureParentControlSet* pcs, MeContext* me_ctx);

void svt_aom_sig_deriv_enc_dec_common(SequenceControlSet* scs, PictureControlSet* pcs, ModeDecisionContext* ctx);

void svt_aom_sig_deriv_me(SequenceControlSet* scs, PictureParentControlSet* pcs, MeContext* me_ctx);
void svt_aom_sig_deriv_enc_dec_default(PictureControlSet* pcs, ModeDecisionContext* ctx);
void svt_aom_sig_deriv_enc_dec_rtc(PictureControlSet* pcs, ModeDecisionContext* ctx);
void svt_aom_sig_deriv_enc_dec_allintra(PictureControlSet* pcs, ModeDecisionContext* ctx);

uint8_t svt_aom_get_gm_core_level(EncMode enc_mode);
void    svt_aom_set_gm_controls(PictureParentControlSet* pcs, uint8_t gm_level);
uint8_t svt_aom_derive_gm_level(PictureParentControlSet* pcs, bool resize_off);

uint8_t svt_aom_get_ccso_level_default(EncMode enc_mode, uint8_t is_base);
uint8_t svt_aom_get_ccso_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_ccso_level_allintra(EncMode enc_mode);

uint8_t svt_aom_get_enable_restoration_default(EncMode enc_mode, uint8_t fast_decode, int8_t config_enable_restoration,
                                               uint8_t input_resolution);
uint8_t svt_aom_get_enable_restoration_rtc(EncMode enc_mode, int8_t config_enable_restoration,
                                           uint8_t input_resolution);
uint8_t svt_aom_get_enable_restoration_allintra(EncMode enc_mode, int8_t config_enable_restoration);
uint8_t svt_aom_get_gdf_level_default(EncMode enc_mode);
uint8_t svt_aom_get_gdf_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_gdf_level_allintra(EncMode enc_mode);
uint8_t svt_aom_get_gdf_level_from_config(uint8_t gdf_level, int8_t config_enable_gdf, uint8_t fast_decode,
                                          ResolutionRange input_resolution);
void    svt_aom_set_dist_based_ref_pruning_controls(RefPruningControls* ref_pruning_ctrls,
                                                    uint8_t             dist_based_ref_pruning_level);

int     get_partition_level_default(EncMode enc_mode, ResolutionRange input_resolution, uint8_t is_not_last_layer);
int     get_partition_level_rtc(EncMode enc_mode);
int     get_partition_level_allintra(EncMode enc_mode);
void    set_partition_ctrls(const PictureControlSet* pcs, PartitionCtrls* ctrls, uint8_t partition_level,
                            const TipCtrls* tip_ctrls);
void    set_tip_ctrls(TipCtrls* ctrls, uint8_t tip_level);
uint8_t svt_aom_get_opfl_level(EncMode enc_mode, uint8_t fast_decode, ResolutionRange input_resolution);
void    set_opfl_ctrls(OpflCtrls* ctrls, uint8_t opfl_level);
void    set_implicit_ref_ctrls(ImplicitRefCtrls* ctrls, uint8_t implicit_ref_level);
void    set_refinemv_ctrls(RefinemvCtrls* ctrls, uint8_t refinemv_level);
void    set_mvd_sign_derive_ctrls(MVDsignCtrls* ctrls, uint8_t mvd_sign_derive_level);
void    set_sdp_ctrls(SdpCtrls* ctrls, uint8_t sdp_level);
uint8_t get_inter_compound_level(EncMode enc_mode, uint8_t sc_class1);
uint8_t get_inter_compound_level_rtc(EncMode enc_mode);
uint8_t svt_aom_get_num_same_ref_compound(uint8_t inter_comp_mode);
uint8_t svt_aom_get_inter_intra_level(EncMode enc_mode, uint8_t sc_class1, bool is_not_last_layer);
void    svt_aom_get_intra_mode_levels_default(EncMode enc_mode, bool is_base, bool is_not_last_layer, bool sc_class1,
                                              uint32_t* intra_level_ptr, uint32_t* dist_based_ang_intra_level_ptr);
void    svt_aom_get_intra_mode_levels_rtc(bool is_islice, int transition_present, uint32_t* intra_level_ptr,
                                          uint32_t* dist_based_ang_intra_level_ptr);
void    svt_aom_get_intra_mode_levels_allintra(uint32_t* intra_level_ptr, uint32_t* dist_based_ang_intra_level_ptr);
uint8_t svt_aom_get_tpl_synthesizer_block_size(int8_t tpl_level, uint32_t picture_width, uint32_t picture_height);

void     svt_aom_set_mfmv_config(SequenceControlSet* scs, int8_t enc_mode);
uint32_t normalize_qindex_to_8bit(uint32_t qindex, uint32_t bit_depth);
void svt_aom_get_qp_based_th_scaling_factors(bool enable_qp_based_th_scaling, uint32_t* ret_q_weight,
                                             uint32_t* ret_q_weight_denom, uint32_t qindex, uint32_t encoder_bit_depth);
