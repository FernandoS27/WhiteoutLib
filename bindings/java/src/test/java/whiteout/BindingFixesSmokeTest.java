// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

package whiteout;

import java.util.Optional;

import whiteout.casc.Storage;
import whiteout.mdx.Bone;
import whiteout.mdx.Parser;
import whiteout.textures.Channel;
import whiteout.textures.JpegWriter;
import whiteout.textures.PixelFormat;
import whiteout.textures.Texture;
import whiteout.utils.BlizzardGame;
import whiteout.utils.BlizzardGameFinder;
import whiteout.utils.BlizzardGameInfo;
import whiteout.utils.BlizzardGameInfoList;

/**
 * Calls that used to pass the wrong arguments to the C ABI, or to crash the
 * JVM (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P1.2 and P1.3).
 */
public final class BindingFixesSmokeTest {
    private BindingFixesSmokeTest() {}

    private static void check(boolean cond, String msg) {
        if (!cond) throw new AssertionError("FAIL: " + msg);
    }

    public static void main(String[] args) {
        // Closing twice used to free twice.
        Parser parser = new Parser();
        parser.close();
        parser.close();

        // A null object field used to reach C as a null pointer; a value
        // with one now throws when it is written to the library.
        {
            Bone bone = new Bone();
            bone.setNode(null);
            boolean threw = false;
            try {
                bone.roundTrip();
            } catch (NullPointerException e) {
                threw = true;
            }
            check(threw, "a null node throws NullPointerException");
        }

        // mergeChannels passed three arguments to a four-argument function.
        try (Texture r = Texture.create2D(PixelFormat.R8, 4, 4, 1);
             Texture g = Texture.create2D(PixelFormat.R8, 4, 4, 1)) {
            Texture merged = Texture.mergeChannels(   // throws WhiteoutException on failure
                new Texture[] {r, g}, new Channel[] {Channel.R, Channel.G});
            merged.close();
        }

        // The constructor passed `progressive` as a byte where C takes int32.
        try (JpegWriter w = JpegWriter.createQualityPoolProgressive(90, null, true)) {
            check(w != null, "JpegWriter(quality, pool, progressive) constructs");
        }

        // optional<scalar> and optional<array> returns: the descriptors
        // declared a pointer return, and findEncryptionKey dropped its out
        // pointer. Needs a CASC game; skipped without one.
        String path = findCascInstall();
        if (path != null) {
            try (Storage s = Storage.open(path, null)) {
                Long size = s.fileSize("this/file/does/not.exist");
                check(size == null, "fileSize of a missing file is null");
                Integer total = s.totalFileCount();
                check(total == null || total >= 0, "totalFileCount is a count or null");
                byte[] key = s.findEncryptionKey(0L);
                check(key == null || key.length == 16, "findEncryptionKey is 16 bytes or null");
            }
        } else {
            System.out.println("  no CASC game found: CASC checks skipped");
        }
        System.out.println("OK: all binding-fix smoke tests passed");
    }

    private static String findCascInstall() {
        try (BlizzardGameInfoList list = BlizzardGameFinder.findAll()) {
            for (long i = 0; i < list.size(); ++i) {
                {
                    BlizzardGameInfo info = list.at(i);
                    BlizzardGame g = info.game();
                    if (g == BlizzardGame.WarcraftIII || g == BlizzardGame.StarCraftII
                            || g == BlizzardGame.DiabloIV || g == BlizzardGame.HeroesOfTheStorm) {
                        return info.path();
                    }
                }
            }
        }
        return null;
    }
}
