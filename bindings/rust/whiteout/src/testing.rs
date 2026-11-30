// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

//! Hooks for the crate's own tests, not API: the bytes of a model parsed and
//! written again without a Rust value in between, which the per-format
//! round-trip tests compare the value path with (redesign plan P5.3).

use crate::support::Bytes;

/// MDX bytes through the C++ parser and writer alone; empty if the parse
/// fails.
pub fn mdx_native_round_trip(bytes: &[u8]) -> Vec<u8> {
    use crate::mdx::ffi;
    // SAFETY: each handle is made, used and freed here; `bytes` outlives the
    // parse, which copies out of it.
    unsafe {
        let p = ffi::whiteout_mdx_MdxParser_new();
        let m = ffi::whiteout_mdx_MdxParser_parse_buffer_format(p, bytes.as_ptr(), bytes.len(), 0);
        ffi::whiteout_mdx_MdxParser_delete(p);
        if m.is_null() {
            return Vec::new();
        }
        let w = ffi::whiteout_mdx_MdxWriter_new();
        let raw = ffi::whiteout_mdx_MdxWriter_write_mdx_format_mdlFormat(w, m, 0, 0);
        let out = Bytes::from_raw(raw).map(|b| b.to_vec()).unwrap_or_default();
        ffi::whiteout_mdx_MdxWriter_delete(w);
        ffi::whiteout_mdx_MdxModel_delete(m);
        out
    }
}

/// M3 bytes through the C++ parser and writer alone; empty if the parse
/// fails.
pub fn m3_native_round_trip(bytes: &[u8]) -> Vec<u8> {
    use crate::m3::ffi;
    // SAFETY: as above.
    unsafe {
        let p = ffi::whiteout_m3_M3Parser_new();
        let m = ffi::whiteout_m3_M3Parser_parse_buffer(p, bytes.as_ptr(), bytes.len());
        ffi::whiteout_m3_M3Parser_delete(p);
        if m.is_null() {
            return Vec::new();
        }
        let w = ffi::whiteout_m3_M3Writer_new();
        let out = Bytes::from_raw(ffi::whiteout_m3_M3Writer_write_model(w, m))
            .map(|b| b.to_vec())
            .unwrap_or_default();
        ffi::whiteout_m3_M3Writer_delete(w);
        ffi::whiteout_m3_M3Model_delete(m);
        out
    }
}
