// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// MndxCatalog / MndxRecord / MndxInfo against the committed synthetic MNDX root,
// tests/data/mndx/synthetic_mndx.mndx (no Blizzard data; generator:
// sc2-arcade-watcher/sc2-file-format-docs@90728945aeb89f76413a93c4001bef4acf8d2c1b
// scripts/mndx_fixture_gen.py). It has no ENCODING table, so every eKey is zero.
package whiteout.casc;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.List;
import org.junit.jupiter.api.Test;

class MndxCatalogTest {
    private static byte[] root() throws IOException {
        // Gradle and Maven run from bindings/java; walk up to the repository root.
        Path dir = Path.of("").toAbsolutePath();
        while (dir != null && !Files.exists(dir.resolve("tests/data/mndx/synthetic_mndx.mndx"))) {
            dir = dir.getParent();
        }
        if (dir == null) {
            throw new IOException("synthetic_mndx.mndx not found above " + Path.of("").toAbsolutePath());
        }
        byte[] data = Files.readAllBytes(dir.resolve("tests/data/mndx/synthetic_mndx.mndx"));
        assertEquals(11832, data.length);
        return data;
    }

    private static byte[] keyFor(int k) {
        byte[] key = new byte[16];
        for (int i = 0; i < key.length; i++) {
            key[i] = (byte) ((k * 17 + i) & 0xFF);
        }
        return key;
    }

    private static byte[] garbage() {
        byte[] g = new byte[64];
        Arrays.fill(g, (byte) 0xAB);
        return g;
    }

    @Test
    void infoReportsHeaderAndCounts() throws IOException {
        try (MndxCatalog cat = MndxCatalog.open(root(), new byte[0]).orElseThrow()) {
            MndxInfo info = cat.info();
            assertEquals(2, info.headerVersion());
            assertEquals(1, info.buildId());
            assertEquals(1, info.buildId2());
            assertEquals(2, info.packageCount());
            assertEquals(2, info.recordCount());
        }
    }

    @Test
    void packagesAndNoEncoding() throws IOException {
        try (MndxCatalog cat = MndxCatalog.open(root(), new byte[0]).orElseThrow()) {
            assertEquals(List.of("pkg/core.mod", "pkg/core.mod/base.data"), cat.packages());
            assertFalse(cat.hasEncoding());
        }
    }

    @Test
    void recordsCarryTheFixtureValues() throws IOException {
        try (MndxCatalog cat = MndxCatalog.open(root(), new byte[0]).orElseThrow()) {
            List<MndxRecord> records = cat.records();
            assertEquals(2, records.size());
            MndxRecord a = records.get(0);
            MndxRecord readme = records.get(1);

            assertEquals("pkg/core.mod/base.data/gamedata/a.xml", a.path());
            assertEquals("gamedata/a.xml", a.path().substring(a.nameOffset()));
            assertEquals(1, a.packageIndex());
            assertEquals(3, a.tier());
            assertEquals(100, a.size());
            assertEquals(0, a.group());
            assertArrayEquals(keyFor(1), a.cKey());
            assertArrayEquals(new byte[16], a.eKey());

            assertEquals("pkg/core.mod/readme.txt", readme.path());
            assertEquals("readme.txt", readme.path().substring(readme.nameOffset()));
            assertEquals(0, readme.packageIndex());
            assertEquals(0, readme.tier());
            assertEquals(7, readme.size());
            assertEquals(1, readme.group());
            assertArrayEquals(keyFor(2), readme.cKey());
            assertArrayEquals(new byte[16], readme.eKey());
        }
    }

    @Test
    void originalNamesKeepTheirCase() throws IOException {
        try (MndxCatalog cat = MndxCatalog.open(root(), new byte[0]).orElseThrow()) {
            assertEquals(
                List.of("pkg/core.mod/base.data/GameData/A.xml", "pkg/core.mod/ReadMe.TXT"),
                cat.originalNames());
        }
    }

    @Test
    void findPackageIgnoresCaseAndSeparator() throws IOException {
        try (MndxCatalog cat = MndxCatalog.open(root(), new byte[0]).orElseThrow()) {
            assertEquals(0, cat.findPackage("pkg/core.mod"));
            assertEquals(1, cat.findPackage("PKG\\Core.Mod\\Base.Data"));
            assertNull(cat.findPackage("pkg/missing.mod"));
        }
    }

    @Test
    void findInPackageIsPackageScoped() throws IOException {
        try (MndxCatalog cat = MndxCatalog.open(root(), new byte[0]).orElseThrow()) {
            assertEquals(0, cat.findInPackage(1, "gamedata/a.xml"));
            assertEquals(1, cat.findInPackage(0, "readme.txt"));
            // No fallback to other or enclosing packages.
            assertNull(cat.findInPackage(0, "gamedata/a.xml"));
            assertNull(cat.findInPackage(1, "readme.txt"));
            assertNull(cat.findInPackage(0, "missing.txt"));
        }
    }

    @Test
    void findByPackageListFirstPackageInListOrderWins() throws IOException {
        try (MndxCatalog cat = MndxCatalog.open(root(), new byte[0]).orElseThrow()) {
            assertEquals(0, cat.findByPackageList(new int[] {0, 1}, "gamedata/a.xml"));
            assertEquals(1, cat.findByPackageList(new int[] {1, 0}, "readme.txt"));
            assertNull(cat.findByPackageList(new int[] {1}, "readme.txt"));
        }
    }

    @Test
    void malformedInputIsRejected() throws IOException {
        byte[] data = root();
        assertTrue(MndxCatalog.open(garbage(), new byte[0]).isEmpty());
        assertTrue(MndxCatalog.open(new byte[0], new byte[0]).isEmpty());
        assertTrue(MndxCatalog.open(Arrays.copyOf(data, 200), new byte[0]).isEmpty());
        assertTrue(MndxCatalog.open(data, garbage()).isEmpty());
    }
}
