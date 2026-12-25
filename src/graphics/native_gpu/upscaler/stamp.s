// KYTY_FRAME_LEDGER=stamp: a frame's number written into its picture (stamp), nine columns and two rows of black and white blocks. Red, green
// and blue of every texel of the grid become 0 or the given white; alpha stays. The bit of column c in the top row is bit c of `top`; the
// bottom row is its inverse. The layout and the reader: graphics/picture/ledger/stamp.h.
// Table: +0 picture T#, +32 {x0, y0: the grid's first texel (uint); 1 / a block's width, 1 / its height (float)}, +48 {top, white (float)}.
// user SGPRs: s[0:1] table, s2 the grid's width, s3 its height, s4 unused; s5 TGID_X, s6 TGID_Y. wave64, one lane per texel of an 8x8 tile, v0.
  s_load_dwordx8 s[8:15], s[0:1], 0x0
  s_load_dwordx8 s[16:23], s[0:1], 0x20
  v_and_b32 v1, 7, v0
  v_lshrrev_b32 v2, 3, v0
  v_lshl_add_u32 v1, s5, 3, v1            // texel of the grid
  v_lshl_add_u32 v2, s6, 3, v2
  v_cmp_gt_u32 vcc, s2, v1
  s_and_saveexec_b64 s[24:25], vcc
  v_cmp_gt_u32 vcc, s3, v2
  s_and_b64 exec, exec, vcc
  s_cbranch_execz .Lend
  v_cvt_f32_u32 v3, v1
  v_cvt_f32_u32 v4, v2
  v_add_f32 v3, 0.5, v3
  v_add_f32 v4, 0.5, v4
  s_waitcnt lgkmcnt(0)
  v_mul_f32 v3, s18, v3
  v_mul_f32 v4, s19, v4
  v_cvt_u32_f32 v3, v3                    // column
  v_cvt_u32_f32 v4, v4                    // row
  v_mov_b32 v5, s20
  v_lshrrev_b32 v3, v3, v5
  v_xor_b32 v3, v3, v4
  v_and_b32 v3, 1, v3
  v_cvt_f32_u32 v3, v3
  v_mul_f32 v4, s21, v3
  v_mov_b32 v5, v4
  v_mov_b32 v6, v4
  v_add_nc_u32 v1, s16, v1                // texel of the picture
  v_add_nc_u32 v2, s17, v2
  image_load v7, v[1:2], s[8:15] dmask:0x8 dim:SQ_RSRC_IMG_2D unorm
  s_waitcnt vmcnt(0)
  image_store v[4:7], v[1:2], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D unorm
.Lend:
  s_endpgm
