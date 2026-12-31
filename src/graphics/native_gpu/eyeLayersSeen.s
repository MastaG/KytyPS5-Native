// Before the layers over a headset picture (eyeLayers.s): where a layer's texture has anything to show. A title gives its panels in every
// picture, most of them empty. Each group of 8 x 8 threads looks at 16 x 16 texels, a thread at 2 x 2 with one filtered read, and widens the
// layer's rectangle by them. gfx1013, wave64.
//
// In: s[0:1] = a block of eyeLayers.h (EyeLayersMemory, Scan), s4 and s5 = the group's x and y, v0 and v1 = the thread's x and y.
//
// eyeLayersSeenShader.inc is this file assembled: gen_display_copy.sh.
  s_load_dwordx16 s[8:23], s[0:1], 0    // the texture, the sampler, the part's x, y, width and height
  s_load_dwordx8 s[24:31], s[0:1], 64   // 1 / the texture's width and height, the rectangle's address, the masks of colour and alpha
  s_lshl_b32 s4, s4, 4
  s_lshl_b32 s5, s5, 4
  v_lshlrev_b32 v0, 1, v0
  v_lshlrev_b32 v1, 1, v1
  v_add_nc_u32 v0, s4, v0
  v_add_nc_u32 v1, s5, v1
  s_waitcnt lgkmcnt(0)
  v_cmp_gt_u32 vcc, s22, v0
  s_and_b64 exec, exec, vcc
  v_cmp_gt_u32 vcc, s23, v1
  s_and_b64 exec, exec, vcc
  s_cbranch_execz done
  s_add_u32 s4, s4, s20
  s_add_u32 s5, s5, s21
  v_add_nc_u32 v0, s20, v0
  v_add_nc_u32 v1, s21, v1
  v_cvt_f32_u32 v0, v0
  v_cvt_f32_u32 v1, v1
  v_add_f32 v0, 1.0, v0                 // the corner of four texels: a filtered read there is their mean
  v_add_f32 v1, 1.0, v1
  v_mul_f32 v0, s24, v0
  v_mul_f32 v1, s25, v1
  image_sample_lz v[2:5], v[0:1], s[8:15], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D
  s_waitcnt vmcnt(0)
  v_or_b32 v2, v2, v3
  v_or_b32 v2, v2, v4
  v_and_b32 v2, s28, v2
  v_and_b32 v5, s29, v5
  v_or_b32 v2, v2, v5
  v_cmp_ne_u32 vcc, 0, v2
  s_and_b64 exec, exec, vcc
  s_cbranch_execz done
  s_ff1_i32_b64 s6, exec                // one thread writes for all
  s_lshl_b64 exec, 1, s6
  v_mov_b32 v0, 0
  v_mov_b32 v1, s4
  v_mov_b32 v2, s5
  global_atomic_umin v0, v1, s[26:27]
  global_atomic_umin v0, v2, s[26:27] offset:4
  v_add_nc_u32 v1, 16, v1
  v_add_nc_u32 v2, 16, v2
  global_atomic_umax v0, v1, s[26:27] offset:8
  global_atomic_umax v0, v2, s[26:27] offset:12
done:
  s_endpgm
