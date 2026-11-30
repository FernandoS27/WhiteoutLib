// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

using System.ComponentModel;

namespace Whiteout;

/// <summary>
/// Hooks for the library's own tests, not API: a model's bytes parsed and
/// written again without a C# value in between, which the per-format
/// round-trip tests compare the value path with
/// (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P5.3).
/// </summary>
[EditorBrowsable(EditorBrowsableState.Never)]
public static class Testing
{
    /// <summary>MDX bytes through the C++ parser and writer alone; empty if the parse fails.</summary>
    public static byte[] MdxNativeRoundTrip(ReadOnlySpan<byte> bytes)
    {
        var p = Mdx.Internal.NativeMethods.whiteout_mdx_MdxParser_new();
        var m = Mdx.Internal.NativeMethods.whiteout_mdx_MdxParser_parse_buffer_format(
            p, bytes, (nuint)bytes.Length, 0);
        Mdx.Internal.NativeMethods.whiteout_mdx_MdxParser_delete(p);
        if (m == IntPtr.Zero) return System.Array.Empty<byte>();
        var w = Mdx.Internal.NativeMethods.whiteout_mdx_MdxWriter_new();
        try
        {
            return Mdx.Internal.NativeMethods
                .whiteout_mdx_MdxWriter_write_mdx_format_mdlFormat(w, m, 0, 0).ToManagedArray();
        }
        finally
        {
            Mdx.Internal.NativeMethods.whiteout_mdx_MdxWriter_delete(w);
            Mdx.Internal.NativeMethods.whiteout_mdx_MdxModel_delete(m);
        }
    }

    /// <summary>M3 bytes through the C++ parser and writer alone; empty if the parse fails.</summary>
    public static byte[] M3NativeRoundTrip(ReadOnlySpan<byte> bytes)
    {
        var p = M3.Internal.NativeMethods.whiteout_m3_M3Parser_new();
        var m = M3.Internal.NativeMethods.whiteout_m3_M3Parser_parse_buffer(p, bytes, (nuint)bytes.Length);
        M3.Internal.NativeMethods.whiteout_m3_M3Parser_delete(p);
        if (m == IntPtr.Zero) return System.Array.Empty<byte>();
        var w = M3.Internal.NativeMethods.whiteout_m3_M3Writer_new();
        try
        {
            return M3.Internal.NativeMethods.whiteout_m3_M3Writer_write_model(w, m).ToManagedArray();
        }
        finally
        {
            M3.Internal.NativeMethods.whiteout_m3_M3Writer_delete(w);
            M3.Internal.NativeMethods.whiteout_m3_M3Model_delete(m);
        }
    }
}
