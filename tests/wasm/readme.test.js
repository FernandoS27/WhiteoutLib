// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// The examples in the two package READMEs run (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md
// P7.2). A ```js block that imports the package runs as a module, in a folder
// holding the files it reads; any other block (a fragment, or one after
// `<!-- readme: not run, ... -->`) is only checked for syntax.

import { test } from "node:test";
import { execFileSync } from "node:child_process";
import { mkdtempSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { Whiteout } from "../../packages/js-node/index.js";

const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
const PACKAGES = {
    "whiteout-wasm": path.join(repo, "packages/js-ts/index.js"),
    "whiteout-node": path.join(repo, "packages/js-node/index.js"),
};
const READMES = ["bindings/templates/js-ts/README.md", "bindings/templates/js-node/README.md"];

function blocks(readme) {
    const text = readFileSync(path.join(repo, readme), "utf8").replace(/\r\n/g, "\n");
    const re = /(<!-- readme: not run[^>]*-->\s*)?^```js\n([\s\S]*?)^```/gm;
    const out = [];
    for (let m; (m = re.exec(text)); ) {
        out.push({
            line: text.slice(0, m.index + (m[1] ?? "").length).split("\n").length,
            code: m[2],
            run: !m[1] && /from "whiteout-(wasm|node)"/.test(m[2]),
        });
    }
    return out;
}

// The files the examples read, written with the Node build.
async function folder() {
    const dir = mkdtempSync(path.join(tmpdir(), "whiteout-readme-"));
    const w = await Whiteout();
    const model = w.mdx.Model();
    model.modelName = "Footman";
    writeFileSync(path.join(dir, "model.mdx"), w.mdx.write(model));
    const tex = w.texture.create2D(w.PixelFormat.RGBA8, 4, 4);
    try {
        writeFileSync(path.join(dir, "texture.blp"), w.blp.write(tex));
        writeFileSync(path.join(dir, "source.png"), w.png.write(tex));
    } finally {
        tex.delete();
    }
    mkdirSync(path.join(dir, "models"));
    const m2 = w.m2.Model();
    m2.skinProfiles.push(w.m2.SkinProfile());
    m2.numSkinProfiles = 1;
    const fs = new w.OsFileSystem(path.join(dir, "models"));
    const writer = new w.m2.Writer();
    try {
        writer.write(fs, "character.m2", m2);   // and character00.skin
    } finally {
        writer.delete();
        fs.delete();
    }
    const archive = w.mpq.Storage.create(w.mpq.CreateOptions());
    try {
        archive.writeFile("textures/character/footman.blp",
                          readFileSync(path.join(dir, "texture.blp")), w.mpq.WriteOptions());
        w.mpq.saveTo(archive, path.join(dir, "war3.mpq"));
    } finally {
        archive.delete();
    }
    return dir;
}

const dir = await folder();
let n = 0;
for (const readme of READMES) {
    for (const block of blocks(readme)) {
        test(`${readme}:${block.line}`, async () => {
            let code = block.code;
            for (const [name, target] of Object.entries(PACKAGES)) {
                code = code.replaceAll(`"${name}"`, JSON.stringify(pathToFileURL(target).href));
            }
            const file = path.join(dir, `example_${n++}.mjs`);
            writeFileSync(file, code);
            if (!block.run) {
                execFileSync(process.execPath, ["--check", file]);
                return;
            }
            process.chdir(dir);
            await import(pathToFileURL(file).href);
        });
    }
}
