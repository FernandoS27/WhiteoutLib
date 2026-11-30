// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

//! The optional conversions (src/interop.rs), each under its feature.

#[allow(unused_imports)]
use whiteout::math::{Matrix44f, Quaternion, Vector3f};

#[cfg(feature = "glam")]
#[test]
fn glam_round_trips_and_keeps_the_matrix_order() {
    let v = Vector3f {
        x: 1.0,
        y: 2.0,
        z: 3.0,
    };
    assert_eq!(Vector3f::from(glam::Vec3::from(v)), v);
    let q = Quaternion {
        x: 0.0,
        y: 0.0,
        z: 0.0,
        w: 1.0,
    };
    assert_eq!(glam::Quat::from(q), glam::Quat::IDENTITY);
    let mut m = Matrix44f::default();
    m.data[0][3] = 5.0; // row 0, column 3: a translation in a row-vector convention
    let g = glam::Mat4::from(m);
    assert_eq!(g.col(3).x, 5.0);
    assert_eq!(Matrix44f::from(g), m);
}

#[cfg(feature = "mint")]
#[test]
fn mint_round_trips() {
    let q = Quaternion {
        x: 1.0,
        y: 2.0,
        z: 3.0,
        w: 4.0,
    };
    let m: mint::Quaternion<f32> = q.into();
    assert_eq!(m.s, 4.0);
    assert_eq!(Quaternion::from(m), q);
}

#[cfg(feature = "bytemuck")]
#[test]
fn math_slices_cast_to_floats() {
    let vs = [
        Vector3f {
            x: 1.0,
            y: 2.0,
            z: 3.0,
        },
        Vector3f {
            x: 4.0,
            y: 5.0,
            z: 6.0,
        },
    ];
    let floats: &[f32] = bytemuck::cast_slice(&vs);
    assert_eq!(floats, &[1.0, 2.0, 3.0, 4.0, 5.0, 6.0]);
}

#[cfg(feature = "image")]
#[test]
fn an_rgba8_texture_round_trips_through_an_image() {
    use whiteout::textures::Texture;
    let img = image::RgbaImage::from_fn(4, 2, |x, y| image::Rgba([x as u8, y as u8, 7, 255]));
    let tex = Texture::from_image(&img);
    assert_eq!(tex.to_image().expect("RGBA8"), img);
}
