# RapidJSON vendoring notes

- Upstream: https://github.com/Tencent/rapidjson, tag **v1.1.0** (MIT, `license.txt` preserved).
- Vendored at `third_party/rapidjson` because OCCT's `RWGltf_CafWriter` /
  `RWGltf_CafReader` / `GltfJsonParser` require RapidJSON headers (`HAVE_RAPIDJSON`),
  and OCCT normally supplies them through `find_package(RapidJSON)`.

## Local patch

One compatibility change is applied to `include/rapidjson/document.h`:
`GenericStringRef` copy-assignment of const members, the upstream post-release fix needed for
clang-19 (Emscripten 3.1.69). Without it, OCCT's glTF JSON reader/writer classes fail to compile.

This patch does not change the RapidJSON API or behaviour on the OCCT code paths used here.
On later RapidJSON versions this patch can be dropped and the include path repointed with:

```
cmake ... -DOCCT_RAPIDJSON_INCLUDE_DIR=<dir containing rapidjson/rapidjson.h>
```
