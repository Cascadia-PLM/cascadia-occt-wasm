// Converter smoke test: STEP -> GLB via dist/occt-convert.js (Emscripten MEMFS output).
// Run: node test/convert.test.mjs
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const root = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const dist = path.join(root, 'dist', 'occt-convert.js');
const fixture = path.join(root, 'test', 'cube.stp');

function fail(message) {
  console.error('FAIL: ' + message);
  process.exit(1);
}

if (!fs.existsSync(dist)) {
  console.log('SKIP: dist/occt-convert.js not present (build with -DOCCT_BUILD_CONVERTER=ON)');
  process.exit(0);
}
if (!fs.existsSync(fixture)) fail('missing test/cube.stp');

function glbStats(buffer) {
  const buf = Buffer.from(buffer);
  if (buf.readUInt32LE(0) !== 0x46546c67) throw new Error('not a GLB (bad magic)');
  const total = buf.readUInt32LE(8);
  let offset = 12;
  let gltf = null;
  while (offset < total) {
    const len = buf.readUInt32LE(offset);
    const type = buf.readUInt32LE(offset + 4);
    const data = buf.subarray(offset + 8, offset + 8 + len);
    if (type === 0x4e4f534a) gltf = JSON.parse(data.toString('utf8'));
    offset += 8 + len;
  }
  const accessors = gltf.accessors || [];
  let triangles = 0;
  for (const mesh of gltf.meshes || []) {
    for (const prim of mesh.primitives || []) {
      const idx = prim.indices;
      if (idx !== undefined && accessors[idx]) triangles += Math.floor((accessors[idx].count || 0) / 3);
    }
  }
  return {
    nodes: (gltf.nodes || []).length,
    meshes: (gltf.meshes || []).length,
    materials: (gltf.materials || []).length,
    triangles,
    generator: gltf.asset && gltf.asset.generator,
    nodeNames: (gltf.nodes || []).map((n) => n.name).filter(Boolean).slice(0, 8),
  };
}

const factory = require(dist);
const occt = await factory();
const bytes = new Uint8Array(fs.readFileSync(fixture));
const ptr = occt._malloc(bytes.length);
occt.HEAPU8.set(bytes, ptr);

const run = (outPath) => {
  const rc = occt.ConvertStepToGlb(ptr, bytes.length, outPath, 0.5);
  if (rc !== 0) fail('ConvertStepToGlb returned ' + rc);
  const glb = occt.FS.readFile(outPath);
  occt.FS.unlink(outPath);
  return Buffer.from(glb);
};

const t0 = performance.now();
const glb = run('/tmp/cube-a.glb');
const ms = Math.round(performance.now() - t0);
const shaA = crypto.createHash('sha256').update(glb).digest('hex');
const shaB = crypto.createHash('sha256').update(run('/tmp/cube-b.glb')).digest('hex');
if (shaA !== shaB) fail('conversion is not deterministic across two runs');

const stats = glbStats(glb);
if (stats.nodes < 1) fail('GLB has no nodes');
if (stats.meshes < 1) fail('GLB has no meshes');
if (stats.triangles < 1) fail('GLB has no triangles');

// GLB + PNG thumbnail in one call.
const thumbRc = occt.ConvertStepToGlbWithThumbnail(
  ptr, bytes.length, '/tmp/cube-thumb.glb', '/tmp/cube.png', 128, 128, 0.5);
if (thumbRc !== 0) fail('ConvertStepToGlbWithThumbnail returned ' + thumbRc);
const png = Buffer.from(occt.FS.readFile('/tmp/cube.png'));
occt.FS.unlink('/tmp/cube.png');
occt.FS.unlink('/tmp/cube-thumb.glb');
if (png.readUInt32BE(0) !== 0x89504e47) fail('thumbnail is not a PNG');
const pngWidth = png.readUInt32BE(16);
const pngHeight = png.readUInt32BE(20);
if (pngWidth !== 128 || pngHeight !== 128) fail('thumbnail size mismatch ' + pngWidth + 'x' + pngHeight);
const thumbnailMs = occt.GetLastThumbnailMs();
if (typeof thumbnailMs !== 'number' || !(thumbnailMs > 0)) fail('GetLastThumbnailMs returned ' + thumbnailMs);

// STL parity export (binary + ascii).
const stlBinPath = '/tmp/cube.bin.stl';
const stlBinRc = occt.ConvertStepToStl(ptr, bytes.length, stlBinPath, 0.5, true);
if (stlBinRc !== 0) fail('ConvertStepToStl(binary) returned ' + stlBinRc);
const stlBin = Buffer.from(occt.FS.readFile(stlBinPath));
occt.FS.unlink(stlBinPath);
if (stlBin.length < 84) fail('binary STL too short');
const stlTriangles = stlBin.readUInt32LE(80);
if (stlTriangles < 1) fail('binary STL has no triangles');
if (stlBin.length !== 84 + 50 * stlTriangles) fail('binary STL size mismatch');

const stlAsciiPath = '/tmp/cube.ascii.stl';
const stlAsciiRc = occt.ConvertStepToStl(ptr, bytes.length, stlAsciiPath, 0.5, false);
if (stlAsciiRc !== 0) fail('ConvertStepToStl(ascii) returned ' + stlAsciiRc);
const stlAscii = Buffer.from(occt.FS.readFile(stlAsciiPath));
occt.FS.unlink(stlAsciiPath);
if (!/^\s*solid/i.test(stlAscii.toString('utf8', 0, 64))) fail('ascii STL missing solid header');
if (!stlAscii.includes('facet normal')) fail('ascii STL has no facets');

// Node name format selector is exposed and the default is InstanceOrProduct (3).
if (typeof occt.SetNodeNameFormat !== 'function') fail('SetNodeNameFormat is not exposed');
if (occt.GetNodeNameFormat() !== 3) fail('unexpected default node name format');
if (occt.SetNodeNameFormat(3) !== 3) fail('SetNodeNameFormat did not return the previous value');

occt._free(ptr);

console.log(JSON.stringify({
  ok: true, ms, glbBytes: glb.length, sha256: shaA, deterministic: true, ...stats,
  thumbnail: { width: pngWidth, height: pngHeight, bytes: png.length, thumbnailMs: Math.round(thumbnailMs) },
  stl: { binaryBytes: stlBin.length, triangles: stlTriangles, asciiBytes: stlAscii.length }
}, null, 2));
