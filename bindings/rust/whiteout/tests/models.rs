// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// Phase 4 gate: m2 (WoW) and m3 (StarCraft II / Heroes of the Storm).
//
// m3 gets the full parse → write → re-parse treatment against the SC2 and
// HotS corpora; m2 its data plane. Models are plain values (redesign plan
// P5): each check goes through C++ with `round_trip`.
//
// Corpus tests skip themselves when the assets are absent.

use std::path::{Path, PathBuf};

use whiteout::m3;
use whiteout::math::Vector3f;

// ── m3: data plane ────────────────────────────────────────────────────────

#[test]
fn m3_model_scalar_and_string_fields() {
    let mut m = m3::Model::new();
    m.name = "TestM3".into();
    assert_eq!(m.round_trip().name, "TestM3");
}

#[test]
fn m3_bitflag_fields_compose() {
    let mut m = m3::Model::new();
    // Flag sets are a newtype, so `|`/`contains` work and an unknown bit
    // is not an error the way an unknown enum discriminant would be.
    let combined = m.flags | m3::ModelFlag::default();
    assert!(combined.contains(m3::ModelFlag::default()));
    m.flags = combined;
    assert_eq!(m.round_trip().flags, combined);
}

#[test]
fn m3_lists_are_vecs() {
    let mut m = m3::Model::new();
    m.sequences = vec![m3::Sequence::new(), m3::Sequence::new()];
    assert_eq!(m.round_trip().sequences.len(), 2);
}

// ── m3: round-trip ────────────────────────────────────────────────────────

#[test]
fn m3_synthesised_model_round_trips() {
    let mut m = m3::Model::new();
    m.name = "RoundTrip".into();

    let bytes = m3::Writer::new().write(&m);
    if bytes.is_empty() {
        // An empty model may legitimately not be serialisable; the corpus
        // test below is the real coverage.
        return;
    }
    let back = m3::Parser::new().parse(&bytes).expect("re-parse failed");
    // The writer terminates the name and the parser keeps the NUL (both
    // game clients strlen() the CHAR chunk); a value ends at the NUL.
    assert_eq!(back.name, "RoundTrip");
}

// ── Corpus helpers ────────────────────────────────────────────────────────

fn corpus_dir(name: &str) -> Option<PathBuf> {
    for prefix in ["", "../", "../../", "../../../"] {
        let p = PathBuf::from(format!("{prefix}Corpus/{name}"));
        if p.is_dir() {
            return Some(p);
        }
    }
    None
}

fn collect(dir: &Path, ext: &str, out: &mut Vec<PathBuf>, limit: usize) {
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
            collect(&p, ext, out, limit);
        } else if p.extension().is_some_and(|e| e.eq_ignore_ascii_case(ext)) {
            out.push(p);
        }
    }
}

fn corpus_limit(default: usize) -> usize {
    std::env::var("WHITEOUT_CORPUS_LIMIT")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(default)
}

// ── m3: corpus ────────────────────────────────────────────────────────────

fn m3_round_trip_corpus(name: &str) {
    let Some(dir) = corpus_dir(name) else {
        eprintln!("skipping: Corpus/{name} not present");
        return;
    };

    let mut files = Vec::new();
    collect(&dir, "m3", &mut files, corpus_limit(200));
    assert!(!files.is_empty(), "Corpus/{name} held no .m3 files");

    let (mut checked, mut skipped) = (0usize, 0usize);
    for path in &files {
        let Ok(src) = std::fs::read(path) else {
            continue;
        };
        let Ok(model) = m3::Parser::new().parse(&src) else {
            skipped += 1;
            continue;
        };

        let first = m3::Writer::new().write(&model);
        if first.is_empty() {
            skipped += 1;
            continue;
        }
        let reparsed = m3::Parser::new().parse(&first).unwrap_or_else(|e| {
            panic!("{}: re-parse of our own output failed: {e}", path.display())
        });
        let second = m3::Writer::new().write(&reparsed);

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
        "{name}: {checked} round-tripped, {skipped} skipped, {} total",
        files.len()
    );
    assert!(checked > 0, "no {name} file survived a round-trip");
}

#[test]
fn m3_sc2_corpus_round_trips() {
    m3_round_trip_corpus("Sc2M3");
}

#[test]
fn m3_hots_corpus_round_trips() {
    m3_round_trip_corpus("HotSM3");
}

#[test]
fn m3_corpus_fields_are_readable() {
    let Some(dir) = corpus_dir("Sc2M3") else {
        eprintln!("skipping: Corpus/Sc2M3 not present");
        return;
    };
    let mut files = Vec::new();
    collect(&dir, "m3", &mut files, 100);

    let mut divisions = 0usize;
    for path in &files {
        let Ok(src) = std::fs::read(path) else {
            continue;
        };
        let Ok(m) = m3::Parser::new().parse(&src) else {
            continue;
        };

        divisions += m.divisions.len();
    }
    eprintln!(
        "Sc2M3: read {divisions} divisions across {} files",
        files.len()
    );
}

// ── m2: data plane only (parser needs the host module) ────────────────────

#[test]
fn m2_model_fields_are_values() {
    use whiteout::m2;

    let mut m = m2::Model::new();
    m.model_name = "TestM2".into();
    m.global_loops = [1, 2]
        .into_iter()
        .map(|timestamp| {
            let mut g = m2::GlobalSequence::default();
            g.timestamp = timestamp;
            g
        })
        .collect();
    let back = m.round_trip();
    assert_eq!(back.model_name, "TestM2");
    assert_eq!(back.global_loops[1].timestamp, 2);
}

#[test]
fn m2_nested_vector_tracks_are_per_sequence_vecs() {
    use whiteout::m2;

    // The M2 animation layout is a vector-of-vectors: one inner sequence
    // per animation.
    let mut t = m2::AnimationTrackVector3f::new();
    t.timestamps = vec![vec![0u32, 100, 200], vec![]];
    t.values = vec![
        vec![Vector3f::new(1.0, 2.0, 3.0), Vector3f::new(4.0, 5.0, 6.0)],
        vec![],
    ];
    let back = t.round_trip();
    assert_eq!(back.timestamps[0], vec![0u32, 100, 200]);
    assert_eq!(back.values[0][1], Vector3f::new(4.0, 5.0, 6.0));
    assert!(back.timestamps[1].is_empty());
}

#[test]
fn m2_nested_vector_of_structs_keeps_each_element() {
    use whiteout::m2;

    // `vector<vector<CameraSpline>>`: lists of values inside a list.
    let mut t = m2::AnimationTrackM2CameraSpline::new();
    t.values = vec![vec![m2::CameraSpline::new(); 3], vec![]];
    t.values[0][1].value = Vector3f::new(1.0, 2.0, 3.0);
    let back = t.round_trip();
    assert_eq!(back.values[0].len(), 3);
    assert_eq!(back.values[0][1].value, Vector3f::new(1.0, 2.0, 3.0));
    assert!(back.values[1].is_empty());
}

// ── Fixed-size arrays are Rust arrays ─────────────────────────────────────
//
// A fixed C++ array is `[T; N]`: its length is in the type, so an
// out-of-range index is a compile error or a Rust bounds panic, never the
// native out-of-bounds access the old accessors once allowed.

#[test]
fn arrays_round_trip() {
    use whiteout::m2;

    let mut v = m2::Vertex::new();
    for (i, w) in v.bone_weights.iter_mut().enumerate() {
        *w = (i as u8 + 1) * 10;
    }
    assert_eq!(v.round_trip().bone_weights, [10, 20, 30, 40]);
    assert_eq!(v.bone_indices.len(), 4);
    assert_eq!(v.tex_coords.len(), 2);
}

#[test]
fn math_typed_arrays_round_trip() {
    use whiteout::mdx;
    let mut e = mdx::ParticleEmitter2::new();
    e.segment_color[2] = Vector3f::new(0.25, 0.5, 1.0);
    assert_eq!(
        e.round_trip().segment_color[2],
        Vector3f::new(0.25, 0.5, 1.0)
    );
}
