// Numbers of the operations, by format. AMD, "Sea Islands Series Instruction Set Architecture".
#pragma once
#include <cstdint>

namespace gcn {

// clang-format off
#define GCN_SOP2(X) \
    X(0,s_add_u32) X(1,s_sub_u32) X(2,s_add_i32) X(3,s_sub_i32) X(4,s_addc_u32) X(5,s_subb_u32) X(6,s_min_i32) X(7,s_min_u32) \
    X(8,s_max_i32) X(9,s_max_u32) X(10,s_cselect_b32) X(11,s_cselect_b64) X(14,s_and_b32) X(15,s_and_b64) X(16,s_or_b32) \
    X(17,s_or_b64) X(18,s_xor_b32) X(19,s_xor_b64) X(20,s_andn2_b32) X(21,s_andn2_b64) X(22,s_orn2_b32) X(23,s_orn2_b64) \
    X(24,s_nand_b32) X(25,s_nand_b64) X(26,s_nor_b32) X(27,s_nor_b64) X(28,s_xnor_b32) X(29,s_xnor_b64) X(30,s_lshl_b32) \
    X(31,s_lshl_b64) X(32,s_lshr_b32) X(33,s_lshr_b64) X(34,s_ashr_i32) X(35,s_ashr_i64) X(36,s_bfm_b32) X(37,s_bfm_b64) \
    X(38,s_mul_i32) X(39,s_bfe_u32) X(40,s_bfe_i32) X(41,s_bfe_u64) X(42,s_bfe_i64) X(43,s_cbranch_g_fork) X(44,s_absdiff_i32)
#define GCN_SOPK(X) \
    X(0,s_movk_i32) X(2,s_cmovk_i32) X(3,s_cmpk_eq_i32) X(4,s_cmpk_lg_i32) X(5,s_cmpk_gt_i32) X(6,s_cmpk_ge_i32) X(7,s_cmpk_lt_i32) \
    X(8,s_cmpk_le_i32) X(9,s_cmpk_eq_u32) X(10,s_cmpk_lg_u32) X(11,s_cmpk_gt_u32) X(12,s_cmpk_ge_u32) X(13,s_cmpk_lt_u32) \
    X(14,s_cmpk_le_u32) X(15,s_addk_i32) X(16,s_mulk_i32) X(17,s_cbranch_i_fork) X(18,s_getreg_b32) X(19,s_setreg_b32) X(21,s_setreg_imm32_b32)
#define GCN_SOP1(X) \
    X(3,s_mov_b32) X(4,s_mov_b64) X(5,s_cmov_b32) X(6,s_cmov_b64) X(7,s_not_b32) X(8,s_not_b64) X(9,s_wqm_b32) X(10,s_wqm_b64) \
    X(11,s_brev_b32) X(12,s_brev_b64) X(13,s_bcnt0_i32_b32) X(14,s_bcnt0_i32_b64) X(15,s_bcnt1_i32_b32) X(16,s_bcnt1_i32_b64) \
    X(17,s_ff0_i32_b32) X(18,s_ff0_i32_b64) X(19,s_ff1_i32_b32) X(20,s_ff1_i32_b64) X(21,s_flbit_i32_b32) X(22,s_flbit_i32_b64) \
    X(23,s_flbit_i32) X(24,s_flbit_i32_i64) X(25,s_sext_i32_i8) X(26,s_sext_i32_i16) X(27,s_bitset0_b32) X(28,s_bitset0_b64) \
    X(29,s_bitset1_b32) X(30,s_bitset1_b64) X(31,s_getpc_b64) X(32,s_setpc_b64) X(33,s_swappc_b64) X(34,s_rfe_b64) \
    X(36,s_and_saveexec_b64) X(37,s_or_saveexec_b64) X(38,s_xor_saveexec_b64) X(39,s_andn2_saveexec_b64) X(40,s_orn2_saveexec_b64) \
    X(41,s_nand_saveexec_b64) X(42,s_nor_saveexec_b64) X(43,s_xnor_saveexec_b64) X(44,s_quadmask_b32) X(45,s_quadmask_b64) \
    X(46,s_movrels_b32) X(47,s_movrels_b64) X(48,s_movreld_b32) X(49,s_movreld_b64) X(50,s_cbranch_join) X(52,s_abs_i32)
#define GCN_SOPC(X) \
    X(0,s_cmp_eq_i32) X(1,s_cmp_lg_i32) X(2,s_cmp_gt_i32) X(3,s_cmp_ge_i32) X(4,s_cmp_lt_i32) X(5,s_cmp_le_i32) X(6,s_cmp_eq_u32) \
    X(7,s_cmp_lg_u32) X(8,s_cmp_gt_u32) X(9,s_cmp_ge_u32) X(10,s_cmp_lt_u32) X(11,s_cmp_le_u32) X(12,s_bitcmp0_b32) X(13,s_bitcmp1_b32) \
    X(14,s_bitcmp0_b64) X(15,s_bitcmp1_b64) X(16,s_setvskip)
#define GCN_SOPP(X) \
    X(0,s_nop) X(1,s_endpgm) X(2,s_branch) X(4,s_cbranch_scc0) X(5,s_cbranch_scc1) X(6,s_cbranch_vccz) X(7,s_cbranch_vccnz) \
    X(8,s_cbranch_execz) X(9,s_cbranch_execnz) X(10,s_barrier) X(12,s_waitcnt) X(13,s_sethalt) X(14,s_sleep) X(15,s_setprio) \
    X(16,s_sendmsg) X(17,s_sendmsghalt) X(18,s_trap) X(19,s_icache_inv) X(20,s_incperflevel) X(21,s_decperflevel) X(22,s_ttracedata)
#define GCN_SMRD(X) \
    X(0,s_load_dword) X(1,s_load_dwordx2) X(2,s_load_dwordx4) X(3,s_load_dwordx8) X(4,s_load_dwordx16) X(8,s_buffer_load_dword) \
    X(9,s_buffer_load_dwordx2) X(10,s_buffer_load_dwordx4) X(11,s_buffer_load_dwordx8) X(12,s_buffer_load_dwordx16) \
    X(29,s_dcache_inv_vol) X(30,s_memtime) X(31,s_dcache_inv)
#define GCN_VOP2(X) \
    X(0,v_cndmask_b32) X(1,v_readlane_b32) X(2,v_writelane_b32) X(3,v_add_f32) X(4,v_sub_f32) X(5,v_subrev_f32) X(6,v_mac_legacy_f32) \
    X(7,v_mul_legacy_f32) X(8,v_mul_f32) X(9,v_mul_i32_i24) X(10,v_mul_hi_i32_i24) X(11,v_mul_u32_u24) X(12,v_mul_hi_u32_u24) \
    X(13,v_min_legacy_f32) X(14,v_max_legacy_f32) X(15,v_min_f32) X(16,v_max_f32) X(17,v_min_i32) X(18,v_max_i32) X(19,v_min_u32) \
    X(20,v_max_u32) X(21,v_lshr_b32) X(22,v_lshrrev_b32) X(23,v_ashr_i32) X(24,v_ashrrev_i32) X(25,v_lshl_b32) X(26,v_lshlrev_b32) \
    X(27,v_and_b32) X(28,v_or_b32) X(29,v_xor_b32) X(30,v_bfm_b32) X(31,v_mac_f32) X(32,v_madmk_f32) X(33,v_madak_f32) X(34,v_bcnt_u32_b32) \
    X(35,v_mbcnt_lo_u32_b32) X(36,v_mbcnt_hi_u32_b32) X(37,v_add_i32) X(38,v_sub_i32) X(39,v_subrev_i32) X(40,v_addc_u32) X(41,v_subb_u32) \
    X(42,v_subbrev_u32) X(43,v_ldexp_f32) X(44,v_cvt_pkaccum_u8_f32) X(45,v_cvt_pknorm_i16_f32) X(46,v_cvt_pknorm_u16_f32) \
    X(47,v_cvt_pkrtz_f16_f32) X(48,v_cvt_pk_u16_u32) X(49,v_cvt_pk_i16_i32)
#define GCN_VOP1(X) \
    X(0,v_nop) X(1,v_mov_b32) X(2,v_readfirstlane_b32) X(3,v_cvt_i32_f64) X(4,v_cvt_f64_i32) X(5,v_cvt_f32_i32) X(6,v_cvt_f32_u32) \
    X(7,v_cvt_u32_f32) X(8,v_cvt_i32_f32) X(10,v_cvt_f16_f32) X(11,v_cvt_f32_f16) X(12,v_cvt_rpi_i32_f32) X(13,v_cvt_flr_i32_f32) \
    X(14,v_cvt_off_f32_i4) X(15,v_cvt_f32_f64) X(16,v_cvt_f64_f32) X(17,v_cvt_f32_ubyte0) X(18,v_cvt_f32_ubyte1) X(19,v_cvt_f32_ubyte2) \
    X(20,v_cvt_f32_ubyte3) X(21,v_cvt_u32_f64) X(22,v_cvt_f64_u32) X(23,v_trunc_f64) X(24,v_ceil_f64) X(25,v_rndne_f64) X(26,v_floor_f64) \
    X(32,v_fract_f32) X(33,v_trunc_f32) X(34,v_ceil_f32) X(35,v_rndne_f32) X(36,v_floor_f32) X(37,v_exp_f32) X(38,v_log_clamp_f32) \
    X(39,v_log_f32) X(40,v_rcp_clamp_f32) X(41,v_rcp_legacy_f32) X(42,v_rcp_f32) X(43,v_rcp_iflag_f32) X(44,v_rsq_clamp_f32) \
    X(45,v_rsq_legacy_f32) X(46,v_rsq_f32) X(47,v_rcp_f64) X(48,v_rcp_clamp_f64) X(49,v_rsq_f64) X(50,v_rsq_clamp_f64) X(51,v_sqrt_f32) \
    X(52,v_sqrt_f64) X(53,v_sin_f32) X(54,v_cos_f32) X(55,v_not_b32) X(56,v_bfrev_b32) X(57,v_ffbh_u32) X(58,v_ffbl_b32) X(59,v_ffbh_i32) \
    X(60,v_frexp_exp_i32_f64) X(61,v_frexp_mant_f64) X(62,v_fract_f64) X(63,v_frexp_exp_i32_f32) X(64,v_frexp_mant_f32) X(65,v_clrexcp) \
    X(66,v_movreld_b32) X(67,v_movrels_b32) X(68,v_movrelsd_b32) X(69,v_log_legacy_f32) X(70,v_exp_legacy_f32)
#define GCN_VOP3(X) \
    X(0x140,v_mad_legacy_f32) X(0x141,v_mad_f32) X(0x142,v_mad_i32_i24) X(0x143,v_mad_u32_u24) X(0x144,v_cubeid_f32) X(0x145,v_cubesc_f32) \
    X(0x146,v_cubetc_f32) X(0x147,v_cubema_f32) X(0x148,v_bfe_u32) X(0x149,v_bfe_i32) X(0x14a,v_bfi_b32) X(0x14b,v_fma_f32) X(0x14c,v_fma_f64) \
    X(0x14d,v_lerp_u8) X(0x14e,v_alignbit_b32) X(0x14f,v_alignbyte_b32) X(0x150,v_mullit_f32) X(0x151,v_min3_f32) X(0x152,v_min3_i32) \
    X(0x153,v_min3_u32) X(0x154,v_max3_f32) X(0x155,v_max3_i32) X(0x156,v_max3_u32) X(0x157,v_med3_f32) X(0x158,v_med3_i32) X(0x159,v_med3_u32) \
    X(0x15a,v_sad_u8) X(0x15b,v_sad_hi_u8) X(0x15c,v_sad_u16) X(0x15d,v_sad_u32) X(0x15e,v_cvt_pk_u8_f32) X(0x15f,v_div_fixup_f32) \
    X(0x160,v_div_fixup_f64) X(0x161,v_lshl_b64) X(0x162,v_lshr_b64) X(0x163,v_ashr_i64) X(0x164,v_add_f64) X(0x165,v_mul_f64) X(0x166,v_min_f64) \
    X(0x167,v_max_f64) X(0x168,v_ldexp_f64) X(0x169,v_mul_lo_u32) X(0x16a,v_mul_hi_u32) X(0x16b,v_mul_lo_i32) X(0x16c,v_mul_hi_i32) \
    X(0x16d,v_div_scale_f32) X(0x16e,v_div_scale_f64) X(0x16f,v_div_fmas_f32) X(0x170,v_div_fmas_f64) X(0x171,v_msad_u8) X(0x172,v_qsad_u8) \
    X(0x173,v_mqsad_u8) X(0x174,v_trig_preop_f64) X(0x175,v_mqsad_u32_u8) X(0x176,v_mad_u64_u32) X(0x177,v_mad_i64_i32)
#define GCN_VINTRP(X) X(0,v_interp_p1_f32) X(1,v_interp_p2_f32) X(2,v_interp_mov_f32)
#define GCN_DS(X) \
    X(0,ds_add_u32) X(1,ds_sub_u32) X(2,ds_rsub_u32) X(3,ds_inc_u32) X(4,ds_dec_u32) X(5,ds_min_i32) X(6,ds_max_i32) X(7,ds_min_u32) \
    X(8,ds_max_u32) X(9,ds_and_b32) X(10,ds_or_b32) X(11,ds_xor_b32) X(12,ds_mskor_b32) X(13,ds_write_b32) X(14,ds_write2_b32) \
    X(15,ds_write2st64_b32) X(16,ds_cmpst_b32) X(17,ds_cmpst_f32) X(18,ds_min_f32) X(19,ds_max_f32) X(20,ds_nop) X(30,ds_write_b8) \
    X(31,ds_write_b16) X(32,ds_add_rtn_u32) X(33,ds_sub_rtn_u32) X(34,ds_rsub_rtn_u32) X(35,ds_inc_rtn_u32) X(36,ds_dec_rtn_u32) \
    X(37,ds_min_rtn_i32) X(38,ds_max_rtn_i32) X(39,ds_min_rtn_u32) X(40,ds_max_rtn_u32) X(41,ds_and_rtn_b32) X(42,ds_or_rtn_b32) \
    X(43,ds_xor_rtn_b32) X(44,ds_mskor_rtn_b32) X(45,ds_wrxchg_rtn_b32) X(46,ds_wrxchg2_rtn_b32) X(47,ds_wrxchg2st64_rtn_b32) \
    X(48,ds_cmpst_rtn_b32) X(49,ds_cmpst_rtn_f32) X(50,ds_min_rtn_f32) X(51,ds_max_rtn_f32) X(53,ds_swizzle_b32) X(54,ds_read_b32) \
    X(55,ds_read2_b32) X(56,ds_read2st64_b32) X(57,ds_read_i8) X(58,ds_read_u8) X(59,ds_read_i16) X(60,ds_read_u16) X(61,ds_consume) \
    X(62,ds_append) X(63,ds_ordered_count) X(77,ds_write_b64) X(78,ds_write2_b64) X(79,ds_write2st64_b64) X(118,ds_read_b64) \
    X(119,ds_read2_b64) X(120,ds_read2st64_b64)
#define GCN_MUBUF(X) \
    X(0,buffer_load_format_x) X(1,buffer_load_format_xy) X(2,buffer_load_format_xyz) X(3,buffer_load_format_xyzw) X(4,buffer_store_format_x) \
    X(5,buffer_store_format_xy) X(6,buffer_store_format_xyz) X(7,buffer_store_format_xyzw) X(8,buffer_load_ubyte) X(9,buffer_load_sbyte) \
    X(10,buffer_load_ushort) X(11,buffer_load_sshort) X(12,buffer_load_dword) X(13,buffer_load_dwordx2) X(14,buffer_load_dwordx4) \
    X(15,buffer_load_dwordx3) X(24,buffer_store_byte) X(26,buffer_store_short) X(28,buffer_store_dword) X(29,buffer_store_dwordx2) \
    X(30,buffer_store_dwordx4) X(31,buffer_store_dwordx3) X(48,buffer_atomic_swap) X(49,buffer_atomic_cmpswap) X(50,buffer_atomic_add) \
    X(51,buffer_atomic_sub) X(52,buffer_atomic_rsub) X(53,buffer_atomic_smin) X(54,buffer_atomic_umin) X(55,buffer_atomic_smax) \
    X(56,buffer_atomic_umax) X(57,buffer_atomic_and) X(58,buffer_atomic_or) X(59,buffer_atomic_xor) X(60,buffer_atomic_inc) \
    X(61,buffer_atomic_dec) X(62,buffer_atomic_fcmpswap) X(63,buffer_atomic_fmin) X(64,buffer_atomic_fmax) X(112,buffer_wbinvl1_vol) X(113,buffer_wbinvl1)
#define GCN_MTBUF(X) \
    X(0,tbuffer_load_format_x) X(1,tbuffer_load_format_xy) X(2,tbuffer_load_format_xyz) X(3,tbuffer_load_format_xyzw) \
    X(4,tbuffer_store_format_x) X(5,tbuffer_store_format_xy) X(6,tbuffer_store_format_xyz) X(7,tbuffer_store_format_xyzw)
#define GCN_MIMG(X) \
    X(0,image_load) X(1,image_load_mip) X(2,image_load_pck) X(3,image_load_pck_sgn) X(4,image_load_mip_pck) X(5,image_load_mip_pck_sgn) \
    X(8,image_store) X(9,image_store_mip) X(10,image_store_pck) X(11,image_store_mip_pck) X(14,image_get_resinfo) X(15,image_atomic_swap) \
    X(16,image_atomic_cmpswap) X(17,image_atomic_add) X(18,image_atomic_sub) X(19,image_atomic_rsub) X(20,image_atomic_smin) \
    X(21,image_atomic_umin) X(22,image_atomic_smax) X(23,image_atomic_umax) X(24,image_atomic_and) X(25,image_atomic_or) X(26,image_atomic_xor) \
    X(27,image_atomic_inc) X(28,image_atomic_dec) X(29,image_atomic_fcmpswap) X(30,image_atomic_fmin) X(31,image_atomic_fmax) \
    X(32,image_sample) X(33,image_sample_cl) X(34,image_sample_d) X(35,image_sample_d_cl) X(36,image_sample_l) X(37,image_sample_b) \
    X(38,image_sample_b_cl) X(39,image_sample_lz) X(40,image_sample_c) X(41,image_sample_c_cl) X(42,image_sample_c_d) X(43,image_sample_c_d_cl) \
    X(44,image_sample_c_l) X(45,image_sample_c_b) X(46,image_sample_c_b_cl) X(47,image_sample_c_lz) X(48,image_sample_o) X(49,image_sample_cl_o) \
    X(50,image_sample_d_o) X(51,image_sample_d_cl_o) X(52,image_sample_l_o) X(53,image_sample_b_o) X(54,image_sample_b_cl_o) X(55,image_sample_lz_o) \
    X(56,image_sample_c_o) X(57,image_sample_c_cl_o) X(58,image_sample_c_d_o) X(59,image_sample_c_d_cl_o) X(60,image_sample_c_l_o) \
    X(61,image_sample_c_b_o) X(62,image_sample_c_b_cl_o) X(63,image_sample_c_lz_o) X(64,image_gather4) X(65,image_gather4_cl) X(68,image_gather4_l) \
    X(69,image_gather4_b) X(70,image_gather4_b_cl) X(71,image_gather4_lz) X(72,image_gather4_c) X(73,image_gather4_c_cl) X(76,image_gather4_c_l) \
    X(77,image_gather4_c_b) X(78,image_gather4_c_b_cl) X(79,image_gather4_c_lz) X(80,image_gather4_o) X(81,image_gather4_cl_o) X(84,image_gather4_l_o) \
    X(85,image_gather4_b_o) X(86,image_gather4_b_cl_o) X(87,image_gather4_lz_o) X(88,image_gather4_c_o) X(89,image_gather4_c_cl_o) \
    X(92,image_gather4_c_l_o) X(93,image_gather4_c_b_o) X(94,image_gather4_c_b_cl_o) X(95,image_gather4_c_lz_o) X(96,image_get_lod) \
    X(104,image_sample_cd) X(105,image_sample_cd_cl) X(106,image_sample_c_cd) X(107,image_sample_c_cd_cl) X(108,image_sample_cd_o) \
    X(109,image_sample_cd_cl_o) X(110,image_sample_c_cd_o) X(111,image_sample_c_cd_cl_o)
// clang-format on

namespace op {
#define GCN_NUMBER(number, name) name = number,
enum Sop2 : uint16_t { GCN_SOP2(GCN_NUMBER) };
enum Sopk : uint16_t { GCN_SOPK(GCN_NUMBER) };
enum Sop1 : uint16_t { GCN_SOP1(GCN_NUMBER) };
enum Sopc : uint16_t { GCN_SOPC(GCN_NUMBER) };
enum Sopp : uint16_t { GCN_SOPP(GCN_NUMBER) };
enum Smrd : uint16_t { GCN_SMRD(GCN_NUMBER) };
enum Vop2 : uint16_t { GCN_VOP2(GCN_NUMBER) };
enum Vop1 : uint16_t { GCN_VOP1(GCN_NUMBER) };
enum Vop3 : uint16_t { GCN_VOP3(GCN_NUMBER) };
enum Vintrp : uint16_t { GCN_VINTRP(GCN_NUMBER) };
enum Ds : uint16_t { GCN_DS(GCN_NUMBER) };
enum Mubuf : uint16_t { GCN_MUBUF(GCN_NUMBER) };
enum Mtbuf : uint16_t { GCN_MTBUF(GCN_NUMBER) };
enum Mimg : uint16_t { GCN_MIMG(GCN_NUMBER) };
#undef GCN_NUMBER

// VOPC: the kind of numbers in the high bits, then what is compared; +0x10 also sets EXEC.
enum Vopc : uint16_t { kCompareF32 = 0x00, kCompareF64 = 0x20, kSignalF32 = 0x40, kSignalF64 = 0x60, kCompareI32 = 0x80, kClassF32 = 0x88,
                       kCompareI64 = 0xA0, kClassF64 = 0xA8, kCompareU32 = 0xC0, kCompareU64 = 0xE0 };
} // namespace op

} // namespace gcn
