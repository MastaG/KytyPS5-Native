// An image times an exposure that the GPU has, where it is (times_exposure): RGB of the image multiplied by the one pixel of the exposure image,
// alpha as it was. For the output of a game's PSSR whose later passes take it for exposed (guest_gpu/pssr.h, PacketForm::output_exposed).
// Table: that of pssr_tm_unpack_a0, whose first image it does not read, so a frame can have both:
//   +0x20 the image T# (read and written)
//   +0x40 exposure T# (1x1, 32-bit float)
// An exposure outside 1e-6 to 1e6 counts as 1, as there. The result is 0 to 64512, the most that each channel of R11G11B10F holds.
// user SGPRs: s[0:1] table, s2 width, s3 height, s4 unused; s5 TGID_X, s6 TGID_Y.
  s_load_dwordx8 s[24:31], s[0:1], 0x20
  s_load_dwordx8 s[32:39], s[0:1], 0x40
  v_and_b32 v1, 7, v0
  v_lshrrev_b32 v2, 3, v0
  v_lshl_add_u32 v1, s5, 3, v1
  v_lshl_add_u32 v2, s6, 3, v2
  v_cmp_gt_u32 vcc, s2, v1
  v_cmp_gt_u32 s[20:21], s3, v2
  s_and_b64 vcc, vcc, s[20:21]
  s_and_saveexec_b64 s[22:23], vcc
  s_cbranch_execz .Lend
  v_mov_b32 v8, 0
  v_mov_b32 v9, 0
  s_mov_b32 s17, 0x358637bd                 // 1e-6f
  s_mov_b32 s18, 0x49742400                 // 1e6f
  s_mov_b32 s19, 0x477c0000                 // 64512.0f
  s_waitcnt lgkmcnt(0)
  image_load v3, v[8:9], s[32:39] dmask:0x1 dim:SQ_RSRC_IMG_2D unorm
  image_load v[4:7], v[1:2], s[24:31] dmask:0xf dim:SQ_RSRC_IMG_2D unorm
  s_waitcnt vmcnt(0)
  v_cmp_lt_f32 vcc, s17, v3
  v_cmp_gt_f32 s[20:21], s18, v3
  s_and_b64 vcc, vcc, s[20:21]
  v_cndmask_b32 v3, 1.0, v3, vcc
.irp i, 0, 1, 2
  v_mul_f32 v[4+\i], v3, v[4+\i]
  v_max_f32 v[4+\i], 0, v[4+\i]
  v_min_f32 v[4+\i], s19, v[4+\i]
.endr
  image_store v[4:7], v[1:2], s[24:31] dmask:0xf dim:SQ_RSRC_IMG_2D unorm
.Lend:
  s_endpgm
