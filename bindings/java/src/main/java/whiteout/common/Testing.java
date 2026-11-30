// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
package whiteout.common;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import whiteout.common.internal.NativeCommon;

/**
 * Hooks for the library's own tests, not API: a model's bytes parsed and
 * written again without a Java value in between, which the per-format
 * round-trip tests compare the value path with
 * (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P5.3).
 */
public final class Testing {
    private Testing() {}

    /** MDX bytes through the C++ parser and writer alone; empty if the parse fails. */
    public static byte[] mdxNativeRoundTrip(byte[] bytes) {
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment buf = arena.allocateFrom(ValueLayout.JAVA_BYTE, bytes);
            MemorySegment p = (MemorySegment) NativeCommon.invokeNative(whiteout.mdx.internal.Native.whiteout_mdx_MdxParser_new);
            MemorySegment m = (MemorySegment) NativeCommon.invokeNative(
                whiteout.mdx.internal.Native.whiteout_mdx_MdxParser_parse_buffer_format, p, buf, (long) bytes.length, 0);
            NativeCommon.invokeNative(whiteout.mdx.internal.Native.whiteout_mdx_MdxParser_delete, p);
            if (m == null || m.equals(MemorySegment.NULL)) return new byte[0];
            MemorySegment w = (MemorySegment) NativeCommon.invokeNative(whiteout.mdx.internal.Native.whiteout_mdx_MdxWriter_new);
            try {
                return NativeCommon.takeBytes((MemorySegment) NativeCommon.invokeNative(
                    whiteout.mdx.internal.Native.whiteout_mdx_MdxWriter_write_mdx_format_mdlFormat, arena, w, m, 0, 0));
            } finally {
                NativeCommon.invokeNative(whiteout.mdx.internal.Native.whiteout_mdx_MdxWriter_delete, w);
                NativeCommon.invokeNative(whiteout.mdx.internal.Native.whiteout_mdx_MdxModel_delete, m);
            }
        }
    }

    /** M3 bytes through the C++ parser and writer alone; empty if the parse fails. */
    public static byte[] m3NativeRoundTrip(byte[] bytes) {
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment buf = arena.allocateFrom(ValueLayout.JAVA_BYTE, bytes);
            MemorySegment p = (MemorySegment) NativeCommon.invokeNative(whiteout.m3.internal.Native.whiteout_m3_M3Parser_new);
            MemorySegment m = (MemorySegment) NativeCommon.invokeNative(
                whiteout.m3.internal.Native.whiteout_m3_M3Parser_parse_buffer, p, buf, (long) bytes.length);
            NativeCommon.invokeNative(whiteout.m3.internal.Native.whiteout_m3_M3Parser_delete, p);
            if (m == null || m.equals(MemorySegment.NULL)) return new byte[0];
            MemorySegment w = (MemorySegment) NativeCommon.invokeNative(whiteout.m3.internal.Native.whiteout_m3_M3Writer_new);
            try {
                return NativeCommon.takeBytes((MemorySegment) NativeCommon.invokeNative(
                    whiteout.m3.internal.Native.whiteout_m3_M3Writer_write_model, arena, w, m));
            } finally {
                NativeCommon.invokeNative(whiteout.m3.internal.Native.whiteout_m3_M3Writer_delete, w);
                NativeCommon.invokeNative(whiteout.m3.internal.Native.whiteout_m3_M3Model_delete, m);
            }
        }
    }
}
