// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

//! Conversions to other crates' types, each behind its cargo feature:
//!
//! - `glam`: [`math`](crate::math) vectors, quaternions and matrices to and
//!   from `glam::Vec2/3/4`, `Quat`, `Mat3`, `Mat4`.
//! - `mint`: the same with `mint`'s interchange types.
//! - `bytemuck`: the math types are `Pod`, so a slice of them casts to bytes
//!   or floats without a copy.
//! - `image`: an RGBA8 [`Texture`](crate::textures::Texture) to and from an
//!   `image::RgbaImage`.
//!
//! The matrices are row-major (`data[row][col]`); `glam` and `mint`'s column
//! matrices are converted, not reinterpreted.

#[cfg(feature = "glam")]
mod glam_impls {
    use crate::math::{Matrix33f, Matrix44f, Quaternion, Vector2f, Vector3f, Vector4f};

    impl From<Vector2f> for glam::Vec2 {
        fn from(v: Vector2f) -> Self {
            glam::Vec2::new(v.x, v.y)
        }
    }
    impl From<glam::Vec2> for Vector2f {
        fn from(v: glam::Vec2) -> Self {
            Vector2f { x: v.x, y: v.y }
        }
    }
    impl From<Vector3f> for glam::Vec3 {
        fn from(v: Vector3f) -> Self {
            glam::Vec3::new(v.x, v.y, v.z)
        }
    }
    impl From<glam::Vec3> for Vector3f {
        fn from(v: glam::Vec3) -> Self {
            Vector3f {
                x: v.x,
                y: v.y,
                z: v.z,
            }
        }
    }
    impl From<Vector4f> for glam::Vec4 {
        fn from(v: Vector4f) -> Self {
            glam::Vec4::new(v.x, v.y, v.z, v.w)
        }
    }
    impl From<glam::Vec4> for Vector4f {
        fn from(v: glam::Vec4) -> Self {
            Vector4f {
                x: v.x,
                y: v.y,
                z: v.z,
                w: v.w,
            }
        }
    }
    impl From<Quaternion> for glam::Quat {
        fn from(q: Quaternion) -> Self {
            glam::Quat::from_xyzw(q.x, q.y, q.z, q.w)
        }
    }
    impl From<glam::Quat> for Quaternion {
        fn from(q: glam::Quat) -> Self {
            Quaternion {
                x: q.x,
                y: q.y,
                z: q.z,
                w: q.w,
            }
        }
    }
    impl From<Matrix44f> for glam::Mat4 {
        fn from(m: Matrix44f) -> Self {
            glam::Mat4::from_cols_array_2d(&m.data).transpose()
        }
    }
    impl From<glam::Mat4> for Matrix44f {
        fn from(m: glam::Mat4) -> Self {
            Matrix44f {
                data: m.transpose().to_cols_array_2d(),
            }
        }
    }
    impl From<Matrix33f> for glam::Mat3 {
        fn from(m: Matrix33f) -> Self {
            glam::Mat3::from_cols_array_2d(&m.data).transpose()
        }
    }
    impl From<glam::Mat3> for Matrix33f {
        fn from(m: glam::Mat3) -> Self {
            Matrix33f {
                data: m.transpose().to_cols_array_2d(),
            }
        }
    }
}

#[cfg(feature = "mint")]
mod mint_impls {
    use crate::math::{Matrix33f, Matrix44f, Quaternion, Vector2f, Vector3f, Vector4f};

    impl From<Vector2f> for mint::Vector2<f32> {
        fn from(v: Vector2f) -> Self {
            mint::Vector2 { x: v.x, y: v.y }
        }
    }
    impl From<mint::Vector2<f32>> for Vector2f {
        fn from(v: mint::Vector2<f32>) -> Self {
            Vector2f { x: v.x, y: v.y }
        }
    }
    impl From<Vector3f> for mint::Vector3<f32> {
        fn from(v: Vector3f) -> Self {
            mint::Vector3 {
                x: v.x,
                y: v.y,
                z: v.z,
            }
        }
    }
    impl From<mint::Vector3<f32>> for Vector3f {
        fn from(v: mint::Vector3<f32>) -> Self {
            Vector3f {
                x: v.x,
                y: v.y,
                z: v.z,
            }
        }
    }
    impl From<Vector4f> for mint::Vector4<f32> {
        fn from(v: Vector4f) -> Self {
            mint::Vector4 {
                x: v.x,
                y: v.y,
                z: v.z,
                w: v.w,
            }
        }
    }
    impl From<mint::Vector4<f32>> for Vector4f {
        fn from(v: mint::Vector4<f32>) -> Self {
            Vector4f {
                x: v.x,
                y: v.y,
                z: v.z,
                w: v.w,
            }
        }
    }
    impl From<Quaternion> for mint::Quaternion<f32> {
        fn from(q: Quaternion) -> Self {
            mint::Quaternion {
                v: mint::Vector3 {
                    x: q.x,
                    y: q.y,
                    z: q.z,
                },
                s: q.w,
            }
        }
    }
    impl From<mint::Quaternion<f32>> for Quaternion {
        fn from(q: mint::Quaternion<f32>) -> Self {
            Quaternion {
                x: q.v.x,
                y: q.v.y,
                z: q.v.z,
                w: q.s,
            }
        }
    }
    impl From<Matrix44f> for mint::RowMatrix4<f32> {
        fn from(m: Matrix44f) -> Self {
            m.data.into()
        }
    }
    impl From<mint::RowMatrix4<f32>> for Matrix44f {
        fn from(m: mint::RowMatrix4<f32>) -> Self {
            Matrix44f { data: m.into() }
        }
    }
    impl From<Matrix33f> for mint::RowMatrix3<f32> {
        fn from(m: Matrix33f) -> Self {
            m.data.into()
        }
    }
    impl From<mint::RowMatrix3<f32>> for Matrix33f {
        fn from(m: mint::RowMatrix3<f32>) -> Self {
            Matrix33f { data: m.into() }
        }
    }
}

#[cfg(feature = "bytemuck")]
mod bytemuck_impls {
    use crate::math::{Matrix33f, Matrix44f, Quaternion, Vector2f, Vector3f, Vector4f};

    // SAFETY: each is `#[repr(C)]` over `f32`s only (sizes pinned by const
    // asserts in math.rs): no padding, and every bit pattern is a value.
    macro_rules! pod {
        ($($t:ty),*) => {$(
            unsafe impl bytemuck::Zeroable for $t {}
            unsafe impl bytemuck::Pod for $t {}
        )*};
    }
    pod!(Vector2f, Vector3f, Vector4f, Quaternion, Matrix33f, Matrix44f);
}

#[cfg(feature = "image")]
mod image_impls {
    use crate::textures::{PixelFormat, Texture};

    impl Texture {
        /// The first mip level of an RGBA8 texture as an `image::RgbaImage`;
        /// `None` for any other format (convert it first).
        pub fn to_image(&self) -> Option<image::RgbaImage> {
            if self.format() != PixelFormat::RGBA8 {
                return None;
            }
            let (w, h) = (self.width(), self.height());
            let len = (w as usize) * (h as usize) * 4;
            image::RgbaImage::from_raw(w, h, self.data()[..len].to_vec())
        }

        /// An RGBA8 texture of one mip level holding `img`'s pixels.
        pub fn from_image(img: &image::RgbaImage) -> Texture {
            let mut tex = Texture::create_2d(PixelFormat::RGBA8, img.width(), img.height(), 1)
                .expect("native Texture allocation failed");
            tex.data_mut().copy_from_slice(img.as_raw());
            tex
        }
    }
}
