// SPDX-License-Identifier: BSD-3-Clause
// TypeScript usage smoke test — type-check only, no runtime.
//
// Verifies the generated `.d.ts` shape matches how callers actually use
// the library. Run via:
//
//     npx tsc -p tsconfig.dts-check.json
//
// (already wired to include this file; if any usage below stops type-
// checking, the codegen has regressed.)

import type {
    WhiteoutAPI, MdxNamespace, M2Namespace, M3Namespace,
    Vector3f, Quaternion, Texture, EnumValue,
} from "../../packages/js-ts/index";
import type * as mdx from "../../packages/js-ts/types/mdx";


// ── 1. Constructing types feels natural ────────────────────────────────

declare const whiteout: WhiteoutAPI;

const bone:     mdx.Bone     = new whiteout.mdx.Bone();
const sequence: mdx.Sequence = new whiteout.mdx.Sequence();
const layer:    mdx.Layer    = new whiteout.mdx.Layer();

// Field access is type-checked.
sequence.name          = "Stand";
sequence.intervalStart = 0;
sequence.intervalEnd   = 33;
sequence.flags         = whiteout.mdx.SequenceFlag.NonLooping;

// Math types come through as plain JS objects.
const pivot: Vector3f = { x: 0, y: 1, z: 2 };
sequence.extent = {
    boundsRadius: 5,
    minimum: { x: -1, y: -1, z: -1 },
    maximum: pivot,
};


// ── 2. Constants and sentinels are reachable ──────────────────────────

bone.node.parentId     = whiteout.mdx.NoParent;          // type: number
bone.geosetId          = whiteout.mdx.MultipleGeosets;
bone.geosetAnimationId = whiteout.mdx.MultipleGeosets;


// ── 3. Enums offer autocomplete + per-enum branding ───────────────────

layer.filterMode = whiteout.mdx.LayerFilterMode.Blend;
layer.shader     = whiteout.mdx.LayerShaderType.HD;

// Bitwise composition via the helper (raw `|` would yield NaN on enum
// wrappers).
const composed: number = whiteout.flags(
    whiteout.mdx.NodeFlag.Bone,
    whiteout.mdx.NodeFlag.Billboarded,
);


// ── 4. A model is a plain value: arrays of objects ────────────────────

bone.geosetId = 0;
const model = whiteout.mdx.Model();
model.modelName = "test";
model.bones.push(bone);
const len: number = model.bones.length;
const first: mdx.Bone = model.bones[0];

// Bytes out are a Uint8Array; any buffer goes in.
const written: Uint8Array = whiteout.mdx.write(model);
const reread: mdx.Model = whiteout.mdx.parse(written.buffer, { strict: true });


// ── 4b. Failures throw; services are disposable ───────────────────────

try {
    whiteout.mdx.parse(new Uint8Array(4));
} catch (e) {
    if (e instanceof whiteout.ParseError) {
        const issues: string[] = e.issues;
    }
}
const parser: mdx.Parser = new whiteout.mdx.Parser();
const parsed: mdx.Model = parser.parse(written);           // one name, overloads
const fromDisk: mdx.Model = parser.parse("model.mdx");
parser[Symbol.dispose]();


// ── 5. Texture surface ────────────────────────────────────────────────

declare const blpBytes: Uint8Array;
const tex: Texture = whiteout.blp.parse(blpBytes);
const w: number = tex.width();
const h: number = tex.height();
const pngBytes: Uint8Array = whiteout.png.write(tex);


// ── 6. M2 multi-file parse ────────────────────────────────────────────

declare const m2Files: Record<string, Uint8Array>;
const m2model = whiteout.m2.parse(m2Files, "models/character.m2");
const m2Bone: any = new whiteout.m2.Bone();


// ── 7. Track instantiations are typed ─────────────────────────────────

const track: mdx.TrackQuaternion = whiteout.mdx.TrackQuaternion();
track.isUsed    = true;
track.keyCount  = 2n;                                   // 64-bit: a bigint
track.keys      = new Float32Array([0, 0, 0, 1]);       // four per key
const q: Quaternion = { x: 0, y: 0, z: 0, w: 1 };


// All the references above MUST type-check. If `tsc` fails, the public
// surface has drifted from the codegen output.
export {};
