// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

//! The 0.4 surface: a failing call is `Err` with the library's reason, a path
//! is any `AsRef<Path>`, and an object the library keeps a pointer to lives
//! as long as the handle that keeps it.

use std::sync::Arc;

use whiteout::interfaces::{HostWorkerPool, WorkerPool, WorkerTask};
use whiteout::mdx::{MDLXFormat, MdlFormat, Model, Parser, Writer};
use whiteout::Error;

#[test]
fn a_failed_parse_is_a_parse_error_with_the_issues() {
    let mut parser = Parser::new();
    match parser.parse(b"junk", MDLXFormat::MDX) {
        Err(Error::Parse { message, issues }) => {
            assert!(issues.iter().any(|i| i.contains("MDLX")), "{issues:?}");
            assert!(message.starts_with("Parser::parse failed"), "{message}");
        }
        other => panic!("expected a parse error, got {other:?}"),
    }
}

#[test]
fn paths_take_any_as_ref_path() {
    let dir = std::env::temp_dir().join(format!("whiteout-rs-surface-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("a.mdx");
    let mut model = Model::default();
    model.model_name = "pathed".into();
    Writer::new()
        .write_file(&path, &model, MdlFormat::WarcraftIII)
        .unwrap();
    assert_eq!(
        Parser::new().parse_file(&path).unwrap().model_name,
        "pathed"
    );
    assert!(matches!(
        Writer::new().write_file(
            dir.join("missing").join("a.mdx"),
            &model,
            MdlFormat::WarcraftIII
        ),
        Err(Error::Write(_))
    ));
    std::fs::remove_dir_all(&dir).unwrap();
}

#[derive(Default)]
struct InlinePool;

impl WorkerPool for InlinePool {
    fn submit(&self, task: WorkerTask) {
        task.run();
    }
    fn wait_idle(&self) {}
    fn thread_count(&self) -> usize {
        1
    }
}

#[cfg(feature = "mpq")]
#[test]
fn a_storage_keeps_its_pool_and_a_file_system_its_storage() {
    use whiteout::mpq;

    let pool = Arc::new(HostWorkerPool::new(InlinePool));
    let mut storage = mpq::Storage::create(&mpq::CreateOptions::new(), Some(pool.clone()))
        .expect("an archive in memory");
    assert_eq!(Arc::strong_count(&pool), 2, "the storage shares the pool");
    storage
        .write_file("a.txt", b"kept", &mpq::WriteOptions::new())
        .unwrap();

    // The file system owns the archive it reads.
    let fs = mpq::FileSystem::new_storage(storage);
    assert_eq!(&*fs.read_file("a.txt"), b"kept");
    drop(fs);
    assert_eq!(Arc::strong_count(&pool), 1, "dropped with the storage");
}

#[test]
fn a_message_on_failure_is_an_error() {
    use whiteout::textures::{PixelFormat, Texture};
    let mut tex = Texture::create_2d(PixelFormat::RGBA8, 4, 4, 1).unwrap();
    assert_eq!(tex.generate_mipmaps(3, None), Ok(()));
    match tex.generate_mipmaps(99, None) {
        Err(Error::Native(message)) => assert!(message.len() > 30, "{message}"),
        other => panic!("expected the library's message, got {other:?}"),
    }
}
