// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// The data plane: models are plain Rust values (redesign plan P5), read out
// of C++ and written back whole; and a byte-identical round-trip over the
// war3.w3mod corpus.
//
// The corpus sweep skips itself when Corpus/MDL/war3.w3mod is absent, so
// the suite still runs on a checkout without game assets. Everything above
// it is self-contained.

use std::path::{Path, PathBuf};

use whiteout::math::Vector3f;
use whiteout::mdx::{Bone, Geoset, MDLXFormat, MdlFormat, Model, Parser, Sequence, Writer};

fn parse(bytes: &[u8]) -> Option<Model> {
    Parser::new().parse(bytes, MDLXFormat::MDX).ok()
}

fn write(m: &Model) -> whiteout::Bytes {
    Writer::new().write(m, MDLXFormat::MDX, MdlFormat::WarcraftIII)
}

// ── Fields: plain values, through C++ and back ───────────────────────────

#[test]
fn model_scalar_fields_round_trip() {
    let mut m = Model::new();
    m.model_name = "TestModel".into();
    m.version = 1000;
    let back = m.round_trip();
    assert_eq!(back.model_name, "TestModel");
    assert_eq!(back.version, 1000);
}

#[test]
fn strings_survive_non_ascii() {
    let mut m = Model::new();
    m.model_name = "Ünïcødé".into();
    assert_eq!(m.round_trip().model_name, "Ünïcødé");
}

// ── Vectors: numbers and math values are `Vec`s ───────────────────────────

#[test]
fn geoset_vertex_positions_are_a_vec() {
    let mut g = Geoset::new();
    g.vertex_positions = vec![
        Vector3f::new(1.0, 2.0, 3.0),
        Vector3f::new(4.0, 5.0, 6.0),
        Vector3f::new(-1.0, 0.0, 0.5),
    ];
    let back = g.round_trip();
    assert_eq!(back.vertex_positions.len(), 3);
    assert_eq!(back.vertex_positions[0], Vector3f::new(1.0, 2.0, 3.0));
    assert_eq!(back.vertex_positions[2], Vector3f::new(-1.0, 0.0, 0.5));
}

#[test]
fn faces_are_a_u16_vec() {
    let mut g = Geoset::new();
    g.faces = vec![0u16, 1, 2, 2, 1, 3];
    assert_eq!(g.round_trip().faces, vec![0u16, 1, 2, 2, 1, 3]);
    g.faces.truncate(3);
    assert_eq!(g.round_trip().faces.len(), 3);
}

// ── Lists of structs and nested structs ───────────────────────────────────

#[test]
fn a_list_of_structs_keeps_each_element() {
    let mut m = Model::new();
    m.bones = vec![Bone::new(), Bone::new()];
    m.bones[0].geoset_id = 42;
    let back = m.round_trip();
    assert_eq!(back.bones.len(), 2);
    assert_eq!(back.bones[0].geoset_id, 42);
    assert_eq!(back, m);
}

#[test]
fn sequences_keep_their_order() {
    let mut m = Model::new();
    m.sequences = (0..3)
        .map(|i| {
            let mut s = Sequence::new();
            s.interval_start = i * 100;
            s
        })
        .collect();
    let starts: Vec<u32> = m
        .round_trip()
        .sequences
        .iter()
        .map(|s| s.interval_start)
        .collect();
    assert_eq!(starts, vec![0, 100, 200]);
}

#[test]
fn nested_struct_fields_are_values() {
    let mut m = Model::new();
    m.model_extent.bounds_radius = 12.5;
    m.model_extent.minimum = Vector3f::new(-1.0, -2.0, -3.0);
    let back = m.round_trip();
    assert_eq!(back.model_extent.bounds_radius, 12.5);
    assert_eq!(back.model_extent.minimum, Vector3f::new(-1.0, -2.0, -3.0));
}

// ── Round-trip: build, write, parse ───────────────────────────────────────

#[test]
fn synthesised_model_round_trips() {
    let mut m = Model::new();
    m.model_name = "RoundTrip".into();
    m.version = 800;
    let mut g = Geoset::new();
    g.vertex_positions = vec![
        Vector3f::new(0.0, 0.0, 0.0),
        Vector3f::new(1.0, 0.0, 0.0),
        Vector3f::new(0.0, 1.0, 0.0),
    ];
    g.faces = vec![0, 1, 2];
    m.geosets.push(g);

    let bytes = write(&m);
    assert!(!bytes.is_empty(), "writer produced nothing");

    let back = parse(&bytes).expect("re-parse failed");
    assert_eq!(back.model_name, "RoundTrip");
    assert_eq!(back.geosets.len(), 1);
    let g = &back.geosets[0];
    assert_eq!(g.vertex_positions.len(), 3);
    assert_eq!(g.vertex_positions[1], Vector3f::new(1.0, 0.0, 0.0));
    assert_eq!(g.faces, vec![0u16, 1, 2]);
}

// ── Corpus sweep ──────────────────────────────────────────────────────────

fn corpus_dir() -> Option<PathBuf> {
    for base in [
        "Corpus/MDL/war3.w3mod",
        "../Corpus/MDL/war3.w3mod",
        "../../Corpus/MDL/war3.w3mod",
        "../../../Corpus/MDL/war3.w3mod",
    ] {
        let p = Path::new(base);
        if p.is_dir() {
            return Some(p.to_path_buf());
        }
    }
    None
}

fn collect_mdx(dir: &Path, out: &mut Vec<PathBuf>, limit: usize) {
    if out.len() >= limit {
        return;
    }
    let Ok(entries) = std::fs::read_dir(dir) else {
        return;
    };
    let mut entries: Vec<_> = entries.flatten().map(|e| e.path()).collect();
    entries.sort(); // deterministic subset across runs
    for p in entries {
        if out.len() >= limit {
            return;
        }
        if p.is_dir() {
            collect_mdx(&p, out, limit);
        } else if p.extension().is_some_and(|e| e.eq_ignore_ascii_case("mdx")) {
            out.push(p);
        }
    }
}

/// Parse → write → re-parse over real game assets, asserting the second
/// serialisation is byte-identical to the first.
///
/// The first write is the baseline rather than the on-disk file: the C++
/// library is not required to reproduce every source file byte-for-byte
/// (that is `mdx_mdl_roundtrip_test.cpp`'s job). What this pins down is
/// that *the binding* neither loses nor corrupts anything on the way
/// through Rust.
#[test]
fn corpus_round_trips_byte_identically() {
    let Some(dir) = corpus_dir() else {
        eprintln!("skipping: Corpus/MDL/war3.w3mod not present");
        return;
    };

    let limit: usize = std::env::var("WHITEOUT_CORPUS_LIMIT")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(300);

    let mut files = Vec::new();
    collect_mdx(&dir, &mut files, limit);
    assert!(!files.is_empty(), "corpus directory held no .mdx files");

    let mut checked = 0usize;
    let mut skipped = 0usize;
    for path in &files {
        let Ok(src) = std::fs::read(path) else {
            continue;
        };
        let Some(model) = parse(&src) else {
            // Lenient parsing returning None is a library-level judgement,
            // not a binding failure.
            skipped += 1;
            continue;
        };

        let first = write(&model);
        if first.is_empty() {
            skipped += 1;
            continue;
        }

        let reparsed = parse(&first)
            .unwrap_or_else(|| panic!("{}: re-parse of our own output failed", path.display()));
        let second = write(&reparsed);

        assert_eq!(
            first.as_ref(),
            second.as_ref(),
            "{}: write→parse→write was not byte-identical ({} vs {} bytes)",
            path.display(),
            first.len(),
            second.len()
        );
        checked += 1;
    }

    eprintln!(
        "corpus: {checked} round-tripped, {skipped} skipped, {} total",
        files.len()
    );
    assert!(
        checked > 0,
        "no corpus file survived a round-trip ({skipped} skipped)"
    );
}

/// Every model in the sample must convert to a value without panicking —
/// the broad smoke test for the field converters.
#[test]
fn corpus_fields_are_readable() {
    let Some(dir) = corpus_dir() else {
        eprintln!("skipping: Corpus/MDL/war3.w3mod not present");
        return;
    };

    let mut files = Vec::new();
    collect_mdx(&dir, &mut files, 100);

    let mut total_verts = 0usize;
    for path in &files {
        let Ok(src) = std::fs::read(path) else {
            continue;
        };
        let Some(m) = parse(&src) else { continue };

        for g in &m.geosets {
            total_verts += g.vertex_positions.len();
            // Faces index vertices, so this is a real invariant.
            let nverts = g.vertex_positions.len();
            if nverts > 0 {
                for &f in &g.faces {
                    assert!(
                        (f as usize) < nverts,
                        "{}: face index {f} exceeds {nverts} vertices",
                        path.display()
                    );
                }
            }
        }
    }
    eprintln!(
        "corpus: read {total_verts} vertices across {} files",
        files.len()
    );
}
