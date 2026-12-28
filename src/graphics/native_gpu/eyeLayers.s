// The layers a title gives over a headset's 3D picture: flat panels with a place, a size and a rotation, and a second 3D picture
// (Shadow::CopyEyes). Each thread is one pixel of an eye. For each layer, the lowest first, a projective map takes the direction the pixel
// looks in to a place in the layer's texture; where the pixel is wider than the texels, as many filtered reads as there are texels across it
// are averaged. The pixels some layer is over are read, blended and written once; the others are not touched, and a layer
// with nothing in it (eyeLayersSeen.s) costs three scalar reads a wave. gfx1013, wave64, 8 x 8 threads a group.
//
// In: s[0:1] = an eye's block of eyeLayers.h (EyeLayersMemory, Eye), s2 = the picture's x of the eye's first column, s3 = the eye's width (threads
// past it or below the picture do nothing), s4 and s5 = the group's x and y, v0 and v1 = the thread's x and y within its group.
//
// eyeLayersShader.inc is this file assembled: gen_display_copy.sh.
  s_load_dwordx16 s[8:23], s[0:1], 0    // the picture, the sampler, the address of the pixels' places
  s_load_dwordx2 s[24:25], s[0:1], 64   // how many layers, the picture's height
  s_add_u32 s6, s0, 128
  s_addc_u32 s7, s1, 0
  s_mov_b32 s66, 0                      // 1: the pixels' places have been read
  s_mov_b64 s[28:29], 0                 // the pixels a layer is over
  s_waitcnt lgkmcnt(0)
layer:
  s_cmp_eq_u32 s24, 0
  s_cbranch_scc1 blend
  s_sub_u32 s24, s24, 1
  s_load_dwordx16 s[32:47], s[6:7], 0   // the texture, the map's first 8
  s_load_dwordx16 s[48:63], s[6:7], 64  // its last, the flags, the texture's size, its part, the address of the rectangle
  s_add_u32 s6, s6, 128
  s_addc_u32 s7, s7, 0
  s_waitcnt lgkmcnt(0)
  s_load_dwordx4 s[60:63], s[56:57], 0  // what eyeLayersSeen.s found: x, y, end x, end y
  s_waitcnt lgkmcnt(0)
  s_cmp_le_u32 s62, s60
  s_cbranch_scc1 layer
  s_cmp_eq_u32 s66, 0
  s_cbranch_scc0 placed
  s_mov_b32 s66, 1
  s_lshl_b32 s4, s4, 3
  s_lshl_b32 s5, s5, 3
  v_add_nc_u32 v0, s4, v0
  v_add_nc_u32 v1, s5, v1
  v_cmp_gt_u32 vcc, s3, v0
  s_and_b64 exec, exec, vcc
  v_cmp_gt_u32 vcc, s25, v1
  s_and_b64 exec, exec, vcc
  s_cbranch_execz done
  s_mov_b64 s[26:27], exec
  v_lshlrev_b32 v2, 4, v0
  v_add_nc_u32 v3, s3, v1
  v_lshlrev_b32 v3, 4, v3
  global_load_dwordx3 v[4:6], v2, s[20:21] // the column's tangent, how wide the pixel is, its place in the eye
  global_load_dwordx3 v[7:9], v3, s[20:21] // the row's
  v_mov_b32 v10, 0                      // the layers so far, their colour times their alpha
  v_mov_b32 v11, 0
  v_mov_b32 v12, 0
  v_mov_b32 v13, 1.0                    // what they let through of the picture
  s_waitcnt vmcnt(0)
placed:
  s_bitcmp1_b32 s49, 8                  // a 3D picture lies in the eye as the one below does; a panel is looked at
  s_cselect_b64 vcc, -1, 0
  v_cndmask_b32 v14, v4, v6, vcc
  v_cndmask_b32 v15, v7, v9, vcc
  v_cndmask_b32 v16, v5, 0, vcc
  v_cndmask_b32 v17, v8, 0, vcc
  v_mul_f32 v18, s46, v14               // the divisor: not positive where the panel is not in front of the eye
  v_mul_f32 v19, s47, v15
  v_add_f32 v18, v18, v19
  v_add_f32 v18, s48, v18
  v_cmp_lt_f32 vcc, 0x358637bd, v18
  s_and_b64 exec, exec, vcc
  s_cbranch_execz next
  v_rcp_f32 v19, v18
  v_mul_f32 v20, s40, v14
  v_mul_f32 v22, s41, v15
  v_add_f32 v20, v20, v22
  v_add_f32 v20, s42, v20
  v_mul_f32 v20, v20, v19               // where in the texture: x
  v_mul_f32 v21, s43, v14
  v_mul_f32 v22, s44, v15
  v_add_f32 v21, v21, v22
  v_add_f32 v21, s45, v21
  v_mul_f32 v21, v21, v19               // and y
  v_mul_f32 v16, v16, v19
  v_mul_f32 v17, v17, v19
  v_mul_f32 v22, s46, v20               // what one pixel is there: x and y of its width, x and y of its height
  v_sub_f32 v22, s40, v22
  v_mul_f32 v22, v22, v16
  v_mul_f32 v23, s46, v21
  v_sub_f32 v23, s43, v23
  v_mul_f32 v23, v23, v16
  v_mul_f32 v24, s47, v20
  v_sub_f32 v24, s41, v24
  v_mul_f32 v24, v24, v17
  v_mul_f32 v25, s47, v21
  v_sub_f32 v25, s44, v25
  v_mul_f32 v25, v25, v17
  v_add_f32 v26, |v22|, |v24|           // how far it reaches to each side
  v_add_f32 v27, |v23|, |v25|
  v_mul_f32 v26, 0.5, v26
  v_mul_f32 v27, 0.5, v27
  v_add_f32 v28, v20, v26               // left out: pixels beside the texture's part
  v_sub_f32 v29, v20, v26
  v_add_f32 v30, v21, v27
  v_sub_f32 v31, v21, v27
  v_cmp_lt_f32 vcc, s52, v28
  s_and_b64 exec, exec, vcc
  v_cmp_gt_f32 vcc, s54, v29
  s_and_b64 exec, exec, vcc
  v_cmp_lt_f32 vcc, s53, v30
  s_and_b64 exec, exec, vcc
  v_cmp_gt_f32 vcc, s55, v31
  s_and_b64 exec, exec, vcc
  s_cbranch_execz next
  v_mul_f32 v28, s50, v28               // and those beside what there is in it, by a texel more: the reads are filtered
  v_mul_f32 v29, s50, v29
  v_mul_f32 v30, s51, v30
  v_mul_f32 v31, s51, v31
  v_add_f32 v28, 1.0, v28
  v_add_f32 v29, -1.0, v29
  v_add_f32 v30, 1.0, v30
  v_add_f32 v31, -1.0, v31
  v_cvt_f32_u32 v32, s60
  v_cvt_f32_u32 v33, s62
  v_cvt_f32_u32 v34, s61
  v_cvt_f32_u32 v35, s63
  v_cmp_lt_f32 vcc, v32, v28
  s_and_b64 exec, exec, vcc
  v_cmp_gt_f32 vcc, v33, v29
  s_and_b64 exec, exec, vcc
  v_cmp_lt_f32 vcc, v34, v30
  s_and_b64 exec, exec, vcc
  v_cmp_gt_f32 vcc, v35, v31
  s_and_b64 exec, exec, vcc
  s_cbranch_execz next
  s_mov_b64 s[30:31], exec
  v_mul_f32 v28, |v22|, s50             // the texels across the pixel, both ways: so many reads, 8 at most
  v_mul_f32 v29, |v23|, s51
  v_max_f32 v28, v28, v29
  v_mul_f32 v29, |v24|, s50
  v_mul_f32 v30, |v25|, s51
  v_max_f32 v29, v29, v30
  v_add_f32 v28, 0xbdcccccd, v28        // (a tenth of a texel more than one is no reason for two)
  v_add_f32 v29, 0xbdcccccd, v29
  v_ceil_f32 v28, v28
  v_ceil_f32 v29, v29
  v_max_f32 v28, 1.0, v28
  v_max_f32 v29, 1.0, v29
  v_min_f32 v28, 0x41000000, v28
  v_min_f32 v29, 0x41000000, v29
  v_rcp_f32 v30, v28                    // the steps from read to read, in pixels
  v_rcp_f32 v31, v29
  v_mul_f32 v32, 0.5, v30               // the first ones
  v_mul_f32 v33, 0.5, v31
  v_add_f32 v32, -0.5, v32
  v_add_f32 v33, -0.5, v33
  v_mov_b32 v34, v32
  v_mul_f32 v35, v30, v31               // what each read counts
  v_mov_b32 v36, 0
  v_mov_b32 v37, 0
  v_mov_b32 v38, 0
  v_mov_b32 v39, 0
  s_and_b32 s4, s49, 3                  // how the layer blends: 0 by its alpha, 1 its colour is multiplied by it already, 2 added
read:
  v_mul_f32 v40, v34, v22
  v_mul_f32 v41, v33, v24
  v_add_f32 v40, v40, v41
  v_add_f32 v40, v20, v40
  v_mul_f32 v41, v34, v23
  v_mul_f32 v42, v33, v25
  v_add_f32 v41, v41, v42
  v_add_f32 v41, v21, v41
  image_sample_lz v[42:45], v[40:41], s[32:39], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D
  v_cmp_le_f32 vcc, s52, v40            // a read beside the texture's part finds nothing
  s_mov_b64 s[64:65], vcc
  v_cmp_ge_f32 vcc, s54, v40
  s_and_b64 s[64:65], s[64:65], vcc
  v_cmp_le_f32 vcc, s53, v41
  s_and_b64 s[64:65], s[64:65], vcc
  v_cmp_ge_f32 vcc, s55, v41
  s_and_b64 vcc, s[64:65], vcc
  s_waitcnt vmcnt(0)
  v_cndmask_b32 v42, 0, v42, vcc
  v_cndmask_b32 v43, 0, v43, vcc
  v_cndmask_b32 v44, 0, v44, vcc
  v_cndmask_b32 v45, 0, v45, vcc
  s_cmp_eq_u32 s4, 0
  s_cbranch_scc0 multiplied
  v_mul_f32 v42, v42, v45
  v_mul_f32 v43, v43, v45
  v_mul_f32 v44, v44, v45
multiplied:
  v_add_f32 v36, v36, v42
  v_add_f32 v37, v37, v43
  v_add_f32 v38, v38, v44
  v_add_f32 v39, v39, v45
  v_add_f32 v34, v34, v30               // the next in the row, or the first of the next one
  v_cmp_lt_f32 vcc, 0.5, v34
  v_cndmask_b32 v34, v34, v32, vcc
  v_cndmask_b32 v46, 0, v31, vcc
  v_add_f32 v33, v33, v46
  v_cmp_gt_f32 vcc, 0.5, v33
  s_and_b64 exec, exec, vcc
  s_cbranch_execnz read
  s_mov_b64 exec, s[30:31]
  s_or_b64 s[28:29], s[28:29], exec
  v_mul_f32 v36, v36, v35
  v_mul_f32 v37, v37, v35
  v_mul_f32 v38, v38, v35
  v_mul_f32 v39, v39, v35
  s_cmp_eq_u32 s4, 2
  s_cselect_b64 vcc, -1, 0
  v_cndmask_b32 v39, v39, 0, vcc        // what is added hides nothing
  v_sub_f32 v39, 1.0, v39
  v_mul_f32 v10, v10, v39
  v_mul_f32 v11, v11, v39
  v_mul_f32 v12, v12, v39
  v_mul_f32 v13, v13, v39
  v_add_f32 v10, v10, v36
  v_add_f32 v11, v11, v37
  v_add_f32 v12, v12, v38
next:
  s_mov_b64 exec, s[26:27]
  s_branch layer
blend:
  s_mov_b64 exec, s[28:29]
  s_cbranch_execz done
  v_add_nc_u32 v2, s2, v0
  v_mov_b32 v3, v1
  image_load v[4:7], v[2:3], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D unorm
  s_waitcnt vmcnt(0)
  v_mul_f32 v4, v4, v13
  v_mul_f32 v5, v5, v13
  v_mul_f32 v6, v6, v13
  v_add_f32 v4, v4, v10
  v_add_f32 v5, v5, v11
  v_add_f32 v6, v6, v12
  image_store v[4:7], v[2:3], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D unorm
done:
  s_endpgm
