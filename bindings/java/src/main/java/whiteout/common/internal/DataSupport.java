// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
package whiteout.common.internal;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.function.IntFunction;

/**
 * What the generated data classes share (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md
 * P5): copying runs of numbers out of the library, strings by the rule every
 * binding follows (a string ends at its first NUL), and building arrays and
 * lists element by element.
 */
public final class DataSupport {
    private DataSupport() {}

    // Element readers; they call the library with invokeExact, which throws
    // Throwable, so each helper rethrows it unchecked.
    public interface At<T> { T at(int i) throws Throwable; }
    public interface FloatAt { float at(int i) throws Throwable; }
    public interface DoubleAt { double at(int i) throws Throwable; }
    public interface ByteAt { byte at(int i) throws Throwable; }
    public interface ShortAt { short at(int i) throws Throwable; }
    public interface IntAt { int at(int i) throws Throwable; }
    public interface LongAt { long at(int i) throws Throwable; }
    public interface BoolAt { boolean at(int i) throws Throwable; }
    public interface FloatAt2 { float at(int r, int c) throws Throwable; }

    /** {@code t} as an unchecked exception, for a generated method to throw. */
    public static RuntimeException rethrow(Throwable t) {
        if (t instanceof RuntimeException r) return r;
        if (t instanceof Error e) throw e;
        return new RuntimeException(t);
    }

    /** A native string, up to its first NUL; frees it. */
    public static String takeString(MemorySegment s) {
        return cutNul(NativeCommon.takeString(s));
    }

    /** {@code s} up to its first NUL, as the library reads a {@code const char*}. */
    public static String cutNul(String s) {
        if (s == null) return "";
        int nul = s.indexOf('\0');
        return nul < 0 ? s : s.substring(0, nul);
    }

    /** {@code s} as a NUL-terminated UTF-8 string in {@code arena}. */
    public static MemorySegment cString(Arena arena, String s) {
        byte[] utf = cutNul(s).getBytes(StandardCharsets.UTF_8);
        MemorySegment seg = arena.allocate(utf.length + 1L);
        MemorySegment.copy(utf, 0, seg, ValueLayout.JAVA_BYTE, 0, utf.length);
        seg.set(ValueLayout.JAVA_BYTE, utf.length, (byte) 0);
        return seg;
    }

    private static MemorySegment run(MemorySegment p, long count, long size) {
        return (p == null || p.equals(MemorySegment.NULL) || count <= 0) ? null : p.reinterpret(count * size);
    }

    public static float[] readFloats(MemorySegment p, long n) {
        MemorySegment s = run(p, n, 4);
        return s == null ? new float[0] : s.toArray(ValueLayout.JAVA_FLOAT);
    }

    public static double[] readDoubles(MemorySegment p, long n) {
        MemorySegment s = run(p, n, 8);
        return s == null ? new double[0] : s.toArray(ValueLayout.JAVA_DOUBLE);
    }

    public static byte[] readBytes(MemorySegment p, long n) {
        MemorySegment s = run(p, n, 1);
        return s == null ? new byte[0] : s.toArray(ValueLayout.JAVA_BYTE);
    }

    public static short[] readShorts(MemorySegment p, long n) {
        MemorySegment s = run(p, n, 2);
        return s == null ? new short[0] : s.toArray(ValueLayout.JAVA_SHORT);
    }

    public static int[] readInts(MemorySegment p, long n) {
        MemorySegment s = run(p, n, 4);
        return s == null ? new int[0] : s.toArray(ValueLayout.JAVA_INT);
    }

    public static long[] readLongs(MemorySegment p, long n) {
        MemorySegment s = run(p, n, 8);
        return s == null ? new long[0] : s.toArray(ValueLayout.JAVA_LONG);
    }

    public static <T> List<T> list(int n, At<T> at) {
        List<T> out = new ArrayList<>(n);
        try {
            for (int i = 0; i < n; i++) out.add(at.at(i));
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    public static <T> T[] objects(int n, IntFunction<T[]> make, At<T> at) {
        T[] out = make.apply(n);
        try {
            for (int i = 0; i < n; i++) out[i] = at.at(i);
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    public static float[] floats(int n, FloatAt at) {
        float[] out = new float[n];
        try {
            for (int i = 0; i < n; i++) out[i] = at.at(i);
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    public static double[] doubles(int n, DoubleAt at) {
        double[] out = new double[n];
        try {
            for (int i = 0; i < n; i++) out[i] = at.at(i);
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    public static byte[] bytes(int n, ByteAt at) {
        byte[] out = new byte[n];
        try {
            for (int i = 0; i < n; i++) out[i] = at.at(i);
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    public static short[] shorts(int n, ShortAt at) {
        short[] out = new short[n];
        try {
            for (int i = 0; i < n; i++) out[i] = at.at(i);
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    public static int[] ints(int n, IntAt at) {
        int[] out = new int[n];
        try {
            for (int i = 0; i < n; i++) out[i] = at.at(i);
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    public static long[] longs(int n, LongAt at) {
        long[] out = new long[n];
        try {
            for (int i = 0; i < n; i++) out[i] = at.at(i);
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    public static boolean[] booleans(int n, BoolAt at) {
        boolean[] out = new boolean[n];
        try {
            for (int i = 0; i < n; i++) out[i] = at.at(i);
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    public static float[][] grid(int rows, int cols, FloatAt2 at) {
        float[][] out = new float[rows][cols];
        try {
            for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++) out[r][c] = at.at(r, c);
        } catch (Throwable t) {
            throw rethrow(t);
        }
        return out;
    }

    /** A field as {@code toString} shows it: arrays by content. */
    public static String show(Object v) {
        if (v instanceof Object[] a) return java.util.Arrays.deepToString(a);
        if (v instanceof float[] a) return java.util.Arrays.toString(a);
        if (v instanceof double[] a) return java.util.Arrays.toString(a);
        if (v instanceof byte[] a) return java.util.Arrays.toString(a);
        if (v instanceof short[] a) return java.util.Arrays.toString(a);
        if (v instanceof int[] a) return java.util.Arrays.toString(a);
        if (v instanceof long[] a) return java.util.Arrays.toString(a);
        if (v instanceof boolean[] a) return java.util.Arrays.toString(a);
        return String.valueOf(v);
    }
}
