// Native upscaler motion reconstruction (mv_ue4): a UE4 TAA's velocity + depth -> full UV motion field, current minus
// previous (motionReconstruct.h has the formula and its CPU twin). Table (128 bytes, motionReconstruct.h): velocity T#
// +0 -> s[8:15], motion T# +32 -> s[24:31] (written), depth T# +64 -> s[32:39], view V# +96 -> s[40:43], then
// s44 ClipToPrevClip byte offset in the view buffer, s45 velocity_scale, s46 velocity_bias. Matrix -> s[48:63].
// user SGPRs: s[0:1] table, s2 width, s3 height, s4 unused; s5 TGID_X, s6 TGID_Y. 16 VGPRs.
  s_load_dwordx8 s[8:15], s[0:1], 0x0
  s_load_dwordx8 s[24:31], s[0:1], 0x20
  s_load_dwordx8 s[32:39], s[0:1], 0x40
  s_load_dwordx8 s[40:47], s[0:1], 0x60
  v_and_b32 v1, 7, v0
  v_lshrrev_b32 v2, 3, v0
  v_lshl_add_u32 v1, s5, 3, v1
  v_lshl_add_u32 v2, s6, 3, v2
  v_cmp_gt_u32 vcc, s2, v1
  v_cmp_gt_u32 s[20:21], s3, v2
  s_and_b64 vcc, vcc, s[20:21]
  s_and_saveexec_b64 s[22:23], vcc
  s_cbranch_execz .Lend
  s_waitcnt lgkmcnt(0)
  s_buffer_load_dwordx16 s[48:63], s[40:43], s44
  image_load v[4:5], v[1:2], s[8:15] dmask:0x3 dim:SQ_RSRC_IMG_2D unorm
  image_load v6, v[1:2], s[32:39] dmask:0x1 dim:SQ_RSRC_IMG_2D unorm
  // screen = ((x + 0.5) / w * 2 - 1, 1 - (y + 0.5) / h * 2)
  v_cvt_f32_u32 v7, v1
  v_cvt_f32_u32 v8, v2
  v_cvt_f32_u32 v9, s2
  v_cvt_f32_u32 v10, s3
  v_rcp_f32 v9, v9
  v_rcp_f32 v10, v10
  v_add_f32 v7, 0.5, v7
  v_add_f32 v8, 0.5, v8
  v_mul_f32 v7, v7, v9
  v_mul_f32 v8, v8, v10
  v_fma_f32 v7, v7, 2.0, -1.0
  v_fma_f32 v8, v8, -2.0, 1.0
  s_waitcnt vmcnt(0) lgkmcnt(0)
  // camera motion: p = [sx, sy, depth, 1] * M (rows m0..3, m4..7, m8..11, m12..15 = s48.., s52.., s56.., s60..)
  v_fma_f32 v11, s56, v6, s60
  v_fmac_f32 v11, s52, v8
  v_fmac_f32 v11, s48, v7
  v_fma_f32 v12, s57, v6, s61
  v_fmac_f32 v12, s53, v8
  v_fmac_f32 v12, s49, v7
  v_fma_f32 v13, s59, v6, s63
  v_fmac_f32 v13, s55, v8
  v_fmac_f32 v13, s51, v7
  v_rcp_f32 v13, v13
  v_fma_f32 v11, -v11, v13, v7
  v_fma_f32 v12, -v12, v13, v8
  // written velocity (x > 0): v * scale + bias
  v_fma_f32 v14, v4, s45, s46
  v_fma_f32 v15, v5, s45, s46
  v_cmp_lt_f32 vcc, 0, v4
  v_cndmask_b32 v11, v11, v14, vcc
  v_cndmask_b32 v12, v12, v15, vcc
  // NDC (y up) -> UV (y down)
  v_mul_f32 v11, 0.5, v11
  v_mul_f32 v12, -0.5, v12
  image_store v[11:12], v[1:2], s[24:31] dmask:0x3 dim:SQ_RSRC_IMG_2D unorm
.Lend:
  s_endpgm
