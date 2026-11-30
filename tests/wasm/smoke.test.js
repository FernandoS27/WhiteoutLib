// SPDX-License-Identifier: BSD-3-Clause
//
// Minimal smoke tests for the JS facade.
//
// API shape mirrors the Python bindings:
//
//     whiteout.mdx.Bone, whiteout.m2.Sequence, whiteout.mdx.NoParent
//     whiteout.png.parse(bytes), whiteout.blp.write(texture)
//     whiteout.Texture, whiteout.Vector3f, whiteout.PixelFormat
//     whiteout.module                — escape hatch to the raw Embind module
//
// Pre-requisite: ../../packages/js-ts/whiteout.js + whiteout.wasm must exist.
// Build them via `pwsh ../../scripts/build-wasm.ps1`.

import { test } from "node:test";
import { strict as assert } from "node:assert";
import { deflateSync } from "node:zlib";
import { Whiteout } from "../../packages/js-ts/index.js";

// Build a valid 2x2 RGB PNG dynamically (avoid hand-rolled CRCs).
function makePng(width, height, rgbPixels) {
    function crc32(buf) {
        const table = new Uint32Array(256);
        for (let n = 0; n < 256; n++) {
            let c = n;
            for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
            table[n] = c;
        }
        let crc = 0xffffffff;
        for (let i = 0; i < buf.length; i++) crc = table[(crc ^ buf[i]) & 0xff] ^ (crc >>> 8);
        return (crc ^ 0xffffffff) >>> 0;
    }
    function chunk(type, data) {
        const len = Buffer.alloc(4); len.writeUInt32BE(data.length, 0);
        const typed = Buffer.from(type, "ascii");
        const crc = Buffer.alloc(4);
        crc.writeUInt32BE(crc32(Buffer.concat([typed, data])), 0);
        return Buffer.concat([len, typed, data, crc]);
    }
    const sig = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
    const ihdr = Buffer.alloc(13);
    ihdr.writeUInt32BE(width, 0);
    ihdr.writeUInt32BE(height, 4);
    ihdr[8] = 8;
    ihdr[9] = 2;
    const stride = width * 3;
    const raw = Buffer.alloc(height * (stride + 1));
    for (let y = 0; y < height; y++) {
        raw[y * (stride + 1)] = 0;
        for (let x = 0; x < stride; x++) {
            raw[y * (stride + 1) + 1 + x] = rgbPixels[y * stride + x];
        }
    }
    return new Uint8Array(Buffer.concat([
        sig, chunk("IHDR", ihdr), chunk("IDAT", deflateSync(raw)),
        chunk("IEND", Buffer.alloc(0)),
    ]));
}

const ONE_PIXEL_RED_PNG = makePng(1, 1, [255, 0, 0]);


// ── Data values ─────────────────────────────────────────────────────────
// Models and the other data types are plain values: a factory gives the
// default (`whiteout.mdx.Bone()`), numeric runs are typed arrays, lists are
// arrays, and nothing needs `.delete()`. Services (parsers, writers,
// textures, storages) are still objects with methods. `echo` sends a value
// into C++ and back.

function echo(whiteout, tag, value) {
    const module = tag.split(".")[0];
    return whiteout.module[`_wlEcho_${module}`](tag, value);
}


// ── Texture surface ─────────────────────────────────────────────────────

test("png round-trip", async () => {
    const whiteout = await Whiteout();

    const tex = whiteout.png.parse(ONE_PIXEL_RED_PNG);
    assert.equal(tex.width(), 1);
    assert.equal(tex.height(), 1);

    const reEncoded = whiteout.png.write(tex);
    assert.ok(reEncoded.length >= 33);
    assert.deepEqual(
        reEncoded.slice(0, 8),
        new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    );

    const reTex = whiteout.png.parse(reEncoded);
    assert.equal(reTex.width(), 1);

    tex.delete();
    reTex.delete();
});

test("blp parser throws a ParseError on garbage", async () => {
    const whiteout = await Whiteout();
    const garbage = new Uint8Array([0xde, 0xad, 0xbe, 0xef, 0xca, 0xfe, 0xba, 0xbe]);
    // The parser's empty optional becomes a ParseError carrying its issues.
    assert.throws(() => whiteout.blp.parse(garbage), (e) =>
        e instanceof whiteout.ParseError && e.issues.length > 0);
});


// ── MDX ─────────────────────────────────────────────────────────────────

test("mdx parser throws a ParseError on garbage", async () => {
    const whiteout = await Whiteout();
    const garbage = new Uint8Array([0xde, 0xad, 0xbe, 0xef, 0xde, 0xad, 0xbe, 0xef]);
    assert.throws(() => whiteout.mdx.parse(garbage), (e) =>
        e instanceof whiteout.ParseError && e instanceof whiteout.WhiteoutError
        && e.issues.some((issue) => issue.includes("MDLX")));
});

test("mdx round-trip empty model", async () => {
    const whiteout = await Whiteout();
    const bytes = whiteout.mdx.write(whiteout.mdx.Model());
    assert.ok(bytes.length > 0);
    assert.equal(whiteout.mdx.parse(bytes).geosets.length, 0);
});

test("mdx full type tree: build, mutate, round-trip", async () => {
    const whiteout = await Whiteout();
    const mdx = whiteout.mdx;

    const model = mdx.Model();
    model.version = 800;
    model.modelName = "TestModel";
    model.blendTime = 150;
    model.modelExtent = {
        boundsRadius: 42.0,
        minimum: { x: -1, y: -2, z: -3 },
        maximum: { x:  4, y:  5, z:  6 },
    };

    const seq = mdx.Sequence();
    seq.name = "Stand";
    seq.intervalEnd = 33;
    seq.flags = mdx.SequenceFlag.None;
    seq.rarity = 1.5;
    model.sequences.push(seq);

    const tex = mdx.Texture();
    tex.replaceableId = 1;
    tex.fileName = "Textures/test.blp";
    tex.flags = mdx.TextureFlag.WrapWidth;
    model.textures.push(tex);

    const layer = mdx.Layer();
    layer.filterMode = mdx.LayerFilterMode.Blend;
    layer.alpha = 0.75;
    const mat = mdx.Material();
    mat.priorityPlane = 5;
    mat.flags = mdx.MaterialFlag.TwoSided;
    mat.layers.push(layer);
    model.materials.push(mat);

    const bone = mdx.Bone();
    bone.node.name = "Bone_Root";
    bone.node.parentId = mdx.NoParent;
    bone.node.flags = mdx.NodeFlag.Bone;
    bone.node.type = mdx.NodeType.Bone;
    bone.geosetId = mdx.MultipleGeosets;
    bone.geosetAnimationId = mdx.MultipleGeosets;
    model.bones.push(bone);

    model.pivotPoints = new Float32Array([0.5, 1.0, 1.5]);   // x, y, z per point

    const bytes = mdx.write(model);
    assert.ok(bytes.length > 100);

    const back = mdx.parse(bytes);
    assert.equal(back.modelName, "TestModel");
    assert.equal(back.modelExtent.boundsRadius, 42.0);
    assert.equal(back.sequences.length, 1);
    assert.equal(back.sequences[0].name, "Stand");
    assert.equal(back.bones.length, 1);
    assert.equal(back.bones[0].node.name, "Bone_Root");
    assert.ok(back.pivotPoints instanceof Float32Array);
    assert.ok(Math.abs(back.pivotPoints[0] - 0.5) < 1e-5);
});

test("mdx exposes static sentinel constants", async () => {
    const whiteout = await Whiteout();
    assert.equal(whiteout.mdx.NoParent,         0xFFFFFFFF);
    assert.equal(whiteout.mdx.MultipleGeosets,  0xFFFFFFFF);
    assert.equal(whiteout.mdx.NoGlobalSequence, 0xFFFFFFFF);
});

test("mdx ShaderType covers full Reforged enum", async () => {
    const whiteout = await Whiteout();
    assert.equal(whiteout.mdx.LayerShaderType.DebugTexture, 9);
    assert.equal(whiteout.mdx.LayerShaderType.GaussianBlur, 13);
    assert.equal(whiteout.mdx.LayerShaderType.Imgui, 25);
});

test("enums are numbers: flags combine, unnamed values survive", async () => {
    const whiteout = await Whiteout();
    const F = whiteout.mdx.NodeFlag;
    const node = whiteout.mdx.Node();
    node.flags = F.DontInheritTranslation | F.Billboarded;
    assert.equal(echo(whiteout, "mdx.Node", node).flags, F.DontInheritTranslation | F.Billboarded);
    node.flags = 1 << 30;   // a bit no constant names
    assert.equal(echo(whiteout, "mdx.Node", node).flags, 1 << 30);
    const layer = whiteout.mdx.Layer();
    layer.filterMode = 99;  // a value this version does not name
    assert.equal(echo(whiteout, "mdx.Layer", layer).filterMode, 99);
    assert.equal(typeof whiteout.mdx.LayerFilterMode.Blend, "number");
});

test("matrices, f16, fixed-point and vectors of arrays cross as numbers", async () => {
    const whiteout = await Whiteout();

    const e = whiteout.m3.Event();
    e.transform = Array.from({ length: 16 }, (_, i) => i);   // 16 numbers, row-major
    assert.deepEqual(echo(whiteout, "m3.Event", e).transform, e.transform);

    const light = whiteout.m2.DetailedLightData();
    light.scale = 0.5;                                       // an f16
    assert.equal(echo(whiteout, "m2.DetailedLightData", light).scale, 0.5);

    const shape = whiteout.m3.PhysicsShape();
    shape.meshFaceIndices16 = new Uint16Array([1, 2, 3, 4, 5, 6, 7]);  // one array<u16, 7> row
    assert.deepEqual([...echo(whiteout, "m3.PhysicsShape", shape).meshFaceIndices16],
                     [1, 2, 3, 4, 5, 6, 7]);

    const pe = whiteout.m2.ParticleEmitter();
    pe.multiTexScale = [0.5, -1];                            // fixed_point<i8, 5>
    assert.deepEqual(echo(whiteout, "m2.ParticleEmitter", pe).multiTexScale, [0.5, -1]);
});

test("mdx NodeFlag aliases share underlying values", async () => {
    const whiteout = await Whiteout();
    const F = whiteout.mdx.NodeFlag;
    assert.equal(F.Unshaded,        0x8000);
    assert.equal(F.EmitterUsesMdl,  0x8000);
    assert.equal(F.SortPrimitives,  0x10000);
    assert.equal(F.EmitterUsesTga,  0x10000);
    assert.equal(F.LineEmitter,     0x20000);
    assert.equal(F.PopcornUnfogged, 0x20000);
    assert.equal(F.Unfogged,        0x40000);
    assert.equal(F.PopcornScaling,  0x40000);
});

test("mdx Geoset.vertexGroups is a Uint8Array", async () => {
    const whiteout = await Whiteout();
    const g = whiteout.mdx.Geoset();
    assert.ok(g.vertexGroups instanceof Uint8Array);
    g.vertexGroups = new Uint8Array([7, 11]);
    assert.deepEqual([...echo(whiteout, "mdx.Geoset", g).vertexGroups], [7, 11]);
});

test("mdx Track<Quaternion> keys are a flat Float32Array, four per key", async () => {
    const whiteout = await Whiteout();
    const tr = whiteout.mdx.TrackQuaternion();
    tr.keys = new Float32Array([0, 0, 0, 1]);
    const back = echo(whiteout, "mdx.TrackQuaternion", tr);
    assert.ok(back.keys instanceof Float32Array);
    assert.equal(back.keys.length, 4);
    assert.equal(back.keys[3], 1);
});

test("mdx ParticleEmitter2 segment colours are a fixed array of three", async () => {
    const whiteout = await Whiteout();
    const pe = whiteout.mdx.ParticleEmitter2();
    assert.equal(pe.segmentColor.length, 3);
    pe.segmentColor = [{ x: 1, y: 0, z: 0 }, { x: 0, y: 1, z: 0 }, { x: 0, y: 0, z: 1 }];
    assert.deepEqual(echo(whiteout, "mdx.ParticleEmitter2", pe).segmentColor[1], { x: 0, y: 1, z: 0 });
});

test("mdx Track<f32> field is wired through", async () => {
    const whiteout = await Whiteout();
    const mdx = whiteout.mdx;

    const ga = mdx.GeosetAnimation();
    ga.alpha = 0.5;
    ga.geosetId = 0xFFFFFFFF;
    ga.alphaTracks.isUsed = true;
    ga.alphaTracks.interpolationType = mdx.InterpolationType.Linear;
    ga.alphaTracks.timestamps = new Uint32Array([0, 33]);
    ga.alphaTracks.keys = new Float32Array([1, 0]);
    const model = mdx.Model();
    model.geosetAnimations.push(ga);

    const back = mdx.parse(mdx.write(model));
    assert.equal(back.geosetAnimations.length, 1);
    const tracks = back.geosetAnimations[0].alphaTracks;
    assert.equal(tracks.isUsed, true);
    assert.equal(tracks.timestamps.length, 2);
    assert.equal(tracks.keys.length, 2);
});

test("numeric runs come back as typed arrays; plain arrays go in", async () => {
    const whiteout = await Whiteout();

    const tr = whiteout.mdx.TrackF32();
    tr.keys = [1, 2, 3];
    tr.timestamps = new Uint32Array([0, 33, 66]);
    const back = echo(whiteout, "mdx.TrackF32", tr);
    assert.ok(back.keys instanceof Float32Array);
    assert.deepEqual([...back.keys], [1, 2, 3]);
    assert.ok(back.timestamps instanceof Uint32Array);
    assert.deepEqual([...back.timestamps], [0, 33, 66]);

    const model = whiteout.mdx.Model();
    model.pivotPoints = new Float32Array([1, 2, 3, 4, 5, 6]);   // two Vector3f
    const pivots = echo(whiteout, "mdx.Model", model).pivotPoints;
    assert.ok(pivots instanceof Float32Array);
    assert.deepEqual([...pivots], [1, 2, 3, 4, 5, 6]);
});


// ── Math-type factories, lists ──────────────────────────────────────────

test("vec2/vec3/vec4/quat factories return plain literals", async () => {
    const whiteout = await Whiteout();
    assert.deepEqual(whiteout.vec2(1, 2), { x: 1, y: 2 });
    assert.deepEqual(whiteout.vec3(1, 2, 3), { x: 1, y: 2, z: 3 });
    assert.deepEqual(whiteout.vec4(1, 2, 3, 4), { x: 1, y: 2, z: 3, w: 4 });
    assert.deepEqual(whiteout.quat(0, 0, 0, 1), { x: 0, y: 0, z: 0, w: 1 });

    const model = whiteout.mdx.Model();
    model.modelExtent = {
        boundsRadius: 5,
        minimum: whiteout.vec3(-1, -2, -3),
        maximum: whiteout.vec3( 4,  5,  6),
    };
    const back = echo(whiteout, "mdx.Model", model);
    assert.equal(back.modelExtent.minimum.y, -2);
    assert.equal(back.modelExtent.maximum.z,  6);
});

test("lists of structs are arrays of plain objects", async () => {
    const whiteout = await Whiteout();
    const model = whiteout.mdx.Model();
    model.sequences.push(whiteout.mdx.Sequence(), whiteout.mdx.Sequence());
    model.sequences[1].name = "Walk";
    const back = echo(whiteout, "mdx.Model", model);
    assert.ok(Array.isArray(back.sequences));
    assert.deepEqual(back.sequences.map((s) => s.name), ["", "Walk"]);
});


// ── M2 / M3 ─────────────────────────────────────────────────────────────

test("m2 model: full type tree exposed", async () => {
    const whiteout = await Whiteout();
    const m = whiteout.m2.Model();
    m.modelName = "TestModel";
    assert.equal(m.bones.length, 0);
    assert.equal(m.vertices.length, 0);
    m.bones.push(whiteout.m2.Bone());
    m.bounding = {
        minimum: { x: -1, y: -2, z: -3 },
        maximum: { x:  1, y:  2, z:  3 },
        sphereRadius: 5.0,
    };
    const back = echo(whiteout, "m2.Model", m);
    assert.equal(back.modelName, "TestModel");
    assert.equal(back.bones.length, 1);
    assert.equal(back.bounding.sphereRadius, 5.0);
});

test("m2 enums live under whiteout.m2 namespace", async () => {
    const whiteout = await Whiteout();
    assert.ok(whiteout.m2.BoneFlag);
    assert.ok(whiteout.m2.GlobalFlag);
    assert.ok(whiteout.m2.SequenceFlag);
    assert.ok(whiteout.m2.MaterialFlag);
    assert.ok(whiteout.m2.ParticleEmitterType);
    assert.ok(whiteout.m2.ParticleBlending);
});

test("m3 model: full type tree exposed", async () => {
    const whiteout = await Whiteout();
    const m = whiteout.m3.Model();
    m.skinBoneCount = 42;
    m.name = "M3Test";
    m.bones.push(whiteout.m3.Bone());
    const back = echo(whiteout, "m3.Model", m);
    assert.equal(back.skinBoneCount, 42);
    assert.equal(back.name, "M3Test");
    assert.equal(back.bones.length, 1);
});

test("m3 VertexBuffer's methods take the value", async () => {
    const whiteout = await Whiteout();
    const VB = whiteout.m3.VertexBuffer;
    const vb = VB();
    vb.flags = whiteout.m3.VertexFormatFlag.UV1;
    const bytes = new Uint8Array(32);                      // one 32-byte UV1 vertex
    const view = new DataView(bytes.buffer);
    [1, 2, 3].forEach((v, i) => view.setFloat32(4 * i, v, true));
    vb.data = bytes;
    assert.equal(VB.vertexCount(vb), 1);
    assert.deepEqual([...VB.getPositions(vb)], [1, 2, 3]);
});

test("m3 BlendMode is rich and lives under whiteout.m3", async () => {
    const whiteout = await Whiteout();
    assert.ok(whiteout.m3.BlendMode);
    const values = Object.keys(whiteout.m3.BlendMode);
    assert.ok(values.length >= 5);
});


// ── MPQ ─────────────────────────────────────────────────────────────────

test("mpq submodule surface is exposed", async () => {
    const whiteout = await Whiteout();
    assert.ok(whiteout.mpq);
    assert.ok(whiteout.mpq.Storage);
    assert.ok(whiteout.mpq.FileSystem);
    assert.ok(whiteout.mpq.Compression);
    assert.ok(whiteout.mpq.FormatVersion);
    assert.equal(typeof whiteout.mpq.Storage.open, "function");
    assert.equal(typeof whiteout.mpq.Storage.create, "function");
    assert.equal(typeof whiteout.mpq.CreateOptions, "function");   // a data factory
});

test("mpq.Storage.open throws an OpenError with the reason for a missing path", async () => {
    const whiteout = await Whiteout();
    // The open overload that fills a `std::string* error` gives the reason.
    assert.throws(() => whiteout.mpq.Storage.open("/does/not/exist.mpq"), (e) =>
        e instanceof whiteout.OpenError && /memory-map/.test(e.message));
});

test("mpq.Storage.create + write + read round-trip in memory", async () => {
    const whiteout = await Whiteout();
    // CreateOptions / WriteOptions are values: a factory's default, or a
    // literal naming the fields to set.
    const opts = whiteout.mpq.CreateOptions();
    opts.version = whiteout.mpq.FormatVersion.V1;
    opts.hashTableSize = 64;
    opts.sectorSizeShift = 3;
    const storage = whiteout.mpq.Storage.create(opts);
    try {
        const data = new Uint8Array([1, 2, 3, 4, 5]);
        const writeOpts = {
            compression: whiteout.mpq.Compression.Zlib,
            locale: 0,
            encrypt: false,
            singleUnit: false,
        };
        storage.writeFile("payload.bin", data, writeOpts);   // throws WriteError on failure
        assert.equal(storage.fileExists("payload.bin"), true);

        // readFile returns `optional<vector<u8>>` → `null | Uint8Array`
        // via the specialised BindingType in optional_marshal.h.
        const bytes = storage.readFile("payload.bin");
        assert.ok(bytes instanceof Uint8Array, "expected Uint8Array");
        assert.deepEqual([...bytes], [1, 2, 3, 4, 5]);

        // Missing file → null.
        assert.equal(storage.readFile("absent"), null);
    } finally {
        storage.delete();
    }
});


// ── Utils — VertexBuffer + VertexBufferBuilder ──────────────────────────
//
// Tracks the Python test_utils.py suite. The Embind binding names live
// at the raw module level with the `Utils` prefix; the codegen-driven
// declarations and the BUILDER's return-`*this`-pointer chaining is
// what we exercise here.

// Helpers ──
//
// declareFloatAttribute / declareIntAttribute take `std::span<const T>`
// at the C++ level. Embind marshals JS array-likes (typed arrays,
// regular arrays, …) into a heap-side vector via
// `convertJSArrayToNumberVector<T>`; pass Float32Array / Uint32Array
// directly.

function bytesPerEncoding(M, enc) {
    const E = M.UtilsAttributeEncoding;
    if (enc === E.Float32 || enc === E.UInt32 || enc === E.Int32) return 4;
    if (enc === E.Float16 || enc === E.SNorm16 || enc === E.UNorm16
            || enc === E.UInt16 || enc === E.Int16) return 2;
    return 1;
}


// Single attribute, every float encoding ──
const FLOAT_ENCODINGS = ["Float32", "Float16", "SNorm8", "SNorm16", "UNorm8", "UNorm16"];
for (const enc of FLOAT_ENCODINGS) {
    test(`utils.declareFloatAttribute — ${enc}`, async () => {
        const whiteout = await Whiteout();
        const M = whiteout.module;
        const positions = new Float32Array([0, 0, 0, 1, 2, 3, 4, 5, 6]);
        const builder = new M.UtilsVertexBufferBuilder();
        try {
            const encoding = M.UtilsAttributeEncoding[enc];
            builder.declareFloatAttribute(
                positions, 3,
                M.UtilsAttributeClass.Position, encoding, 0,
            );
            const buf = builder.build();
            try {
                assert.equal(buf.vertexCount(), 3);
                assert.equal(buf.vertexSize(), 3 * bytesPerEncoding(M, encoding));
            } finally { buf.delete(); }
        } finally { builder.delete(); }
    });
}


// Single attribute, every integer encoding ──
const INT_ENCODINGS = ["UInt8", "UInt16", "UInt32", "Int8", "Int16", "Int32"];
for (const enc of INT_ENCODINGS) {
    test(`utils.declareIntAttribute — ${enc}`, async () => {
        const whiteout = await Whiteout();
        const M = whiteout.module;
        const indices = new Uint32Array([0, 1, 2, 3, 4, 5, 6, 7]);  // 2 verts × 4
        const builder = new M.UtilsVertexBufferBuilder();
        try {
            const encoding = M.UtilsAttributeEncoding[enc];
            builder.declareIntAttribute(
                indices, 4,
                M.UtilsAttributeClass.BlendIndices, encoding, 0,
            );
            const buf = builder.build();
            try {
                assert.equal(buf.vertexCount(), 2);
                assert.equal(buf.vertexSize(), 4 * bytesPerEncoding(M, encoding));
            } finally { buf.delete(); }
        } finally { builder.delete(); }
    });
}


// Realistic combos ──

test("utils — PBR-style vertex layout (5 attributes, mixed encodings)", async () => {
    const whiteout = await Whiteout();
    const M = whiteout.module;
    const N = 5;

    const positions = new Float32Array(Array.from({length: N * 3}, (_, i) => i * 0.1));
    const normals   = new Float32Array(Array.from({length: N}, () => [0, 0, 1]).flat());
    const tangents  = new Float32Array(Array.from({length: N}, () => [1, 0, 0, 1]).flat());
    const uvs       = new Float32Array(Array.from({length: N}, () => [0.25, 0.75]).flat());
    const colors    = new Float32Array(Array.from({length: N}, () => [1.0, 0.5, 0.25, 1.0]).flat());

    const builder = new M.UtilsVertexBufferBuilder();
    try {
        const cls = M.UtilsAttributeClass;
        const enc = M.UtilsAttributeEncoding;
        builder.declareFloatAttribute(positions, 3, cls.Position, enc.Float32, 0);
        builder.declareFloatAttribute(normals,   3, cls.Normal,   enc.SNorm8,  0);
        builder.declareFloatAttribute(tangents,  4, cls.Tangent,  enc.SNorm8,  0);
        builder.declareFloatAttribute(uvs,       2, cls.UV,       enc.Float16, 0);
        builder.declareFloatAttribute(colors,    4, cls.Color,    enc.UNorm8,  0);

        const buf = builder.build();
        try {
            assert.equal(buf.vertexCount(), N);
            //  pos(12) + nrm(3) + tan(4) + uv(2*2) + col(4) = 27
            assert.equal(buf.vertexSize(), 12 + 3 + 4 + 4 + 4);
        } finally { buf.delete(); }
    } finally {
        builder.delete();
    }
});


test("utils — skinned vertex (position + bone indices + bone weights)", async () => {
    const whiteout = await Whiteout();
    const M = whiteout.module;
    const N = 4;

    const positions = new Float32Array(Array.from({length: N * 3}, (_, i) => i));
    const indices   = new Uint32Array(Array.from({length: N}, () => [0, 1, 2, 3]).flat());
    const weights   = new Float32Array(Array.from({length: N}, () => [0.25, 0.25, 0.25, 0.25]).flat());

    const builder = new M.UtilsVertexBufferBuilder();
    try {
        const cls = M.UtilsAttributeClass;
        const enc = M.UtilsAttributeEncoding;
        builder.declareFloatAttribute(positions, 3, cls.Position,      enc.Float32, 0);
        builder.declareIntAttribute(  indices,   4, cls.BlendIndices,  enc.UInt8,   0);
        builder.declareFloatAttribute(weights,   4, cls.BlendWeights,  enc.UNorm8,  0);

        const buf = builder.build();
        try {
            assert.equal(buf.vertexCount(), N);
            assert.equal(buf.vertexSize(), 12 + 4 + 4);
        } finally { buf.delete(); }
    } finally {
        builder.delete();
    }
});


// Alignment padding ──

test("utils — align argument pads the next attribute's offset", async () => {
    const whiteout = await Whiteout();
    const M = whiteout.module;

    function build(align) {
        const positions = new Float32Array([1, 2, 3, 4, 5, 6]);
        const normals   = new Float32Array([0, 0, 1, 0, 0, 1]);
        const uvs       = new Float32Array([0.5, 0.5, 0.5, 0.5]);
        const builder = new M.UtilsVertexBufferBuilder();
        try {
            const cls = M.UtilsAttributeClass;
            const enc = M.UtilsAttributeEncoding;
            builder.declareFloatAttribute(positions, 3, cls.Position, enc.Float32, 0);
            builder.declareFloatAttribute(normals,   3, cls.Normal,   enc.SNorm8,  align);
            builder.declareFloatAttribute(uvs,       2, cls.UV,       enc.Float16, 0);
            return builder.build();
        } finally {
            builder.delete();
        }
    }

    const unaligned = build(0);
    const aligned   = build(4);
    try {
        // `layout` is an array of plain values (data by value).
        const uvUnaligned = unaligned.layout[2].offset;
        const uvAligned   = aligned.layout[2].offset;
        assert.ok(uvAligned >= uvUnaligned, "aligned UV offset should not be smaller");
        // A 64-bit offset: a BigInt.
        assert.equal(uvAligned % 4n, 0n, "aligned UV offset must be 4-byte aligned");
    } finally {
        unaligned.delete();
        aligned.delete();
    }
});


// Round-trip ──

test("utils — getPositions() reads back the float positions we wrote", async () => {
    const whiteout = await Whiteout();
    const M = whiteout.module;
    const expected = [[0, 0, 0], [1.5, 2.5, 3.5], [-1, 0, 1], [10, 20, 30]];
    const positions = new Float32Array(expected.flat());

    const builder = new M.UtilsVertexBufferBuilder();
    try {
        builder.declareFloatAttribute(
            positions, 3,
            M.UtilsAttributeClass.Position, M.UtilsAttributeEncoding.Float32, 0,
        );
        const buf = builder.build();
        try {
            const got = buf.getPositions();
            try {
                assert.equal(got.size(), expected.length);
                for (let i = 0; i < expected.length; i++) {
                    const p = got.get(i);
                    assert.equal(p.x, expected[i][0]);
                    assert.equal(p.y, expected[i][1]);
                    assert.equal(p.z, expected[i][2]);
                }
            } finally { got.delete(); }
        } finally { buf.delete(); }
    } finally { builder.delete(); }
});


// Plain JS array (no typed-array) is also accepted ──

test("utils — declareFloatAttribute accepts a plain JS array", async () => {
    const whiteout = await Whiteout();
    const M = whiteout.module;
    const builder = new M.UtilsVertexBufferBuilder();
    try {
        builder.declareFloatAttribute(
            [0, 0, 0, 1, 1, 1, 2, 2, 2], 3,
            M.UtilsAttributeClass.Position,
            M.UtilsAttributeEncoding.Float32, 0,
        );
        const buf = builder.build();
        try {
            assert.equal(buf.vertexCount(), 3);
        } finally { buf.delete(); }
    } finally { builder.delete(); }
});


// Edge cases ──

test("utils — empty builder builds an empty buffer", async () => {
    const whiteout = await Whiteout();
    const builder = new whiteout.module.UtilsVertexBufferBuilder();
    try {
        const buf = builder.build();
        try {
            assert.equal(buf.vertexCount(), 0);
            assert.equal(buf.vertexSize(), 0);
        } finally { buf.delete(); }
    } finally { builder.delete(); }
});

test("utils — multiple UV layers", async () => {
    const whiteout = await Whiteout();
    const M = whiteout.module;
    const positions = new Float32Array([0, 0, 0, 1, 0, 0]);
    const uv0       = new Float32Array([0, 0, 1, 1]);
    const uv1       = new Float32Array([0.1, 0.2, 0.3, 0.4]);

    const builder = new M.UtilsVertexBufferBuilder();
    try {
        const cls = M.UtilsAttributeClass;
        const enc = M.UtilsAttributeEncoding;
        builder.declareFloatAttribute(positions, 3, cls.Position, enc.Float32, 0);
        builder.declareFloatAttribute(uv0,       2, cls.UV,       enc.Float16, 0);
        builder.declareFloatAttribute(uv1,       2, cls.UV,       enc.Float16, 0);

        const buf = builder.build();
        try {
            assert.equal(buf.UVsNum(), 2);
        } finally { buf.delete(); }
    } finally { builder.delete(); }
});

test("utils — hasVertexColors flips on Color attribute", async () => {
    const whiteout = await Whiteout();
    const M = whiteout.module;
    const positions = new Float32Array([0, 0, 0]);

    // Without color.
    let builder = new M.UtilsVertexBufferBuilder();
    builder.declareFloatAttribute(positions, 3,
        M.UtilsAttributeClass.Position, M.UtilsAttributeEncoding.Float32, 0);
    let buf = builder.build();
    try { assert.equal(buf.hasVertexColors(), false); }
    finally { buf.delete(); builder.delete(); }

    // With color.
    const colors = new Float32Array([1.0, 0.5, 0.25, 1.0]);
    builder = new M.UtilsVertexBufferBuilder();
    builder.declareFloatAttribute(positions, 3,
        M.UtilsAttributeClass.Position, M.UtilsAttributeEncoding.Float32, 0);
    builder.declareFloatAttribute(colors, 4,
        M.UtilsAttributeClass.Color, M.UtilsAttributeEncoding.UNorm8, 0);
    buf = builder.build();
    try { assert.equal(buf.hasVertexColors(), true); }
    finally { buf.delete(); builder.delete(); }
});


// ── In-memory FS ────────────────────────────────────────────────────────

test("InMemoryFileSystem accepts files and normalises slashes", async () => {
    const whiteout = await Whiteout();
    const fs = new whiteout.InMemoryFileSystem();
    try {
        fs.addFile("a/b.bin", new Uint8Array([1, 2, 3]));
        assert.equal(fs.fileCount(), 1);
        assert.equal(fs.fileExists("a/b.bin"), true);
        assert.equal(fs.fileExists("a\\b.bin"), true);
        assert.equal(fs.fileExists("missing"), false);
    } finally {
        fs.delete();
    }
});
