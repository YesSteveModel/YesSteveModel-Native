# Third-Party Licenses

This file inventories the third-party software used by ysm-ng. Standard
license names use SPDX identifiers. `AND` denotes combined terms and `OR`
denotes a choice offered by the upstream project.

> **Important:** This is an informational index. It does not reproduce every
> license, notice, attribution, or patent text and is not, by itself, a
> complete compliance bundle for source or binary distribution. Release
> artifacts must be reviewed separately and accompanied by all texts and
> attributions required by the dependencies they contain.

The dependency inventory is based on [`conanfile.py`](conanfile.py) and the
pinned sources in `third-party/*/conandata.yml`.

## Direct dependencies

| Component | Pinned source | License | Notes |
| --- | --- | --- | --- |
| [Abseil](https://github.com/abseil/abseil-cpp) | 20260817.0 | Apache-2.0 |  |
| [BLAKE3](https://github.com/BLAKE3-team/BLAKE3) | 1.8.7 | CC0-1.0 OR Apache-2.0 OR [Apache-2.0 WITH LLVM-exception](https://github.com/BLAKE3-team/BLAKE3/blob/f3149ec5bb5449af877ba20377a11008ff499fa2/LICENSE_A2LLVM) |  |
| [cglm](https://github.com/recp/cglm) | v0.9.7 | MIT |  |
| [cpu_features](https://github.com/google/cpu_features) | v0.11.0 | Apache-2.0 |  |
| [Crypto++ Modern](https://github.com/cryptopp-modern/cryptopp-modern) | 2026.12.0 | [BSL-1.0 AND BSD-3-Clause](https://github.com/cryptopp-modern/cryptopp-modern/blob/f62f71a598f1b184ad0de063f5f9b791bca25456/LICENSE) | Includes public-domain portions. |
| [JNI headers](third-party/jni/src) | local snapshot | [GPL-2.0-only WITH Classpath-exception-2.0](third-party/jni/src/jni.h) | `8.0.0` is a local recipe label; the exact upstream revision is not recorded. The headers contain license notices, but the standalone GPL and Classpath Exception texts are not stored in this repository. |
| [Jolt Physics](https://github.com/jrouwe/JoltPhysics) | v5.7.0 | [MIT](https://github.com/jrouwe/JoltPhysics/blob/cf16769bb0ede9c45d57d06068ff0689e9702f5c/LICENSE) | The local recipe patches platform build flags and routes the default allocator through mimalloc. |
| [libavif](https://github.com/AOMediaCodec/libavif) | v1.4.2 | BSD-2-Clause |  |
| [libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo) | 3.2.1 | [IJG](https://github.com/libjpeg-turbo/libjpeg-turbo/blob/7b4993786d856cbccabfc0ed2f923ba000e326cc/LICENSE.md) AND BSD-3-Clause | See the upstream [IJG notice](https://github.com/libjpeg-turbo/libjpeg-turbo/blob/7b4993786d856cbccabfc0ed2f923ba000e326cc/README.ijg); its binary attribution requirements apply to distributions that include this code. |
| [libspng](https://github.com/randy408/libspng) | v0.7.4 | BSD-2-Clause |  |
| [libwebp](https://github.com/webmproject/libwebp) | v1.6.0 | BSD-3-Clause | See upstream [PATENTS](https://github.com/webmproject/libwebp/blob/4fa21912338357f89e4fd51cf2368325b59e9bd9/PATENTS). |
| [libyuv](https://github.com/lemenkov/libyuv) | 3883727 | BSD-3-Clause | See upstream [PATENTS](https://github.com/lemenkov/libyuv/blob/3883727f99e069481e9324d22b2912ad0d25e619/PATENTS). |
| [LZMA SDK](https://github.com/sisong/lzma) | v26.02 | [LicenseRef-LZMA-SDK-Public-Domain](https://github.com/sisong/lzma/blob/e7cd7cab6da84a4567fd9216a641abedfa13f086/DOC/lzma-sdk.txt) | Upstream places the LZMA SDK in the public domain; no standard SPDX identifier precisely represents that statement. |
| [magic_enum](https://github.com/Neargye/magic_enum) | v0.10.0 | MIT |  |
| [mimalloc](https://github.com/microsoft/mimalloc) | v3.7.2 | MIT |  |
| [minizip-ng](https://github.com/zlib-ng/minizip-ng) | 4.2.2 | Zlib |  |
| [optional_ref](https://github.com/gharveymn/optional_ref) | 252f1fe | MIT |  |
| [Opus](https://github.com/xiph/opus) | v1.6.1 | BSD-3-Clause |  |
| [libogg](https://github.com/xiph/ogg) | v1.3.6 | BSD-3-Clause | Static generation dependency for libvorbis packet synthesis; YSM does not use libogg stream or sync state. |
| [libvorbis](https://github.com/xiph/vorbis) | v1.3.7 | BSD-3-Clause | Decoder core only; `libvorbisfile` and the encoder interface are not packaged. |
| [Proxy](https://github.com/ngcpp/proxy) | 4.1.0 | MIT |  |
| [pystring](https://github.com/imageworks/pystring) | v1.2.0 | BSD-3-Clause |  |
| [simdutf](https://github.com/simdutf/simdutf) | v9.5.1 | Apache-2.0 OR MIT | The package includes both upstream license texts. |
| [SpeexDSP](https://gitlab.xiph.org/xiph/speexdsp) | SpeexDSP-1.2.1 | BSD-3-Clause | Float resampler subset only. |
| [SQLite](https://sqlite.org) | 3.53.4 bundled in SQLiteCpp | [LicenseRef-SQLite-Public-Domain](third-party/sqlitecpp/licenses/SQLite-Public-Domain.txt) | Private static build from the pinned SQLiteCpp commit; no separate download. The package includes the public-domain notice. |
| [SQLiteCpp](https://github.com/SRombauts/SQLiteCpp) | df0a28ca9733f687ab7ce77f070c0df84368a45e (3.4.0) | MIT | Uses bundled SQLite with extension loading disabled; the package includes upstream LICENSE.txt. |
| [Tracy](https://github.com/wolfpld/tracy) | v0.15.0 | BSD-3-Clause AND BSD-2-Clause AND MIT | Includes LZ4 and concurrentqueue (BSD-2-Clause), and SPSCQueue (MIT). The mimalloc patch disables rpmalloc. |
| [yalantinglibs](https://github.com/alibaba/yalantinglibs) | 0.6.1 | Apache-2.0 | Upstream also provides a [NOTICE](https://github.com/alibaba/yalantinglibs/blob/8c1f2ea927a5a879046067a686599f825a370858/NOTICE). |
| [zlib-ng](https://github.com/zlib-ng/zlib-ng) | 2.3.3 | Zlib |  |
| [Zstandard](https://github.com/facebook/zstd) | v1.6.0 | BSD-3-Clause OR GPL-2.0-only |  |

## Transitive runtime dependencies

| Component | Pinned source | License | Pulled in by |
| --- | --- | --- | --- |
| [dav1d](https://github.com/videolan/dav1d) | 1.5.5 | BSD-2-Clause | libavif; see upstream [PATENTS](https://github.com/videolan/dav1d/blob/6c7bee685677fd997a431302be4fea8ea4017606/doc/PATENTS). |
| [SVT-AV1](https://gitlab.com/AOMediaCodec/SVT-AV1) | v4.3.0 | BSD-3-Clause-Clear | libavif, except on Android; see upstream [PATENTS](https://gitlab.com/AOMediaCodec/SVT-AV1/-/blob/e3d63405f9ba8219913a7276c2c47d10e5d022fe/PATENTS.md). |

## Test-only dependencies

| Component | Pinned source | License | Relationship |
| --- | --- | --- | --- |
| [Google Benchmark](https://github.com/google/benchmark) | v1.10.0 | Apache-2.0 | Direct test requirement. |
| [GoogleTest](https://github.com/google/googletest) | v1.18.0 | BSD-3-Clause | Direct test requirement. |
| [RE2](https://github.com/google/re2) | 2026-12-08 | BSD-3-Clause | Transitive requirement of GoogleTest. |

## Third-party code stored in this repository

| Component | Local file | Upstream reference | License | Notes |
| --- | --- | --- | --- | --- |
| floodyberry ChaCha/XChaCha reference | [`modules/legacy/src/format/envelope.cc`](modules/legacy/src/format/envelope.cc) | Historical YSM source snapshot; exact upstream commit not recorded | Public Domain OR MIT | The legacy importer contains a portable C++ implementation of the format-critical ChaCha/HChaCha operations and YSM state mutation, rather than the historical runtime-selected assembly library. |
| CityHash 1.1.1 historical YSM fork | [`modules/legacy/src/v3/codec/modified_city_hash.cc`](modules/legacy/src/v3/codec/modified_city_hash.cc) | Historical YSM source snapshot; exact upstream commit not recorded | MIT | Only the 64-bit format-critical implementation is retained. The historical constants and `uint128` field order are intentionally preserved. The complete license text is embedded in the local source. |
| STX `CStringView` | [`modules/core/src/c_string_view.h`](modules/core/src/c_string_view.h) | [STX CStringView](https://github.com/lamarrr/STX) | MIT | The local file identifies STX as its source; the exact imported revision is not recorded. |

## Exclusions

This inventory excludes build tools, compilers, C and C++ runtimes,
Windows synchronization libraries, operating-system frameworks, and other
system-provided components. Their terms are determined by the build and target
environments rather than the dependency recipes in this repository.

## Maintenance

Update this file in the same change whenever a dependency, pinned source,
license, notice, patent file, or stored third-party source is added, removed,
or changed. Show recorded tags; use commits only when no tag is recorded. Link
component names to source repositories or local snapshots; do not infer an
upstream revision.
