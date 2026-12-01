// Importer smoke test: STEP -> JSON meshes via dist/occt-import-js.js
// Run: node test/import.test.mjs
import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const root = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const dist = path.join(root, 'dist', 'occt-import-js.js');
const fixture = path.join(root, 'test', 'cube.stp');

function fail(message) {
  console.error('FAIL: ' + message);
  process.exit(1);
}

if (!fs.existsSync(dist)) fail('missing dist/occt-import-js.js (build the importer first)');
if (!fs.existsSync(fixture)) fail('missing test/cube.stp');

const factory = require(dist);
const occt = await factory();
const bytes = new Uint8Array(fs.readFileSync(fixture));

const t0 = performance.now();
const first = occt.ReadStepFile(bytes, null);
const ms = Math.round(performance.now() - t0);

if (!first || first.success !== true) fail('ReadStepFile did not succeed');
if (!first.root) fail('no root node');
let nodes = 0;
let meshesWithIndex = 0;
const walk = (n) => {
  nodes++;
  if (n.meshes && n.meshes.length > 0) meshesWithIndex++;
  for (const c of n.children || []) walk(c);
};
walk(first.root);
if (!Array.isArray(first.meshes) || first.meshes.length === 0) fail('no meshes in result');
const indexed = first.meshes.filter((m) => m.index && (m.index.array || Array.isArray(m.index)));
if (indexed.length === 0) fail('meshes have no triangle indices');
if (nodes < 1) fail('empty node tree');

const second = occt.ReadStepFile(bytes, null);
const jsonA = JSON.stringify({ r: first.root, m: first.meshes.map((m) => m.index && (m.index.array ? Array.from(m.index.array) : m.index)) });
const jsonB = JSON.stringify({ r: second.root, m: second.meshes.map((m) => m.index && (m.index.array ? Array.from(m.index.array) : m.index)) });
if (jsonA !== jsonB) fail('import is not deterministic across two runs');

console.log(JSON.stringify({ ok: true, ms, nodes, meshes: first.meshes.length, triangles: countTriangles(first), materials: (first.materials || []).length }, null, 2));

function countTriangles(result) {
  let tris = 0;
  for (const m of result.meshes) {
    const idx = m.index;
    if (idx && idx.array) tris += idx.array.length / 3;
    else if (idx && typeof idx.length === 'number') tris += idx.length / 3;
  }
  return Math.round(tris);
}
