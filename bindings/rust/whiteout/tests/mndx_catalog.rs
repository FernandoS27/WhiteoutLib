// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// MndxCatalog / MndxRecord / MndxInfo against the committed synthetic MNDX
// root, tests/data/mndx/synthetic_mndx.mndx (no Blizzard data; generator:
// sc2-arcade-watcher/sc2-file-format-docs@90728945aeb89f76413a93c4001bef4acf8d2c1b
// scripts/mndx_fixture_gen.py). It has no ENCODING table, so every eKey is zero.

#![cfg(feature = "casc")]

use whiteout::casc::MndxCatalog;

fn root() -> Vec<u8> {
    let path = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../tests/data/mndx/synthetic_mndx.mndx"
    );
    let data = std::fs::read(path).expect("synthetic MNDX fixture");
    assert_eq!(data.len(), 11832);
    data
}

fn key_for(k: u32) -> Vec<u8> {
    (0..16).map(|i| ((k * 17 + i) & 0xFF) as u8).collect()
}

fn catalog() -> MndxCatalog {
    MndxCatalog::open(&root(), &[]).expect("fixture opens")
}

#[test]
fn info_counts_and_header() {
    let info = catalog().info().expect("info");
    assert_eq!(info.header_version, 2);
    assert_eq!(info.build_id, 1);
    assert_eq!(info.build_id2, 1);
    assert_eq!(info.package_count, 2);
    assert_eq!(info.record_count, 2);
}

#[test]
fn packages_and_no_encoding() {
    let cat = catalog();
    assert_eq!(cat.packages(), ["pkg/core.mod", "pkg/core.mod/base.data"]);
    assert!(!cat.has_encoding());
}

#[test]
fn records_carry_the_fixture_values() {
    let records = catalog().records();
    assert_eq!(records.len(), 2);
    let (a, readme) = (&records[0], &records[1]);

    assert_eq!(a.path, "pkg/core.mod/base.data/gamedata/a.xml");
    assert_eq!(&a.path[a.name_offset as usize..], "gamedata/a.xml");
    assert_eq!(a.package_index, 1);
    assert_eq!(a.tier, 3);
    assert_eq!(a.size, 100);
    assert_eq!(a.group, 0);
    assert_eq!(a.c_key, key_for(1));
    assert_eq!(a.e_key, vec![0u8; 16]);

    assert_eq!(readme.path, "pkg/core.mod/readme.txt");
    assert_eq!(&readme.path[readme.name_offset as usize..], "readme.txt");
    assert_eq!(readme.package_index, 0);
    assert_eq!(readme.tier, 0);
    assert_eq!(readme.size, 7);
    assert_eq!(readme.group, 1);
    assert_eq!(readme.c_key, key_for(2));
    assert_eq!(readme.e_key, vec![0u8; 16]);
}

#[test]
fn original_names_keep_their_case() {
    assert_eq!(
        catalog().original_names(),
        [
            "pkg/core.mod/base.data/GameData/A.xml",
            "pkg/core.mod/ReadMe.TXT"
        ]
    );
}

#[test]
fn find_package_ignores_case_and_separator() {
    let cat = catalog();
    assert_eq!(cat.find_package("pkg/core.mod"), Some(0));
    assert_eq!(cat.find_package("PKG\\Core.Mod\\Base.Data"), Some(1));
    assert_eq!(cat.find_package("pkg/missing.mod"), None);
}

#[test]
fn find_in_package_is_package_scoped() {
    let cat = catalog();
    assert_eq!(cat.find_in_package(1, "gamedata/a.xml"), Some(0));
    assert_eq!(cat.find_in_package(0, "readme.txt"), Some(1));
    // No fallback to other or enclosing packages.
    assert_eq!(cat.find_in_package(0, "gamedata/a.xml"), None);
    assert_eq!(cat.find_in_package(1, "readme.txt"), None);
    assert_eq!(cat.find_in_package(0, "missing.txt"), None);
}

#[test]
fn find_by_package_list_returns_first_holding_package() {
    let cat = catalog();
    let records = cat.records();
    for list in [[0u32, 1], [1, 0]] {
        let a = cat.find_by_package_list(&list, "gamedata/a.xml").unwrap();
        assert_eq!((a, records[a as usize].package_index), (0, 1));
        let r = cat.find_by_package_list(&list, "readme.txt").unwrap();
        assert_eq!((r, records[r as usize].package_index), (1, 0));
    }
    assert_eq!(cat.find_by_package_list(&[1], "readme.txt"), None);
    assert_eq!(cat.find_by_package_list(&[], "readme.txt"), None);
    assert_eq!(cat.find_by_package_list(&[0, 1], "missing.txt"), None);
}

#[test]
fn malformed_input_is_rejected() {
    let data = root();
    assert!(MndxCatalog::open(&[0xAB; 64], &[]).is_none());
    assert!(MndxCatalog::open(&[], &[]).is_none());
    assert!(MndxCatalog::open(&data[..200], &[]).is_none());
    assert!(MndxCatalog::open(&data, &[0xAB; 64]).is_none());
}
