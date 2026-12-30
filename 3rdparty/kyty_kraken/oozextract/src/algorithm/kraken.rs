use crate::algorithm::Algorithm;
use crate::decoder::pointer::{Pointer, PointerDest};
use crate::decoder::{pointer, Core};
use crate::ooz::error::{ErrorBuilder, ErrorContext, Res, ResultBuilder, WithContext};
use std::cell::RefCell;

// Kraken decompression happens in two phases, first one decodes
// all the literals and copy lengths using huffman and second
// phase runs the copy loop. This holds the tables needed by stage 2.
#[derive(Default)]
pub(crate) struct KrakenLzTable {
    // Stream of (literal, match) pairs. The flag u8 contains
    // the length of the match, the length of the literal and whether
    // to use a recent offset.
    cmd_stream: Pointer<{ PointerDest::SCRATCH }>,
    cmd_stream_size: usize,

    // Holds the actual distances in case we're not using a recent
    // offset.
    offs_stream: Vec<i32>,
    offs_stream_size: usize,

    // Holds the sequence of literals. All literal copying happens from
    // here.
    lit_stream: Pointer<{ PointerDest::SCRATCH }>,
    lit_stream_size: usize,

    // Holds the lengths that do not fit in the flag stream. Both literal
    // lengths and match length are stored in the same array.
    len_stream: Vec<i32>,
    len_stream_size: usize,
}

impl ErrorContext for KrakenLzTable {}

#[derive(Debug)]
pub(crate) struct Kraken;

thread_local! {
    static KRAKEN_TABLE: RefCell<KrakenLzTable> = RefCell::new(KrakenLzTable::default());
}

impl Algorithm for Kraken {
    fn process(
        &self,
        core: &mut Core,
        mode: usize,
        src: Pointer<{ PointerDest::INPUT }>,
        src_used: usize,
        dst_start: Pointer<{ PointerDest::OUTPUT }>,
        dst: Pointer<{ PointerDest::OUTPUT }>,
        dst_size: usize,
    ) -> Res<()> {
        KRAKEN_TABLE.with(|cell| {
            let mut lz = cell.borrow_mut();
            lz.assert_le(mode, 1)?;
            let offset = dst - dst_start;
            lz.read_lz_table(core, src, src + src_used, dst, dst_size, offset)?;
            if mode == 0 {
                lz.process_lz_runs::<true>(core, dst, dst_size, offset)
            } else {
                lz.process_lz_runs::<false>(core, dst, dst_size, offset)
            }
        })
    }
}

#[inline(always)]
unsafe fn add_literal_16(dst: *mut u8, lhs: *const u8, rhs: *const u8) {
    #[cfg(target_arch = "x86_64")]
    {
        use std::arch::x86_64::*;
        let l = _mm_loadu_si128(lhs.cast());
        let r = _mm_loadu_si128(rhs.cast());
        _mm_storeu_si128(dst.cast::<__m128i>(), _mm_add_epi8(l, r));
    }
    #[cfg(not(target_arch = "x86_64"))]
    {
        for j in 0..16 {
            *dst.add(j) = (*lhs.add(j)).wrapping_add(*rhs.add(j));
        }
    }
}

#[inline(always)]
unsafe fn add_literal_bytes(
    dst: *mut u8,
    lhs: *const u8,
    rhs: *const u8,
    len: usize,
    distance: usize,
    can_overcopy: bool,
) {
    if len <= 16 {
        if can_overcopy && distance >= len {
            add_literal_16(dst, lhs, rhs);
        } else {
            for i in 0..len {
                *dst.add(i) = (*lhs.add(i)).wrapping_add(*rhs.add(i));
            }
        }
        return;
    }
    if distance < len {
        for i in 0..len {
            *dst.add(i) = (*lhs.add(i)).wrapping_add(*rhs.add(i));
        }
        return;
    }
    let mut i = 0usize;
    while i + 16 < len {
        add_literal_16(dst.add(i), lhs.add(i), rhs.add(i));
        i += 16;
    }
    // One overlapping final 16-byte vector covers the tail without scalar bytes.
    let tail = len - 16;
    add_literal_16(dst.add(tail), lhs.add(tail), rhs.add(tail));
}

#[inline(always)]
unsafe fn copy_exact_nonoverlap(dst: *mut u8, src: *const u8, len: usize) {
    if len <= 64 {
        if len >= 16 {
            let mut i = 0usize;
            while i + 16 < len {
                let v = std::ptr::read_unaligned(src.add(i).cast::<u128>());
                std::ptr::write_unaligned(dst.add(i).cast::<u128>(), v);
                i += 16;
            }
            let tail = len - 16;
            let v = std::ptr::read_unaligned(src.add(tail).cast::<u128>());
            std::ptr::write_unaligned(dst.add(tail).cast::<u128>(), v);
        } else if len >= 8 {
            let a = std::ptr::read_unaligned(src.cast::<u64>());
            let b = std::ptr::read_unaligned(src.add(len - 8).cast::<u64>());
            std::ptr::write_unaligned(dst.cast::<u64>(), a);
            std::ptr::write_unaligned(dst.add(len - 8).cast::<u64>(), b);
        } else if len >= 4 {
            let a = std::ptr::read_unaligned(src.cast::<u32>());
            let b = std::ptr::read_unaligned(src.add(len - 4).cast::<u32>());
            std::ptr::write_unaligned(dst.cast::<u32>(), a);
            std::ptr::write_unaligned(dst.add(len - 4).cast::<u32>(), b);
        } else {
            for i in 0..len {
                *dst.add(i) = *src.add(i);
            }
        }
        return;
    }
    std::ptr::copy_nonoverlapping(src, dst, len);
}

#[inline(always)]
unsafe fn copy_match_nonoverlap(
    out: *mut u8,
    out_len: usize,
    dst_pos: usize,
    src_pos: usize,
    len: usize,
) {
    if len <= 16 {
        // Over 96% of Kraken matches are 2..16 bytes: one 16-byte vector copy.
        if src_pos + 16 <= out_len && dst_pos + 16 <= out_len {
            let v = std::ptr::read_unaligned(out.add(src_pos).cast::<u128>());
            std::ptr::write_unaligned(out.add(dst_pos).cast::<u128>(), v);
            return;
        }
        for i in 0..len {
            *out.add(dst_pos + i) = *out.add(src_pos + i);
        }
        return;
    }
    if len <= 64 {
        let rounded = (len + 15) & !15;
        if src_pos + rounded <= out_len && dst_pos + rounded <= out_len {
            let dst = out.add(dst_pos);
            let src = out.add(src_pos);
            let mut i = 0usize;
            while i < rounded {
                let v = std::ptr::read_unaligned(src.add(i).cast::<u128>());
                std::ptr::write_unaligned(dst.add(i).cast::<u128>(), v);
                i += 16;
            }
            return;
        }
        for i in 0..len {
            *out.add(dst_pos + i) = *out.add(src_pos + i);
        }
        return;
    }
    std::ptr::copy_nonoverlapping(out.add(src_pos), out.add(dst_pos), len);
}

#[inline(always)]
unsafe fn copy_lz_match(
    out: *mut u8,
    out_len: usize,
    dst_pos: usize,
    src_pos: usize,
    len: usize,
) {
    if len == 0 || src_pos == dst_pos {
        return;
    }
    if src_pos > dst_pos {
        std::ptr::copy(out.add(src_pos), out.add(dst_pos), len);
        return;
    }
    let distance = dst_pos - src_pos;
    if len <= distance {
        copy_match_nonoverlap(out, out_len, dst_pos, src_pos, len);
        return;
    }
    let first = distance;
    copy_match_nonoverlap(out, out_len, dst_pos, src_pos, first);
    let mut copied = first;
    while copied < len {
        let chunk = (len - copied).min(copied);
        copy_match_nonoverlap(out, out_len, dst_pos + copied, dst_pos, chunk);
        copied += chunk;
    }
}

impl KrakenLzTable {
    fn read_lz_table(
        &mut self,
        core: &mut Core,
        mut src: Pointer<{ PointerDest::INPUT }>,
        mut src_end: Pointer<{ PointerDest::INPUT }>,
        mut dst: Pointer<{ PointerDest::OUTPUT }>,
        dst_size: usize,
        offset: usize,
    ) -> Res<()> {
        let mut out;
        let mut decode_count = 0;
        let mut n;
        let mut packed_offs_stream;
        let mut packed_len_stream;
        let mut scratch = pointer::scratch(0);

        self.assert_le(13, src_end - src)?;

        if offset == 0 {
            core.copy_bytes(dst, src, 8).at(self)?;
            dst += 8;
            src += 8;
        }

        let flag = core.get_byte(src).at(self)? as usize;
        let mut excess_flag = false;
        let excess_stream_end = src_end;
        if flag & 0x80 != 0 {
            src += 1;
            self.assert_eq(flag & 0xc0, 0x80)
                .message(|_| format!("reserved flag set {:X}", flag))?;
            excess_flag = true;
            let mut excess_count = flag & 0x3F;
            if excess_count > 0x1F {
                excess_count += (core.get_byte(src).at(self)? as usize) * 0x20;
                src += 1;
            }
            let mut end = src_end;
            end -= excess_count;
            if end < src {
                self.raise::<()>("excess substream overlaps header".into())?;
            }
            src_end = end;
        }

        // Decode lit stream, bounded by dst_size
        out = scratch;
        n = core
            .decode_bytes(
                &mut out,
                src,
                src_end,
                &mut decode_count,
                dst_size,
                false,
                scratch,
            )
            .at(self)?;
        self.lit_stream = out;
        self.lit_stream_size = decode_count;
        src += n;
        scratch += decode_count;

        // Decode command stream, bounded by dst_size
        out = scratch;
        n = core
            .decode_bytes(
                &mut out,
                src,
                src_end,
                &mut decode_count,
                dst_size,
                false,
                scratch,
            )
            .at(self)?;
        src += n;
        self.cmd_stream = out;
        self.cmd_stream_size = decode_count;
        scratch += decode_count;

        // Check if to decode the multistuff crap
        self.assert_le(3, src_end - src)?;

        let mut offs_scaling = 0;
        let mut packed_offs_stream_extra = None;

        let mut offs_stream_size = 0;
        if (core.get_byte(src).at(self)? as usize) & 0x80 != 0 {
            // uses the mode where distances are coded with 2 tables
            // no test coverage for this branch.
            offs_scaling = i32::from(core.get_byte(src).at(self)?) - 127;
            src += 1;

            packed_offs_stream = scratch;
            n = core
                .decode_bytes(
                    &mut packed_offs_stream,
                    src,
                    src_end,
                    &mut offs_stream_size,
                    self.cmd_stream_size,
                    false,
                    scratch,
                )
                .at(self)?;
            src += n;
            scratch += offs_stream_size;

            if offs_scaling != 1 {
                packed_offs_stream_extra = Some(scratch);
                n = core
                    .decode_bytes(
                        packed_offs_stream_extra
                            .as_mut()
                            .expect("value assigned just above"),
                        src,
                        src_end,
                        &mut decode_count,
                        offs_stream_size,
                        false,
                        scratch,
                    )
                    .at(self)?;
                self.assert_eq(decode_count, offs_stream_size)?;
                src += n;
                scratch += decode_count;
            }
        } else {
            // Decode packed offset stream, it's bounded by the command length.
            packed_offs_stream = scratch;
            n = core
                .decode_bytes(
                    &mut packed_offs_stream,
                    src,
                    src_end,
                    &mut offs_stream_size,
                    self.cmd_stream_size,
                    false,
                    scratch,
                )
                .at(self)?;
            src += n;
            scratch += offs_stream_size;
        }

        // Decode packed litlen stream. It's bounded by 1/4 of dst_size.
        packed_len_stream = scratch;
        let mut len_stream_size = 0;
        n = core
            .decode_bytes(
                &mut packed_len_stream,
                src,
                src_end,
                &mut len_stream_size,
                dst_size >> 2,
                false,
                scratch,
            )
            .at(self)?;
        src += n;
        scratch += len_stream_size;

        // Keep padded arrays so the copy loop can read one offset/length entry
        // past the declared stream end without a per-command bounds branch. A
        // malformed stream still fails the end-of-chunk count validation and is
        // protected by the output range checks; valid streams only touch the
        // declared prefix.
        self.offs_stream_size = offs_stream_size;
        self.len_stream_size = len_stream_size;
        let offs_safe = offs_stream_size.max(self.cmd_stream_size + 1);
        if self.offs_stream.len() < offs_safe {
            self.offs_stream.resize(offs_safe, 0);
        }
        if offs_stream_size < self.offs_stream.len() {
            self.offs_stream[offs_stream_size] = 0;
        }
        let len_safe = len_stream_size.max(self.cmd_stream_size.saturating_mul(2) + 2);
        if self.len_stream.len() < len_safe {
            self.len_stream.resize(len_safe, 0);
        }

        if let Some(extra) = packed_offs_stream_extra {
            core.unpack_offsets(
                src,
                src_end,
                excess_stream_end,
                packed_offs_stream,
                extra,
                offs_scaling,
                packed_len_stream,
                &mut self.offs_stream[..offs_stream_size],
                &mut self.len_stream[..len_stream_size],
                excess_flag,
            )
            .at(self)?
        } else {
            core.unpack_offsets(
                src,
                src_end,
                excess_stream_end,
                packed_offs_stream,
                pointer::null(),
                offs_scaling,
                packed_len_stream,
                &mut self.offs_stream[..offs_stream_size],
                &mut self.len_stream[..len_stream_size],
                excess_flag,
            )
            .at(self)?
        }

        Ok(())
    }

    #[inline(never)]
    fn process_lz_runs<const MODE_0: bool>(
        &mut self,
        core: &mut Core,
        mut dst: Pointer<{ PointerDest::OUTPUT }>,
        dst_size: usize,
        offset: usize,
    ) -> Res<()> {
        let dst_start = dst.index;
        let dst_end = dst_start + dst_size;
        // When the caller only needs a prefix, stop the copy phase once it is valid.
        // Phase 1 still decodes the full command/literal tables because the bitstreams
        // are stored whole; skipping the copy loop saves most of the match/copy work.
        let stop_end = core.stop.min(dst_end);
        let partial = stop_end < dst_end;
        if offset == 0 {
            dst.index += 8;
        }
        let dst = dst.index;
        if partial && dst >= stop_end {
            return Ok(());
        }
        let out_len = core.output.len();
        let scratch_len = core.scratch.len();
        let cmd_len = self.cmd_stream_size;
        let cmd_start = self.cmd_stream.index;
        let lit_len = self.lit_stream_size;
        let lit_start = self.lit_stream.index;
        if cmd_start > scratch_len || cmd_len > scratch_len - cmd_start ||
            lit_start > scratch_len || lit_len > scratch_len - lit_start ||
            dst > out_len || dst_end > out_len || dst > dst_end {
            Err(ErrorBuilder::default())?;
        }
        let out_ptr = core.output.as_mut_ptr();
        let scratch_ptr = core.scratch.as_ptr();
        let cmd_ptr = unsafe { scratch_ptr.add(cmd_start) };
        let mut cmd_pos = 0usize;
        let mut len_pos = 0usize;
        let len_stream = &self.len_stream;
        let len_len = self.len_stream_size;
        let len_ptr = len_stream.as_ptr();
        let offs_stream = &self.offs_stream;
        let offs_len = self.offs_stream_size;
        let offs_ptr = offs_stream.as_ptr();
        let mut offs_pos = 0usize;
        let mut lit_pos = 0usize;
        let mut dst_pos = dst;
        let mut recent_offs = [0i32; 7];
        recent_offs[3] = -8;
        recent_offs[4] = -8;
        recent_offs[5] = -8;
        let mut last_offset: i32 = -8;

        while cmd_pos < cmd_len {
            let f = unsafe { *cmd_ptr.add(cmd_pos) } as usize;
            cmd_pos += 1;
            let mut litlen = f & 3;
            let offs_index = f >> 6;
            let match_nibble = (f >> 2) & 0xF;

            if litlen == 3 {
                litlen = unsafe { *len_ptr.add(len_pos) } as usize;
                len_pos += 1;
            }
            let matchlen = if match_nibble != 15 {
                match_nibble + 2
            } else {
                let v = unsafe { *len_ptr.add(len_pos) };
                len_pos += 1;
                14 + v as usize
            };

            // Validate the output range, source range and (MODE_0) literal
            // history in one branch. lit_pos <= lit_len and dst_pos <= dst_end
            // are invariants from the previous iteration; unpack_offsets makes
            // length entries non-negative and the arrays are padded, so a read
            // just past a malformed stream stays in memory.
            let total = litlen + matchlen;
            recent_offs[6] = unsafe { *offs_ptr.add(offs_pos) };
            let lit_last_offset = last_offset;
            let new_offset = recent_offs[offs_index + 3];
            let copy_dst = dst_pos + litlen;
            let copyfrom_signed = copy_dst as isize + new_offset as isize;
            let rhs_pos = (dst_pos as isize + lit_last_offset as isize) as usize;
            let bad = (litlen > lit_len - lit_pos)
                | (total > dst_end - dst_pos)
                | ((copyfrom_signed as usize) > out_len.wrapping_sub(matchlen))
                | (MODE_0 & (rhs_pos > out_len.wrapping_sub(litlen)));
            if bad {
                Err(ErrorBuilder::default())?;
            }
            {
                let src_slice = &recent_offs[offs_index..offs_index + 3];
                let (a, b, c) = (src_slice[0], src_slice[1], src_slice[2]);
                recent_offs[offs_index + 1] = a;
                recent_offs[offs_index + 2] = b;
                recent_offs[offs_index + 3] = c;
            }
            recent_offs[3] = new_offset;
            last_offset = new_offset;
            if offs_index == 3 {
                offs_pos += 1;
            }

            let lit_ptr = unsafe { scratch_ptr.add(lit_start + lit_pos) };
            let dest_ptr = unsafe { out_ptr.add(dst_pos) };
            let can_overcopy = dst_pos + 16 <= out_len &&
                lit_start + lit_pos + 16 <= scratch_len;
            if MODE_0 {
                unsafe {
                    add_literal_bytes(
                        dest_ptr,
                        lit_ptr,
                        out_ptr.add(rhs_pos),
                        litlen,
                        dst_pos.abs_diff(rhs_pos),
                        can_overcopy,
                    );
                }
            } else if litlen != 0 {
                unsafe {
                    if litlen <= 16 && can_overcopy {
                        // Overcopy ahead; the following match and commands overwrite
                        // it before it can be observed as output history.
                        let v = std::ptr::read_unaligned(lit_ptr.cast::<u128>());
                        std::ptr::write_unaligned(dest_ptr.cast::<u128>(), v);
                    } else if litlen <= 16 {
                        for i in 0..litlen {
                            *dest_ptr.add(i) = *lit_ptr.add(i);
                        }
                    } else {
                        copy_exact_nonoverlap(dest_ptr, lit_ptr, litlen);
                    }
                }
            }
            lit_pos += litlen;
            let copyfrom = copyfrom_signed as usize;
            if matchlen <= 16
                && copyfrom <= copy_dst
                && copy_dst - copyfrom >= matchlen
                && copyfrom + 16 <= out_len
                && copy_dst + 16 <= out_len
            {
                // Almost all matches are short non-overlapping copies; keep this
                // common case inline and leave overlapping/long/end cases to the
                // general copy routine.
                unsafe {
                    let v = std::ptr::read_unaligned(out_ptr.add(copyfrom).cast::<u128>());
                    std::ptr::write_unaligned(out_ptr.add(copy_dst).cast::<u128>(), v);
                }
            } else {
                unsafe {
                    copy_lz_match(out_ptr, out_len, copy_dst, copyfrom, matchlen);
                }
            }
            dst_pos = copy_dst + matchlen;
            if partial && dst_pos >= stop_end {
                return Ok(());
            }
        }

        if offs_pos != offs_len || len_pos != len_len || lit_pos > lit_len ||
            dst_pos > dst_end {
            Err(ErrorBuilder::default())?;
        }
        let final_len = dst_end - dst_pos;
        if final_len != lit_len - lit_pos {
            Err(ErrorBuilder::default())?;
        }
        if final_len != 0 {
            let lit_ptr = unsafe { scratch_ptr.add(lit_start + lit_pos) };
            let dest_ptr = unsafe { out_ptr.add(dst_pos) };
            if MODE_0 {
                let rhs_pos = dst_pos as isize + last_offset as isize;
                if rhs_pos < 0 || (rhs_pos as usize) > out_len ||
                    final_len > out_len - rhs_pos as usize {
                    Err(ErrorBuilder::default())?;
                }
                let rhs_pos = rhs_pos as usize;
                let can_overcopy = dst_pos + 16 <= out_len &&
                    lit_start + lit_pos + 16 <= scratch_len;
                unsafe {
                    add_literal_bytes(
                        dest_ptr,
                        lit_ptr,
                        out_ptr.add(rhs_pos),
                        final_len,
                        dst_pos.abs_diff(rhs_pos),
                        can_overcopy,
                    );
                }
            } else {
                unsafe {
                    copy_exact_nonoverlap(dest_ptr, lit_ptr, final_len);
                }
            }
        }
        Ok(())
    }
}
