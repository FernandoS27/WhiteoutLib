// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// Smoke test for the newly-exposed mdx::Parser/Writer + verifies that
// FlagEnum constants now use the actual C++ literal values (the prior
// codegen used ordinal positions, silently mangling every bitmask enum).

package whiteout.mdx;

public class MdxParserSmokeTest {

    public static void main(String[] args) {
        testParserFactoryAndDefaults();
        testWriterFactoryAndDefaults();
        testFlagEnumValuesAreBitwise();
        testBitmaskPackUnpack();
        System.out.println("OK: all MdxParser smoke tests passed");
    }

    static void testParserFactoryAndDefaults() {
        try (Parser p = new Parser()) {
            require(p != null, "default Parser()");
            require(!p.hasIssues(),
                "fresh parser reports no issues before parsing");
        }
        try (Parser p = Parser.createUpgradeMode(UpgradeMode.PreserveOriginal)) {
            require(p != null, "Parser.createUpgradeMode(...)");
        }
    }

    static void testWriterFactoryAndDefaults() {
        try (Writer w = new Writer()) {
            require(w != null, "default Writer()");
        }
    }

    static void testFlagEnumValuesAreBitwise() {
        // mdx::Node::NodeFlag is the textbook bitmask enum that proves
        // the value-correctness fix. Per mdx/structures.h:
        //   DontInheritTranslation = 0x1, DontInheritScaling = 0x2,
        //   DontInheritRotation    = 0x4, Billboarded         = 0x8, …
        // The ordinal-position bug would have produced 1,2,3,4… not 1,2,4,8.
        require(NodeFlag.DontInheritTranslation.value == 1,
            "NodeFlag.DontInheritTranslation == 1, got "
            + NodeFlag.DontInheritTranslation.value);
        require(NodeFlag.DontInheritScaling.value == 2,
            "NodeFlag.DontInheritScaling == 2, got "
            + NodeFlag.DontInheritScaling.value);
        require(NodeFlag.DontInheritRotation.value == 4,
            "NodeFlag.DontInheritRotation == 4 (would have been 3 before the fix), got "
            + NodeFlag.DontInheritRotation.value);
        // Two distinct bitflags must not overlap.
        require((NodeFlag.DontInheritTranslation.value
                & NodeFlag.DontInheritRotation.value) == 0,
            "Distinct NodeFlags don't overlap bitwise");
        // Every NodeFlag value is a power of two (the bitmask contract).
        for (NodeFlag nf : NodeFlag.values()) {
            if (nf.value == 0) continue;
            require(Integer.bitCount(nf.value) == 1,
                "NodeFlag." + nf.name() + " == "
                + Integer.toHexString(nf.value) + " is a power of two");
        }
    }

    static void testBitmaskPackUnpack() {
        // A flags word is a value over its int: combine with `or`, test with
        // `contains`, list the named bits with `bits()`.
        NodeFlag set = NodeFlag.of(NodeFlag.DontInheritTranslation, NodeFlag.DontInheritRotation);
        require(set.value == (1 | 4),
            "of({DontInheritTranslation, DontInheritRotation}) == 1|4, got "
            + Integer.toHexString(set.value));
        require(set.equals(NodeFlag.DontInheritTranslation.or(NodeFlag.DontInheritRotation)),
            "or() combines like of()");
        require(set.bits().equals(java.util.Set.of(
                NodeFlag.DontInheritTranslation, NodeFlag.DontInheritRotation)),
            "bits() lists exactly the source bits");
        require(set.contains(NodeFlag.DontInheritTranslation)
                && !set.contains(NodeFlag.DontInheritScaling),
            "contains() tests a bit");
        // A combination is a value of its own, not an error or null.
        require(NodeFlag.fromInt(1 | 4).equals(set), "fromInt(OR-combined) keeps the bits");
        // A bit no constant names survives the round trip.
        NodeFlag unnamed = NodeFlag.fromInt(1 << 30);
        require(unnamed.value == 1 << 30 && unnamed.bits().isEmpty(),
            "an unnamed bit is kept in value");
        // Single-bit fromInt returns the constant.
        require(NodeFlag.fromInt(NodeFlag.DontInheritRotation.value)
                == NodeFlag.DontInheritRotation,
            "fromInt(single bit) round-trips");
    }

    private static void require(boolean cond, String msg) {
        if (!cond) throw new AssertionError("FAIL: " + msg);
    }
}
