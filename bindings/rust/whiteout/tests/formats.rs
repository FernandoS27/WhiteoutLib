// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// Bytes parsed to a value and written again must be the bytes C++ writes
// with no value in between (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P5.3, per
// format): a field the value drops, or a conversion that rounds, shows here.
//
// The corpus files run when they are on disk (WHITEOUT_CORPUS, default the
// checkout's `Corpus`) and are skipped otherwise.

use std::path::PathBuf;

use whiteout::math::Vector3f;
use whiteout::testing::{m3_native_round_trip, mdx_native_round_trip};
use whiteout::{m3, mdx};

fn mdx_through_value(bytes: &[u8]) -> Vec<u8> {
    let model = mdx::Parser::new()
        .parse(bytes, mdx::MDLXFormat::MDX)
        .expect("parse");
    mdx::Writer::new()
        .write(&model, mdx::MDLXFormat::MDX, mdx::MdlFormat::WarcraftIII)
        .to_vec()
}

fn m3_through_value(bytes: &[u8]) -> Vec<u8> {
    let model = m3::Parser::new().parse(bytes).expect("parse");
    m3::Writer::new().write(&model).to_vec()
}

fn corpus(rel: &str) -> Option<Vec<u8>> {
    let base = std::env::var_os("WHITEOUT_CORPUS")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../Corpus")));
    std::fs::read(base.join(rel)).ok()
}

#[test]
fn a_built_mdx_model_writes_the_same_through_a_value() {
    let mut model = mdx::Model::new();
    model.model_name = "Built".into();
    let mut stand = mdx::Sequence::default();
    stand.name = "Stand".into();
    stand.interval_end = 1000;
    model.sequences.push(stand);
    let mut bone = mdx::Bone::new();
    bone.node.name = "Root".into();
    bone.node.flags = mdx::NodeFlag::BONE;
    model.bones.push(bone);
    model.pivot_points = vec![Vector3f::new(0.0, 0.0, 0.0)];

    let bytes = mdx::Writer::new()
        .write(&model, mdx::MDLXFormat::MDX, mdx::MdlFormat::WarcraftIII)
        .to_vec();
    assert_eq!(mdx_through_value(&bytes), mdx_native_round_trip(&bytes));
}

#[test]
fn a_built_m3_model_writes_the_same_through_a_value() {
    let mut model = m3::Model::new();
    model.name = "Built".into();
    model.bones.push(m3::Bone::new());
    let bytes = m3::Writer::new().write(&model).to_vec();
    assert_eq!(m3_through_value(&bytes), m3_native_round_trip(&bytes));
}

/// Bytes to bytes: through a value, or natively.
type RoundTrip = fn(&[u8]) -> Vec<u8>;

#[test]
fn corpus_files_write_the_same_through_a_value() {
    let files: [(&str, RoundTrip, RoundTrip); 3] = [
        (
            "MDL/WoWTest/lorthemar.mdx",
            mdx_through_value,
            mdx_native_round_trip,
        ),
        (
            "Conversions/Arthas/arthas/Assets/arthas.m3",
            m3_through_value,
            m3_native_round_trip,
        ),
        (
            "Conversions/footman_other/footman/Assets/footman.m3",
            m3_through_value,
            m3_native_round_trip,
        ),
    ];
    for (rel, through_value, native) in files {
        let Some(bytes) = corpus(rel) else {
            eprintln!("skipping {rel}: corpus not on disk");
            continue;
        };
        let want = native(&bytes);
        assert!(
            !want.is_empty(),
            "{rel}: the native round trip produced nothing"
        );
        assert!(
            through_value(&bytes) == want,
            "{rel}: the value path wrote different bytes"
        );
    }
}
