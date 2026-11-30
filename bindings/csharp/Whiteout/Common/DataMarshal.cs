// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

using System.Runtime.InteropServices;

namespace Whiteout.Common;

/// <summary>
/// What the generated data classes share (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md
/// P5): copying runs of numbers out of the library, strings by the rule every
/// binding follows (a string ends at its first NUL), and comparing fields that
/// hold arrays and lists by value.
/// </summary>
internal static class DataMarshal
{
    /// <summary>`count` elements copied out of `ptr`; empty for a null `ptr`.</summary>
    public static unsafe T[] ReadArray<T>(IntPtr ptr, nuint count) where T : unmanaged
    {
        if (ptr == IntPtr.Zero || count == 0) return System.Array.Empty<T>();
        return new ReadOnlySpan<T>((void*)ptr, checked((int)count)).ToArray();
    }

    /// <summary>A native string, up to its first NUL.</summary>
    public static string TakeString(NativeCString s) => CutNul(s.ToManagedString());

    /// <summary>`s` up to its first NUL, as the library reads a `const char*`.</summary>
    public static string CutNul(string? s)
    {
        if (string.IsNullOrEmpty(s)) return string.Empty;
        int nul = s.IndexOf('\0');
        return nul < 0 ? s : s[..nul];
    }
}

/// <summary>Value equality of data-class fields that hold arrays or lists.</summary>
public static class DataEquality
{
    public static bool Same<T>(T[]? a, T[]? b) =>
        ReferenceEquals(a, b) || (a is not null && b is not null
            && ((ReadOnlySpan<T>)a).SequenceEqual(b, EqualityComparer<T>.Default));

    public static bool Same<T>(T[,]? a, T[,]? b)
    {
        if (ReferenceEquals(a, b)) return true;
        if (a is null || b is null || a.GetLength(0) != b.GetLength(0) || a.GetLength(1) != b.GetLength(1))
            return false;
        var cmp = EqualityComparer<T>.Default;
        for (int i = 0; i < a.GetLength(0); i++)
            for (int j = 0; j < a.GetLength(1); j++)
                if (!cmp.Equals(a[i, j], b[i, j])) return false;
        return true;
    }

    public static bool Same<T>(List<T>? a, List<T>? b) =>
        ReferenceEquals(a, b) || (a is not null && b is not null && a.SequenceEqual(b));

    public static bool Same<T>(List<T[]>? a, List<T[]>? b)
    {
        if (ReferenceEquals(a, b)) return true;
        if (a is null || b is null || a.Count != b.Count) return false;
        for (int i = 0; i < a.Count; i++)
            if (!Same(a[i], b[i])) return false;
        return true;
    }

    public static bool Same<T>(List<List<T>>? a, List<List<T>>? b)
    {
        if (ReferenceEquals(a, b)) return true;
        if (a is null || b is null || a.Count != b.Count) return false;
        for (int i = 0; i < a.Count; i++)
            if (!Same(a[i], b[i])) return false;
        return true;
    }
}
