// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// Bytes parsed to a value and written again must be the bytes C++ writes with
// no value in between (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P5.3, per format):
// a field the value drops, or a conversion that rounds, shows here.
//
// The corpus files run when they are on disk (WHITEOUT_CORPUS, default the
// checkout's `Corpus`) and are skipped otherwise.
package whiteout.data;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import org.junit.jupiter.api.Test;
import whiteout.common.Testing;

class FormatsTest {
    private static byte[] mdxThroughValue(byte[] bytes) {
        try (whiteout.mdx.Parser p = new whiteout.mdx.Parser();
             whiteout.mdx.Writer w = new whiteout.mdx.Writer()) {
            whiteout.mdx.Model model = p.parse(bytes, whiteout.mdx.MDLXFormat.MDX);
            return w.write(model, whiteout.mdx.MDLXFormat.MDX, whiteout.mdx.MdlFormat.WarcraftIII);
        }
    }

    private static byte[] m3ThroughValue(byte[] bytes) {
        try (whiteout.m3.Parser p = new whiteout.m3.Parser();
             whiteout.m3.Writer w = new whiteout.m3.Writer()) {
            return w.write(p.parse(bytes));
        }
    }

    private static Path corpus(String rel) {
        String root = System.getenv("WHITEOUT_CORPUS");
        return (root != null ? Path.of(root) : Path.of("..", "..", "Corpus")).resolve(rel);
    }

    @Test
    void aBuiltMdxModelWritesTheSameThroughAValue() {
        whiteout.mdx.Model model = new whiteout.mdx.Model();
        model.setModelName("Built");
        whiteout.mdx.Sequence seq = new whiteout.mdx.Sequence();
        seq.setName("Stand");
        seq.setIntervalEnd(1000);
        model.setSequences(new ArrayList<>(List.of(seq)));
        whiteout.mdx.Bone bone = new whiteout.mdx.Bone();
        bone.getNode().setName("Root");
        bone.getNode().setFlags(whiteout.mdx.NodeFlag.Bone);
        model.setBones(new ArrayList<>(List.of(bone)));
        model.setPivotPoints(new float[] {0f, 0f, 0f});
        byte[] bytes;
        try (whiteout.mdx.Writer w = new whiteout.mdx.Writer()) {
            bytes = w.write(model, whiteout.mdx.MDLXFormat.MDX, whiteout.mdx.MdlFormat.WarcraftIII);
        }
        assertArrayEquals(Testing.mdxNativeRoundTrip(bytes), mdxThroughValue(bytes));
    }

    @Test
    void aBuiltM3ModelWritesTheSameThroughAValue() {
        whiteout.m3.Model model = new whiteout.m3.Model();
        model.setName("Built");
        model.setBones(new ArrayList<>(List.of(new whiteout.m3.Bone())));
        byte[] bytes;
        try (whiteout.m3.Writer w = new whiteout.m3.Writer()) {
            bytes = w.write(model);
        }
        assertArrayEquals(Testing.m3NativeRoundTrip(bytes), m3ThroughValue(bytes));
    }

    @Test
    void corpusFilesWriteTheSameThroughAValue() throws Exception {
        String[][] files = {
            {"mdx", "MDL/WoWTest/lorthemar.mdx"},
            {"m3", "Conversions/Arthas/arthas/Assets/arthas.m3"},
            {"m3", "Conversions/footman_other/footman/Assets/footman.m3"},
        };
        for (String[] f : files) {
            Path path = corpus(f[1]);
            if (!Files.isRegularFile(path)) continue;   // corpus not on disk
            byte[] bytes = Files.readAllBytes(path);
            boolean mdx = f[0].equals("mdx");
            byte[] want = mdx ? Testing.mdxNativeRoundTrip(bytes) : Testing.m3NativeRoundTrip(bytes);
            assertTrue(want.length > 0, f[1] + ": the native round trip produced nothing");
            byte[] got = mdx ? mdxThroughValue(bytes) : m3ThroughValue(bytes);
            assertArrayEquals(want, got, f[1] + ": the value path wrote different bytes");
        }
    }
}
