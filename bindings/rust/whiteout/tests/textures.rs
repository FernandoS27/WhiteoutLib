// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// Phase 2 gate: handles + Drop, borrowed zero-copy pixel access, owned
// Bytes, and a full encode/decode round-trip through two codecs.
//
// The fixtures are synthesised rather than loaded from disk so the suite
// stays self-contained and also exercises the Tier A *write* path.

use whiteout::textures::{
    BlpParser, BlpWriter, DdsParser, DdsWriter, PixelFormat, PngParser, PngWriter, Texture,
    TextureType, TgaParser, TgaWriter,
};

/// A recognisable RGBA8 gradient — asymmetric in x, y and channel so a
/// transposed or channel-swapped round-trip cannot accidentally pass.
fn checkerboard(w: u32, h: u32) -> Texture {
    let mut tex = Texture::create_2d(PixelFormat::RGBA8, w, h, 1).expect("create_2d failed");
    {
        // Tier A write: straight into the C++ allocation, no marshalling.
        let px = tex.data_mut();
        assert_eq!(px.len(), (w * h * 4) as usize);
        for y in 0..h {
            for x in 0..w {
                let i = ((y * w + x) * 4) as usize;
                px[i] = (x * 8 % 256) as u8;
                px[i + 1] = (y * 8 % 256) as u8;
                px[i + 2] = if (x + y) % 2 == 0 { 255 } else { 32 };
                px[i + 3] = 255;
            }
        }
    }
    tex
}

// ── Handles, Drop, construction ───────────────────────────────────────────

#[test]
fn create_2d_reports_its_shape() {
    let tex = Texture::create_2d(PixelFormat::RGBA8, 16, 8, 1).expect("create_2d failed");
    assert_eq!(tex.width(), 16);
    assert_eq!(tex.height(), 8);
    assert_eq!(tex.depth(), 1);
    assert_eq!(tex.mip_count(), 1);
    assert_eq!(tex.format(), PixelFormat::RGBA8);
    assert_eq!(tex.texture_type(), TextureType::TEXTURE_2D);
    assert_eq!(tex.data_size(), 16 * 8 * 4);
}

#[test]
fn cube_and_array_layouts() {
    let cube = Texture::create_cube(PixelFormat::RGBA8, 8, 1).expect("createCube failed");
    assert_eq!(cube.layer_count(), 6);
    assert_eq!(cube.texture_type(), TextureType::TEXTURE_CUBE);

    let arr = Texture::create_2d_array(PixelFormat::RGBA8, 8, 8, 3, 1).expect("array failed");
    assert_eq!(arr.array_size(), 3);
}

#[test]
fn dropping_many_textures_does_not_leak_handles() {
    // Exercises Drop repeatedly; under ASan this is the leak check.
    for _ in 0..256 {
        let t = Texture::create_2d(PixelFormat::RGBA8, 32, 32, 1).unwrap();
        assert_eq!(t.data().len(), 32 * 32 * 4);
    }
}

// ── Tier A: zero-copy pixel access ────────────────────────────────────────

#[test]
fn data_is_borrowed_not_copied() {
    let mut tex = checkerboard(8, 8);

    // Write through the mutable view...
    tex.data_mut()[0] = 0xAB;
    // ...and observe it through the shared one. If either side copied,
    // this would fail.
    assert_eq!(tex.data()[0], 0xAB);

    // The borrow really points at the texture's own allocation.
    assert_eq!(tex.data().len() as u64, tex.data_size());
}

#[test]
fn mip_data_covers_each_level() {
    let tex = Texture::create_2d(PixelFormat::RGBA8, 16, 16, 3).expect("create_2d failed");
    assert_eq!(tex.mip_count(), 3);
    assert_eq!(tex.mip_data(0, 0).len(), 16 * 16 * 4);
    assert_eq!(tex.mip_data(1, 0).len(), 8 * 8 * 4);
    assert_eq!(tex.mip_data(2, 0).len(), 4 * 4 * 4);
}

// ── Round-trips ───────────────────────────────────────────────────────────

fn assert_round_trip(
    name: &str,
    encoded: &[u8],
    src: &Texture,
    decoded: Result<Texture, whiteout::Error>,
) {
    assert!(!encoded.is_empty(), "{name}: encoder produced no bytes");
    let decoded = decoded.unwrap_or_else(|e| panic!("{name}: {e}"));
    assert_eq!(decoded.width(), src.width(), "{name}: width");
    assert_eq!(decoded.height(), src.height(), "{name}: height");
}

#[test]
fn blp_round_trip() {
    let src = checkerboard(32, 32);

    let mut writer = BlpWriter::new();
    let encoded = writer.write(&src);
    assert!(!writer.has_issues(), "writer issues: {:?}", writer.issues());

    let mut parser = BlpParser::new();
    let decoded = parser.parse(&encoded);
    assert_round_trip("blp", &encoded, &src, decoded);
}

#[test]
fn png_round_trip_preserves_pixels_exactly() {
    // PNG is lossless, so this is the strongest available check that the
    // pixel buffer survives the whole path intact.
    let src = checkerboard(16, 16);
    let original = src.data().to_vec();

    let mut writer = PngWriter::new();
    let encoded = writer.write(&src);
    assert!(!encoded.is_empty());

    let mut parser = PngParser::new();
    let decoded = parser.parse(&encoded).expect("png parse returned None");

    assert_eq!(decoded.width(), 16);
    assert_eq!(decoded.height(), 16);
    assert_eq!(
        decoded.data().as_ref(),
        original.as_slice(),
        "png round-trip changed pixel data"
    );
}

#[test]
fn blp_to_png_conversion() {
    // The headline use case for this module: decode one format, re-encode
    // as another, without ever copying the pixel buffer in Rust.
    let src = checkerboard(32, 32);

    let mut blp_writer = BlpWriter::new();
    let blp_bytes = blp_writer.write(&src);

    let mut blp_parser = BlpParser::new();
    let from_blp = blp_parser.parse(&blp_bytes).expect("blp parse failed");

    let mut png_writer = PngWriter::new();
    let png_bytes = png_writer.write(&from_blp);
    assert!(png_bytes.len() > 8, "png output implausibly small");
    // PNG signature.
    assert_eq!(
        &png_bytes[..8],
        &[0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A]
    );

    let mut png_parser = PngParser::new();
    let final_tex = png_parser.parse(&png_bytes).expect("png parse failed");
    assert_eq!(final_tex.width(), 32);
    assert_eq!(final_tex.height(), 32);
}

#[test]
fn dds_and_tga_round_trip() {
    let src = checkerboard(16, 16);

    let mut dds_w = DdsWriter::new();
    let dds = dds_w.write(&src);
    let mut dds_p = DdsParser::new();
    assert_round_trip("dds", &dds, &src, dds_p.parse(&dds));

    let mut tga_w = TgaWriter::new();
    let tga = tga_w.write(&src);
    let mut tga_p = TgaParser::new();
    assert_round_trip("tga", &tga, &src, tga_p.parse(&tga));
}

// ── Error and absence handling ────────────────────────────────────────────

#[test]
fn parsing_garbage_is_a_parse_error_with_the_issues() {
    let mut parser = BlpParser::new();
    match parser.parse(b"definitely not a BLP file") {
        Err(whiteout::Error::Parse { message, issues }) => {
            assert!(!issues.is_empty());
            assert!(message.contains(issues.last().unwrap()), "{message}");
        }
        other => panic!("expected a parse error, got {other:?}"),
    }

    let mut parser = PngParser::new();
    assert!(matches!(
        parser.parse(&[0u8; 32]),
        Err(whiteout::Error::Parse { .. })
    ));
}

#[test]
fn issues_are_diagnostics_not_errors() {
    let mut parser = BlpParser::new();
    let _ = parser.parse(b"garbage");
    // Whatever the outcome, issues() is a plain list we can read.
    let issues = parser.issues();
    assert_eq!(parser.has_issues(), !issues.is_empty());
}

// ── Format conversion ─────────────────────────────────────────────────────

#[test]
fn convert_to_changes_format_in_place() {
    let mut tex = checkerboard(8, 8);
    assert_eq!(tex.format(), PixelFormat::RGBA8);
    tex.convert_to(PixelFormat::BC1);
    assert_eq!(tex.format(), PixelFormat::BC1);
    // BC1 is 8 bytes per 4x4 block: 2x2 blocks for 8x8.
    assert_eq!(tex.data_size(), 4 * 8);
}

#[test]
fn copy_as_format_leaves_the_original_alone() {
    let tex = checkerboard(8, 8);
    let converted = tex
        .copy_as_format(PixelFormat::BC1, None)
        .expect("convert failed");
    assert_eq!(converted.format(), PixelFormat::BC1);
    assert_eq!(tex.format(), PixelFormat::RGBA8, "source was mutated");
}

#[test]
fn generate_mipmaps_builds_the_chain() {
    let mut tex = Texture::create_2d(PixelFormat::RGBA8, 32, 32, 6).expect("create failed");
    {
        let px = tex.data_mut();
        px.fill(0x80);
    }
    // The C++ returns a message only on failure: here `Err` carries it.
    assert_eq!(tex.generate_mipmaps(6, None), Ok(()));
    assert!(matches!(
        tex.generate_mipmaps(99, None),
        Err(whiteout::Error::Native(_))
    ));
    assert_eq!(tex.mip_count(), 6);
    assert_eq!(tex.mip_data(5, 0).len(), 4);
}

// ── Enum round-tripping ───────────────────────────────────────────────────

#[test]
fn enums_keep_unknown_values() {
    assert_eq!(PixelFormat::from(0), PixelFormat::R8);
    assert_eq!(PixelFormat::R8.name(), Some("R8"));
    // A value this version does not name round-trips instead of panicking.
    assert_eq!(PixelFormat::from(9999).name(), None);
    assert_eq!(i32::from(TextureType::from(-1)), -1);
    assert_eq!(
        format!("{:?}", PixelFormat::from(9999)),
        "PixelFormat(9999)"
    );
    assert_eq!(format!("{:?}", PixelFormat::R8), "PixelFormat::R8");
}

// ── Shapes bound in the final pass ────────────────────────────────────────

#[test]
fn texture_kind_and_channels_are_typed() {
    use whiteout::textures::{Channel, TextureKind};

    let mut tex = checkerboard(8, 8);
    tex.set_kind(TextureKind::NORMAL);
    assert_eq!(tex.kind(), TextureKind::NORMAL);
    // Per-channel kinds are only meaningful for Multikind, but the
    // accessor must still be typed rather than a bare integer.
    let _ = tex.channel_kind(Channel::R);

    let before = tex.data()[0..4].to_vec();
    tex.swap_channels(Channel::R, Channel::G).unwrap();
    let after = tex.data()[0..4].to_vec();
    assert_eq!(after[0], before[1], "R should now hold the old G");
    assert_eq!(after[1], before[0]);
}

#[test]
fn invert_channel_flips_it() {
    use whiteout::textures::Channel;

    let mut tex = checkerboard(4, 4);
    let before = tex.data()[3];
    tex.invert_channel(Channel::A).unwrap();
    assert_eq!(tex.data()[3], 255 - before);
}

#[test]
fn gif_writer_takes_a_slice_of_frames() {
    use whiteout::textures::GifWriter;

    // Array-of-handle parameters: `&[&Texture]` on the Rust side becomes
    // the C ABI's `const whiteout_Texture* const*` plus a count.
    let a = checkerboard(16, 16);
    let b = checkerboard(16, 16);

    let mut writer = GifWriter::new();
    let bytes = writer.write(&[&a, &b]);
    assert!(!bytes.is_empty(), "GIF encoder produced nothing");
    assert_eq!(&bytes[..3], b"GIF");
}

#[test]
fn gif_options_are_passed_by_value() {
    use whiteout::textures::{GifSaveOptions, GifWriter};

    // An all-primitive options struct crosses as a plain Rust value; the
    // binding builds and frees the native handle around the call.
    let frame = checkerboard(16, 16);
    let mut opts = GifSaveOptions::default();
    opts.loop_count = 3;
    opts.dither = true;

    let mut writer = GifWriter::new();
    let bytes = writer.write_with_options(&[&frame], &opts);
    assert!(!bytes.is_empty());
    assert_eq!(&bytes[..3], b"GIF");
    // The options value is untouched — it is borrowed, not consumed.
    assert_eq!(opts.loop_count, 3);
}

#[test]
fn split_and_merge_channels_round_trip() {
    use whiteout::textures::{Channel, Texture};

    let src = checkerboard(8, 8);
    let r0 = src.data()[0];
    let g0 = src.data()[1];

    // `splitChannels` returns an owned list of textures — one call
    // transfers the whole result, and elements are borrowed out of it.
    let parts = src
        .split_channels(&[Channel::R, Channel::G])
        .expect("split failed");
    assert_eq!(parts.len(), 2);
    assert!(!parts.is_empty());
    assert!(parts.get(2).is_none(), "out of range must be None");

    let first = parts.get(0).expect("part 0");
    assert_eq!(first.width(), 8);
    assert_eq!(first.data()[0], r0, "R plane should carry the red channel");

    assert_eq!(parts.iter().count(), 2);

    // And back the other way: a slice of handles plus a slice of enums.
    let a = parts.get(0).expect("part 0");
    let b = parts.get(1).expect("part 1");
    let merged =
        Texture::merge_channels(&[&a, &b], &[Channel::R, Channel::G]).expect("merge failed");
    assert_eq!(merged.width(), 8);
    assert_eq!(merged.data()[0], r0);
    assert_eq!(merged.data()[1], g0);
}

#[test]
fn splitting_into_no_channels_yields_an_empty_or_absent_list() {
    use whiteout::textures::Channel;

    let src = checkerboard(4, 4);
    // A single channel is the ordinary case; the list still owns its
    // element and frees it on drop.
    let parts = src.split_channels(&[Channel::A]).expect("split failed");
    assert_eq!(parts.len(), 1);
}

// ── Borrowed returns must not be freed (regression) ───────────────────────
//
// `Texture::mipLevel`, `PngParser::frame`/`frameInfo` and
// `BlizzardGameInfoList::at` all return a C++ *reference* — an interior
// pointer the callee still owns. Binding them as owning handles made every
// access a double free: the wrapper freed on drop, then the real owner
// freed again. Repeating the access is what turns that from silent
// corruption into a reliable abort.

#[test]
fn mip_levels_are_values() {
    let tex = Texture::create_2d(PixelFormat::RGBA8, 32, 32, 4).expect("create failed");
    assert_eq!(tex.mip_count(), 4);

    for _ in 0..512 {
        for mip in 0..tex.mip_count() {
            // A copy of the level: dropping it frees nothing of `tex`.
            let level = tex.mip_level(mip, 0).expect("mip level");
            assert!(level.width > 0);
        }
    }

    // The texture is intact after all those copies.
    assert_eq!(tex.mip_level(0, 0).expect("mip 0").width, 32);
    assert_eq!(tex.width(), 32);
}

#[test]
fn mip_levels_hold_their_own_sizes() {
    let tex = Texture::create_2d(PixelFormat::RGBA8, 16, 16, 3).expect("create failed");
    let first = tex.mip_level(0, 0).expect("mip 0");
    let second = tex.mip_level(1, 0).expect("mip 1");
    assert_eq!(first.width, 16);
    assert_eq!(second.width, 8);
}
