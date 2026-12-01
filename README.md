# cascadia-occt-wasm

Reproducible **OpenCASCADE Technology (OCCT) 8.0.2 → WebAssembly** build used by the Cascadia PLM
CAD pipeline. Two variants are produced from one project:

| Variant | Artifacts | Purpose |
|---|---|---|
| **importer** (default) | `occt-import-js.js`, `occt-import-js.wasm` | STEP / IGES / BREP → JSON meshes (fork of [kovacsv/occt-import-js](https://github.com/kovacsv/occt-import-js), MIT) |
| **converter** (`-DOCCT_BUILD_CONVERTER=ON`) | `occt-convert.js`, `occt-convert.wasm` | STEP / IGES bytes → **GLB** file (XCAF reader + tessellation + `RWGltf_CafWriter`), including assembly names/colours, optionally plus a **PNG thumbnail** rendered by a built-in CPU rasteriser (no OpenGL/Xvfb/browser) |

Both run in Node.js and in browsers (WebAssembly + `-fwasm-exceptions`).

## Pinned components

| Component | Version / pin |
|---|---|
| OCCT | tag **`V8_0_2`**, commit `83f9abe9477af36e4ca218e1468068aed052779f` |
| Emscripten SDK | **3.1.69** |
| RapidJSON (converter only) | **v1.1.0** vendored at `third_party/rapidjson` (MIT) |
| C++ standard | C++17 |
| Wrapper base | `occt-import-js` fork (MIT), with OCCT 8 layout + converter patches |

## Prebuilt artifacts

`dist/` contains the release artifacts with `dist/SHA256SUMS`:

```bash
sha256sum -c dist/SHA256SUMS        # Linux
Get-FileHash dist/*.wasm -Algorithm SHA256   # Windows PowerShell
```

## Use from Node.js

**Import (STEP/IGES/BREP → JSON meshes)**

```js
const factory = require('./dist/occt-import-js.js');
const occt = await factory();
const bytes = new Uint8Array(fs.readFileSync('part.step'));
const result = occt.ReadStepFile(bytes, null);
// result: { success, root: { name, children, meshes }, meshes: [...], materials: [...] }
```

**Convert (STEP/IGES → GLB)**

The converter writes the GLB into the Emscripten memory filesystem; read it back with `Module.FS`:

```js
const factory = require('./dist/occt-convert.js');
const occt = await factory();
const bytes = new Uint8Array(fs.readFileSync('part.step'));
const ptr = occt._malloc(bytes.length);
occt.HEAPU8.set(bytes, ptr);

const rc = occt.ConvertStepToGlb(ptr, bytes.length, '/tmp/model.glb', 0.5); // 0 == ok
const glb = occt.FS.readFile('/tmp/model.glb');   // Uint8Array (GLB container)
occt.FS.unlink('/tmp/model.glb');
occt._free(ptr);
```

`ConvertStepToGlb` / `ConvertIgesToGlb` return `0` on success, non-zero for read / transfer /
empty-shape / write / exception / invalid-input failures.
### Thumbnail (PNG) in the same call

`ConvertStepToGlbWithThumbnail` / `ConvertIgesToGlbWithThumbnail` write the GLB **and** a PNG
preview in one pass:

```js
const rc = occt.ConvertStepToGlbWithThumbnail(
    ptr, bytes.length, '/tmp/model.glb', '/tmp/model.png', 512, 512, 0.5);
const png = occt.FS.readFile('/tmp/model.png');   // 8-bit RGB PNG, opaque background
```

The thumbnail is rendered inside the wasm module by a CPU rasteriser:

* fixed isometric orthographic view (eye direction `(1, -1, 0.8)`, world up `+Z`), auto-framed
  from the model bounding box with a 10% margin;
* z-buffer, two-sided flat Lambert shading (headlight + 0.35 ambient fill), no back-face culling;
* per-face XCAF colours (else per-solid, else per-label, else neutral CAD grey 0.72);
* 2x2 supersampling (1024x1024 internal for 512x512 output) then box downsampling;
* opaque `#F3F4F6` background, sRGB output, deterministic (two runs produce identical PNG bytes);
* cost is typically 0.3-0.6 s for ~1M triangles at 512x512, and 1.44 s for the 91.6 MB IGES
  reference model.

Return codes are shared with the GLB-only entry points: `0` success, `1` read failure,
`2` transfer failure, `3` empty shape, `4` GLB write failure, `5` exception, `6` invalid input,
`7` **thumbnail failed but the GLB was written successfully**.
Diagnostics: `GetLastThumbnailMs()` and `GetLastThumbnailBreakdown()` return the duration and the
per-phase timings (`labels/count/fill/raster/png`) of the last thumbnail pass.

## Memory and large models

The artifacts are **wasm32** builds, so the hard address-space ceiling is **4 GiB** per module
instance. The converter variant is linked with:

| Link flag | Value | Why |
|---|---|---|
| `-sMAXIMUM_MEMORY` | `4294967296` (4 GiB) | STEP/IGES models of tens of MB need 2-3 GiB of wasm heap |
| `-sSTACK_SIZE` | `67108864` (64 MiB) | safety margin for deeply nested assemblies in the importers |
| `-sINITIAL_MEMORY` | `268435456` (256 MiB) | must exceed the stack; fewer growth steps for big models |

The importer variant keeps the smaller defaults (`STACK_SIZE=10MB`, 2 GiB memory ceiling).
4 GiB wasm memory requires a 64-bit desktop **Node** process or a desktop browser; the server-side
PDM path is Node, which is the supported large-model environment.

Measured limits (Windows, 16 cores, `-Oz`, single-threaded wasm):

| Input | Result | Peak wasm heap | Notes |
|---|---|---|---|
| 17.5 MB STEP (gear tank) | rc 0, GLB 12,340,756 B, 102 nodes / 85 meshes / 953,678 tris | ~0.9 GiB | GLB + 512² PNG ~15-28 s |
| 53.3 MB STEP (plasma CNC master assembly) | rc 0, GLB 25,022,380 B, 667 nodes / 555 meshes / 1,005,471 tris | ~2.3 GiB | ~45-60 s; a few benign `RWGltf_CafWriter skipped node ... without geometry data` warnings |
| 91.6 MB IGES (241,057 entities) | rc 0, GLB 25,112,176 B, 627 nodes / 551 meshes / 53 materials / 1,009,971 tris | ~2.8 GiB | ~72 s GLB-only / ~114 s with PNG; same benign empty-node warnings |

With a 2 GiB ceiling the large models abort with a wasm OOB trap (`memory access out of bounds`)
during the import/transfer phase instead of returning a clean error, which is why 4 GiB is required.
wasm64 (`-sMEMORY64=1`) is a possible Node-only future variant if >4 GiB is ever needed (bigger
pointers, some slowdown, newer runtime support); it only raises the ceiling, so memory-conscious
import remains the primary lever.

Recommendation for the PDM: run **one conversion at a time** per process; for a 53-91 MB model
budget ~3 GiB RSS for the wasm instance plus the Node process overhead (~0.2 GiB). `deflectionMm` controls tessellation
(0.5 mm is a good viewer default). The GLB carries the XCAF assembly tree and materials.

## Build from source

Prerequisites: Git, CMake ≥ 3.13, Python 3 (for emsdk), and network access to fetch OCCT and emsdk
(the scripts install Emscripten 3.1.69 into `./emsdk` on first run).

**Windows (PowerShell 7)**

```powershell
./scripts/fetch-occt.ps1
./scripts/build-windows.ps1            # importer -> build/wasm/Release + dist/
./scripts/build-windows.ps1 -Converter # converter -> build/wasm-convert/Release + dist/
```

**Linux / macOS**

```bash
./scripts/fetch-occt.sh
./scripts/build-linux.sh            # importer
./scripts/build-linux.sh --converter # converter
```

Notes:
- OCCT sources are fetched into `occt/` (git-ignored) and the commit is verified against the pin.
- On Windows, a writable `TEMP` is required: the script redirects `TEMP`/`TMP` to `build/tmp`.
- The build compiles ~4,900 OCCT translation units at `-Oz`; expect ~15–20 minutes on 16 cores.
- The link step uses a response file (`tools/cmake/gen_link_response.cmake`) to stay under the
  Windows ~8K command-line limit; headers are staged into one flat include directory for the same
  reason.
- Outputs are deterministic: a no-op relink reproduces identical SHA-256 hashes (verified for the
  committed `dist/` artifacts).

## Tests

```bash
node test/import.test.mjs     # importer: JSON shape, hierarchy, determinism
node test/convert.test.mjs    # converter: rc=0, GLB magic, node/mesh/material stats, determinism, PNG thumbnail
```

Fixtures: `test/cube.stp` (from the upstream `occt-import-js` test suite).

## CI

`.github/workflows/build.yml` rebuilds both variants on `ubuntu-latest` with Emscripten 3.1.69,
runs the Node tests, and verifies the committed `dist/` hashes. Artifacts are uploaded for download;
a tagged run can be used to publish releases. CI is manual (`workflow_dispatch`) plus on tags to
avoid burning minutes on every push, because a cold OCCT build is ~20–40 minutes.

## Licensing

- **Wrapper code** in this repository: MIT (see `LICENSE.md`), inherited from `occt-import-js`.
- **OCCT**: LGPL-2.1 with the Open CASCADE exception (`licenses/`), or a commercial OCCT licence.
  Distributing the `.wasm` is distribution of an OCCT-derived work: keep the licence texts and the
  build/source offer in this repository with the artifact (LGPL §6-style relink/replace obligations;
  the pinned OCCT source plus these scripts are that source offer).
- **RapidJSON**: MIT (`third_party/rapidjson/license.txt`).
- See `licenses/THIRD-PARTY-NOTICES.md`. This is not legal advice; get counsel before shipping the
  wasm inside a closed-source product.

## Repository layout

```
occt-import-js/src/        wrapper sources (importer + js-converter.cpp binding, stb_image_write.h PNG encoder)
third_party/rapidjson/     pinned header-only RapidJSON (converter only)
tools/cmake/               response-file link generator
scripts/                   fetch-occt + build scripts (Windows/Linux)
test/                      Node tests + fixtures
dist/                      committed prebuilt artifacts + SHA256SUMS
licenses/                  OCCT LGPL texts + third-party notices
```
