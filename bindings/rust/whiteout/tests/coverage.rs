// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// Members no binding could reach before WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md
// P4: Matrix44f fields, M3 vertices, optional fields, string lists, vectors of
// arrays, f16, and constructors with arguments. Data classes are values since
// P5, so each goes through C++ with `round_trip`.

use whiteout::math::Vector3f;
use whiteout::{host, m2, m3};

#[test]
fn a_matrix_field_round_trips() {
    let mut e = m3::Event::new();
    e.transform.data[2][1] = 9.0;
    assert_eq!(e.round_trip().transform.data[2][1], 9.0);
}

#[test]
fn m3_vertices_decode() {
    let mut vb = m3::VertexBuffer::new();
    vb.flags = m3::VertexFormatFlag::UV1;
    // One 32-byte UV1 vertex whose position is (1, 2, 3).
    let mut bytes = Vec::new();
    for v in [1.0f32, 2.0, 3.0] {
        bytes.extend_from_slice(&v.to_le_bytes());
    }
    bytes.resize(32, 0);
    vb.data = bytes;
    vb.initialize();
    assert_eq!(vb.vertex_count(), 1);
    assert_eq!(
        vb.positions(),
        vec![Vector3f {
            x: 1.0,
            y: 2.0,
            z: 3.0
        }]
    );
    assert_eq!(vb.bone_indices(), vec![[0u8; 4]]);
}

#[test]
fn an_optional_struct_field_is_none_until_set() {
    let mut mat = m3::StandardMaterial::new();
    assert!(mat.diffuse_layer.is_none());
    let mut layer = m3::TextureLayer::new();
    layer.texture_path = "a.dds".into();
    mat.diffuse_layer = Some(layer);
    let back = mat.round_trip();
    assert_eq!(back.diffuse_layer.unwrap().texture_path, "a.dds");
    mat.diffuse_layer = None;
    assert!(mat.round_trip().diffuse_layer.is_none());
}

#[test]
fn an_optional_scalar_field_is_none_until_set() {
    let mut model = m2::Model::new();
    assert_eq!(model.physics_file_id, None);
    model.physics_file_id = Some(42);
    assert_eq!(model.round_trip().physics_file_id, Some(42));
    model.physics_file_id = None;
    assert_eq!(model.round_trip().physics_file_id, None);
}

#[test]
fn a_string_list_field_round_trips() {
    let mut pe = m3::ParticleEmitter::new();
    pe.model_paths = vec!["a.m3".into(), "b.m3".into()];
    assert_eq!(
        pe.round_trip().model_paths,
        vec!["a.m3".to_string(), "b.m3".to_string()]
    );
}

#[test]
fn a_vector_of_arrays_keeps_its_rows() {
    let mut shape = m3::PhysicsShape::new();
    shape.mesh_face_indices16 = vec![[1, 2, 3, 4, 5, 6, 7], [8, 9, 10, 11, 12, 13, 14]];
    let back = shape.round_trip();
    assert_eq!(back.mesh_face_indices16.len(), 2);
    assert_eq!(back.mesh_face_indices16[1][6], 14);
}

#[test]
fn an_f16_field_reads_as_a_float() {
    let mut light = m2::DetailedLightData::new();
    light.scale = 0.5;
    assert_eq!(light.round_trip().scale, 0.5);
}

#[test]
fn a_nested_fixed_point_array_crosses() {
    let mut pe = m2::ParticleEmitter::new();
    pe.multi_tex_scroll_mid = [[0.5, 0.25], [1.0, 0.75]];
    assert_eq!(
        pe.round_trip().multi_tex_scroll_mid,
        [[0.5, 0.25], [1.0, 0.75]]
    );
}

#[test]
fn a_thread_pool_takes_its_size() {
    let _pool = host::SimpleThreadPool::new_n_threads(2);
}
