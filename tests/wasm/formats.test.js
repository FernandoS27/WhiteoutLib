// SPDX-License-Identifier: BSD-3-Clause
//
// Bytes parsed to a value and written again must be the bytes C++ writes
// with no value in between (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P5.3, per
// format): a field the value drops, or a conversion that rounds, shows here.
//
// The corpus files run when they are on disk (WHITEOUT_CORPUS, default the
// sibling checkout as WSL sees it) and are skipped otherwise.

import { test } from "node:test";
import { strict as assert } from "node:assert";
import { existsSync, readFileSync } from "node:fs";
import { Whiteout } from "../../packages/js-ts/index.js";

const CORPUS = process.env.WHITEOUT_CORPUS ?? "/mnt/c/Projects/WhiteoutLib/Corpus";
const FILES = [
    ["mdx", "MDL/WoWTest/lorthemar.mdx"],
    ["m3", "Conversions/Arthas/arthas/Assets/arthas.m3"],
    ["m3", "Conversions/footman_other/footman/Assets/footman.m3"],
];

function sameBytes(a, b) {
    return a.length === b.length && Buffer.compare(Buffer.from(a), Buffer.from(b)) === 0;
}

function throughValue(whiteout, format, bytes) {
    return whiteout[format].write(whiteout[format].parse(bytes));
}

test("a built MDX model writes the same through a value as in C++", async () => {
    const whiteout = await Whiteout();
    const mdx = whiteout.mdx;
    const model = mdx.Model();
    model.modelName = "Built";
    const seq = mdx.Sequence();
    seq.name = "Stand";
    seq.intervalEnd = 1000;
    model.sequences.push(seq);
    const bone = mdx.Bone();
    bone.node.name = "Root";
    bone.node.parentId = mdx.NoParent;
    bone.node.flags = mdx.NodeFlag.Bone;
    model.bones.push(bone);
    model.pivotPoints = new Float32Array([0, 0, 0]);

    const bytes = mdx.write(model);
    assert.ok(sameBytes(throughValue(whiteout, "mdx", bytes),
                        whiteout.module._wlNativeRoundTrip_mdx(bytes)));
});

test("a built M3 model writes the same through a value as in C++", async () => {
    const whiteout = await Whiteout();
    const model = whiteout.m3.Model();
    model.name = "Built";
    model.bones.push(whiteout.m3.Bone());
    const bytes = whiteout.m3.write(model);
    assert.ok(sameBytes(throughValue(whiteout, "m3", bytes),
                        whiteout.module._wlNativeRoundTrip_m3(bytes)));
});

for (const [format, rel] of FILES) {
    const path = `${CORPUS}/${rel}`;
    test(`${rel} writes the same through a value as in C++`,
         { skip: !existsSync(path) && "corpus not on disk" }, async () => {
        const whiteout = await Whiteout();
        const bytes = new Uint8Array(readFileSync(path));
        const native = whiteout.module[`_wlNativeRoundTrip_${format}`](bytes);
        assert.ok(native.length > 0);
        assert.ok(sameBytes(throughValue(whiteout, format, bytes), native));
    });
}
