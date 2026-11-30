// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

package whiteout;

import static org.junit.jupiter.api.Assertions.assertEquals;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.junit.jupiter.api.Test;
import whiteout.common.Vector3f;
import whiteout.common.WhiteoutException;
import whiteout.host.OsFileSystem;
import whiteout.textures.BlpParser;
import whiteout.textures.DdsWriter;
import whiteout.textures.PixelFormat;
import whiteout.textures.PngParser;
import whiteout.textures.PngWriter;
import whiteout.textures.Texture;
import whiteout.utils.SimpleHttpHandler;
import whiteout.utils.SimpleThreadPool;

/**
 * The examples in {@code bindings/java/README.md} (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md
 * P7.2): each sits here between {@code // readme:begin} and {@code // readme:end}, so the
 * build compiles it, and the README must hold the same lines.
 */
class ReadmeExamplesTest {
    // readme:begin
    static byte[] roundTrip(byte[] pngBytes) {
        try (PngParser parser = new PngParser();
             Texture texture = parser.parse(pngBytes);   // throws WhiteoutException on bad data
             PngWriter writer = new PngWriter()) {
            return writer.write(texture);
        }
    }
    // readme:end

    // readme:begin
    static void quickStart() throws IOException {
        // ── MDX (Warcraft III): the model is a value, the parser a service ──
        try (whiteout.mdx.Parser parser = new whiteout.mdx.Parser();
             whiteout.mdx.Writer writer = new whiteout.mdx.Writer()) {
            whiteout.mdx.Model model = parser.parse(Path.of("Footman.mdx"));
            System.out.printf("%s: %d geosets%n", model.getModelName(), model.getGeosets().size());
            parser.getIssues().forEach(issue -> System.err.println("warning: " + issue));
            model.setModelName("Footman (edited)");
            writer.write(Path.of("Footman.mdl"), model, whiteout.mdx.MdlFormat.Hiveworkshop);
        }

        // ── M2 (WoW): sibling files come through a file system ──────────────
        try (OsFileSystem fs = new OsFileSystem("C:/wow/Models");
             whiteout.m2.Parser parser = new whiteout.m2.Parser()) {
            whiteout.m2.Model model = parser.parse(fs, "character/HumanMale.m2");
            System.out.printf("%d bones%n", model.getBones().size());
        }

        // ── Textures ────────────────────────────────────────────────────────
        try (BlpParser parser = new BlpParser();
             Texture texture = parser.parse(Files.readAllBytes(Path.of("texture.blp")));
             PngWriter writer = new PngWriter()) {
            Files.write(Path.of("texture.png"), writer.write(texture));
        }
    }
    // readme:end

    // readme:begin
    static void errors(byte[] data) {
        try (whiteout.mdx.Parser parser = new whiteout.mdx.Parser()) {
            System.out.println(parser.parse(data, whiteout.mdx.MDLXFormat.MDX).getModelName());
        } catch (WhiteoutException e) {
            // e.kind() is PARSE; e.issues() holds what the parser reported.
            System.err.println(e.getMessage() + " " + e.issues());
        }
    }
    // readme:end

    // readme:begin
    static void archives() {
        // MPQ: a file that is not there is an empty Optional, not an exception.
        try (whiteout.mpq.Storage mpq = whiteout.mpq.Storage.open(Path.of("war3.mpq"), null)) {
            byte[] blp = mpq.readFile("textures/character/footman.blp").orElseThrow();
            System.out.println(blp.length + " bytes");
        }

        // CASC: a local install, with 8 threads decoding BLTE.
        try (SimpleThreadPool pool = new SimpleThreadPool(8);
             whiteout.casc.Storage casc = whiteout.casc.Storage.open(Path.of("/path/to/Game"), pool)) {
            System.out.println(casc.entryCount() + " entries");
            casc.readFile("World/Maps/Azeroth/Azeroth_31_46.adt")
                .ifPresent(adt -> System.out.println(adt.length + " bytes"));
        }

        // CASC: online, from Blizzard's CDN.
        try (SimpleHttpHandler http = new SimpleHttpHandler();
             whiteout.casc.Storage casc = whiteout.casc.CascShims.openOnline(
                 "w3", "eu", http, null, null, 0, null).orElseThrow()) {
            System.out.println("online: " + casc.isOnline());
        }
    }
    // readme:end

    // readme:begin
    static void pipeline() throws IOException {
        try (SimpleThreadPool pool = new SimpleThreadPool(8);
             PngParser parser = new PngParser();
             Texture texture = parser.parse(Files.readAllBytes(Path.of("source.png")));
             DdsWriter writer = new DdsWriter()) {
            texture.generateMipmaps(pool);     // fans out across the pool
            texture.format(PixelFormat.BC7);   // in-place transcode
            Files.write(Path.of("out.dds"), writer.write(texture));
        }
    }
    // readme:end

    // readme:begin
    static void math() {
        try (Vector3f v = new Vector3f(1f, 2f, 3f)) {
            v.setY(v.getY() * 2f);             // a VarHandle read and write, no native call
            System.out.println(v.length());
        }
    }
    // readme:end

    private static final Pattern README_BLOCK = Pattern.compile(
        "(<!-- readme: not compiled[^>]*-->\\s*)?```java\\n(.*?)```", Pattern.DOTALL);
    private static final Pattern SOURCE_BLOCK = Pattern.compile(
        "    // readme:begin\\n(.*?)    // readme:end\\n", Pattern.DOTALL);

    @Test
    void theReadmeHoldsTheseExamples() throws IOException {
        String readme = Files.readString(Path.of("README.md"), StandardCharsets.UTF_8)
            .replace("\r\n", "\n");
        String source = Files.readString(
                Path.of("src/test/java/whiteout/ReadmeExamplesTest.java"), StandardCharsets.UTF_8)
            .replace("\r\n", "\n");
        List<String> inReadme = new ArrayList<>();
        Matcher m = README_BLOCK.matcher(readme);
        while (m.find()) {
            if (m.group(1) == null) {
                inReadme.add(m.group(2));
            }
        }
        List<String> here = new ArrayList<>();
        m = SOURCE_BLOCK.matcher(source);
        while (m.find()) {
            here.add(m.group(1).replaceAll("(?m)^    ", ""));
        }
        assertEquals(here, inReadme, "README.md's ```java blocks must be this file's examples");
    }
}
