# Third-party notices — cascadia-occt-wasm

This repository builds and redistributes derivatives of the following components.

## Open CASCADE Technology (OCCT) 8.0.2

- Source: https://github.com/Open-Cascade-SAS/OCCT, tag `V8_0_2`,
  commit `83f9abe9477af36e4ca218e1468068aed052779f`.
- License: GNU Lesser General Public License v2.1 **with the Open CASCADE exception**
  (`licenses/OCCT_LICENSE_LGPL_21.txt`, `licenses/OCCT_LGPL_EXCEPTION.txt`), or a commercial
  OCCT licence from Open Cascade SAS.
- The `.wasm` artifacts in `dist/` are compiled from OCCT sources. Redistributing them is
  redistribution of an LGPL-2.1 derived work: keep these licence texts and the source offer
  (the pinned OCCT source + the build scripts in this repository) alongside the artifacts,
  and preserve the ability to replace/relink the library.

## occt-import-js wrapper (MIT)

- Upstream: https://github.com/kovacsv/occt-import-js (MIT).
- This repository is a fork: OCCT 8 source layout, staged headers, response-file linking and
  the `js-converter.cpp` STEP/IGES → GLB binding. See `LICENSE.md`.

## RapidJSON v1.1.0 (MIT)

- Vendored header-only at `third_party/rapidjson` for the glTF writer, which OCCT's
  `RWGltf_CafWriter` requires (`HAVE_RAPIDJSON`).
- Licence: `third_party/rapidjson/license.txt`. One upstream post-release compatibility patch for clang-19 is applied (see `third_party/rapidjson/PATCHES.md`).

## Emscripten SDK 3.1.69 (MIT/University of Illinois)

Build-time toolchain only; not redistributed in `dist/`.

## Notes

- This notice is not legal advice. Products embedding these artifacts should have counsel review
  the LGPL obligations applicable to their distribution model.
