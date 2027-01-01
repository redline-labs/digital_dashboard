---
title: Third-party libraries
parent: Reference
nav_order: 2
---

# Third-party libraries

Everything below is fetched and built by CMake during the configure step; none
of it needs to be installed first. The pins live in `third_party/*.cmake`, one
file per dependency, and this table is checked against them. Each dependency's
licence text is copied into `build/licenses/<name>/` by the same step, with a
`fetch_info.txt` recording what was fetched from where.

Qt 6 and FFmpeg are the exceptions: they are found on the system, not fetched.
So are OpenSSL and zlib.

| Library | Version | Licence | What it is used for | Patched |
|---|---|---|---|---|
| [Qt 6](https://www.qt.io/) | system | LGPL v3 / commercial | GUI, multimedia, the RHI the map renders through | no |
| [FFmpeg](https://ffmpeg.org/) | system | LGPL v2.1+ | H.264/HEVC and AAC decoding for CarPlay and scope's video panel | no |
| [capnproto](https://github.com/capnproto/capnproto) | v1.6.1 | MIT | Every message on the bus | no |
| [zenoh](https://github.com/eclipse-zenoh/zenoh) | the revision in zenoh-c's `Cargo.lock` | EPL-2.0 / Apache-2.0 | The pub/sub and query transport (Rust crate, built by cargo) | no |
| [zenoh-c](https://github.com/eclipse-zenoh/zenoh-c) | `main` at 9608340e, for zenoh#2897 | EPL-2.0 / Apache-2.0 | The C API over the crate | no |
| [zenoh-cpp](https://github.com/eclipse-zenoh/zenoh-cpp) | `main` at b68b65b4 (1.10.2) | EPL-2.0 / Apache-2.0 | The C++ binding the tree uses | no |
| [zenoh-pico](https://github.com/eclipse-zenoh/zenoh-pico) | 1.10.2 | EPL-2.0 / Apache-2.0 | The browser's zenoh client, compiled to wasm for the web console. Never linked on the board -- that is zenoh-c's job | yes: `patches/zenoh_pico_emscripten_stddef.patch`, `patches/zenoh_pico_emscripten_ws_closed_link.patch` |
| [spdlog](https://github.com/gabime/spdlog) | v1.17.0 | MIT | Logging | yes: `patches/spdlog_tweakme.patch` |
| [nlohmann/json](https://github.com/nlohmann/json) | 3.12.0 (`55f9368`) | MIT | JSON for configs, the agent interface and tool output | no |
| [yaml-cpp](https://github.com/jbeder/yaml-cpp) | 0.9.0 | MIT | Layout and node configuration files | yes: `patches/yaml-cpp_precision_sign_conversion.patch` |
| [cxxopts](https://github.com/jarro2783/cxxopts) | 3.3.1 (`44380e5`) | MIT | Command-line parsing | no |
| [exprtk](https://github.com/ArashPartow/exprtk) | `1e4a80b` | MIT | The expression parser behind every data source | no |
| [libusb-cmake](https://github.com/libusb/libusb-cmake) | v1.0.30-0 | LGPL v2.1+ | PCAN and MoTeC CAN adapters, the CarPlay USB path | no |
| [hidapi](https://github.com/libusb/hidapi) | 0.16.0 | BSD-3 / GPL v3 (dual) | The MCP2221A USB-to-I2C bridge | no |
| [mcap](https://github.com/foxglove/mcap) | releases/cpp/v2.2.0 | MIT | The recording format `bag` writes and reads | yes: `patches/mcap_zstd_default_level.patch` |
| [lz4](https://github.com/lz4/lz4) | v1.12.0 | BSD-2 | MCAP chunk compression | no |
| [zstd](https://github.com/facebook/zstd) | v1.6.0 | BSD-3 / GPL v2 (dual) | MCAP chunk compression | no |
| [LZMA SDK](https://github.com/ip7z/7zip) | 26.07 (`C/`, seven files) | public domain | LZMA and PPMd, for the configuration PDM Manager stores in a PDM | no |
| [bzip2](https://gitlab.com/bzip2/bzip2) | 1.0.8 | bzip2 licence (BSD-like) | The same, for the ones it stored with bzip2 | no |
| [sqlite3](https://www.sqlite.org/) | 3.55.0 (amalgamation) | public domain | `.mbtiles` archives | no |
| [earcut.hpp](https://github.com/mapbox/earcut.hpp) | v3.2.5 | ISC | Polygon tessellation for map tiles | no |
| [cpp-httplib](https://github.com/yhirose/cpp-httplib) | v0.73.0 | MIT | The web console's HTTP server. Header-only, and its ContentReader streams a ~338 MB RAUC bundle to disk instead of buffering it | no |
| [Eigen](https://gitlab.com/libeigen/eigen) | 5.0.1 | MPL-2.0 | Linear algebra for the state estimator's factor graph | no |
| [asmjit](https://github.com/asmjit/asmjit) | `master` at dffe1b42; it has no releases | Zlib | The code emitter behind the simulators' JITs | no |
| [Ghidra](https://github.com/NationalSecurityAgency/ghidra) | 12.2, the decompiler's C++ only | Apache-2.0 | C from a simulated board's firmware, for `sim study` | yes: `patches/ghidra_short_call_argument.patch` |

The dashboard itself is GPL-3.0-or-later; see `COPYING` and `NOTICE` in the
repository. The CarPlay stack was ported from
[LIVI](https://github.com/f-io/LIVI), also GPL-3.0-or-later.
