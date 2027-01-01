# Working in this repository

Redline Labs digital dash: a Qt6 Widgets C++23 instrument cluster, a layout
editor for it, a live time-series visualizer, and a set of single-purpose nodes
that put vehicle data on a zenoh bus as Cap'n Proto messages.

## Build and test

```bash
cmake -S . -B build
cmake --build build -j8

ctest --test-dir build -L unit          # fast, deterministic; run this always
ctest --test-dir build -L gui           # constructs Qt widgets, forced offscreen
ctest --test-dir build -LE slow         # everything quick
```

`-DBUILD_TESTING=OFF` drops the test targets out of `all` (they stay declared).
`-DREDLINE_NATIVE_CODEGEN_DIR=<dir>` points the three code generators this build
runs on itself at host builds of the same tools, which a cross build needs — see
`cmake/NativeCodegen.cmake`.

Tests are plain `main()` programs registered with `add_project_test()`
(`cmake/ProjectTest.cmake`). **A test must fail by exit code** — a program that
prints and always returns 0 is a demo, and registering it makes a green run mean
nothing.

New code compiles with `-Werror -Wshadow -Wold-style-cast -Wswitch-enum
-Wsuggest-override -Wconversion -Wsign-conversion`, plus a block of flags that
makes clang here and GCC on the Yocto builder diagnose the same set; read its
comment in the root `CMakeLists.txt` before adding or removing one. **A warning
in our own code gets fixed, never downgraded** — only system and third-party
headers get waived.

**Fix a conversion warning with the right type before reaching for a cast.**
Index with `size_t`, do Qt geometry in `qreal`, time with
`std::chrono::duration<double>`, slice with `std::span`, and copy a capnp
`CanFrame` with `pub_sub::fromCapnp`/`toCapnp`. A `static_cast` is for a
conversion that is meant, at the one place it happens, with a comment when why
it is safe is not obvious. Vendored headers that warn get a patch under
`patches/`, as yaml-cpp has.

**Spell out every case in a `switch` over an enum.** Do not
dodge `-Wswitch-enum` by rewriting the switch as an if-chain, and do not add a
`default:` that swallows the cases you did not want to name — both throw away
the only thing that tells you where to look when a value is added to the enum.
If a trailing fallback is genuinely needed, put it after the last `case`, not in
a `default:`.

## How to prove a change works

It depends on what you changed, and the split is sharp.

### Non-GUI code — unit tests, and they are expected

Everything under `libs/` and `nodes/` is protocol parsing, framing, decoding,
maths and state machines. That is exactly what unit tests are good at, and this
tree already has ~30 of them. **A change there is not done without a test**, and
the test should exercise malformed input, not just the happy path: this codebase's
prior differential-testing runs only ever used well-formed input, so bad-input
handling is where the latent bugs still are.

Two habits worth keeping. Name tests `<component>_test_<subject>` and give them a
component label plus one of `unit` / `net` / `gui` / `slow`. And
**mutation-check a regression test** — revert the fix, confirm the test actually
fails, put it back. A test that passes against the bug is worse than none,
because it makes the bug look covered.

### The GUI apps — drive them and look

`dashboard`, `editor`, `scope` and `switchboard` are the GUI applications, and
they are what the agent control interface exists for. (`switchboard` calls the
services advertised on the bus; see `docs/apps/switchboard.md`.) A widget change is not done when it builds;
it is done when you have looked at it.

**The round trip before saying it works:**

1. Make the change and `cmake --build build`.
2. `app_restart(app="dashboard")` — picks up the new binary.
3. `zenoh_publish(...)` to drive the widget to a known state, or
   `widget_set_config(...)` to change how it is configured.
4. `ui_screenshot(target=...)` and **actually look at the image**.
5. `app_logs(...)` if anything is off — usually faster than guessing.

For layout work the editor closes the loop the whole way: build a layout with
`editor_add_widget` / `editor_palette_drag`, `editor_save` it to YAML, then
`app_launch` the dashboard on that file and screenshot the result. If the two
disagree, that is a real bug.

For `scope`, reach for `scope_sample_stats` before the screenshot. A picture
shows a line; that says what the line is made of -- sample counts, drops, and
the min/max actually received -- which is a far stronger statement and the one
a test can assert. `scope.stats` is the type-agnostic version, and it is the one
to use for anything that is not a plot: for a `table` panel it reports the value
behind each cell, the TEXT the cell prints (an enum reads as its name), and how
old the reading is. `docs/apps/scope.md` has the rest.

Scope can also be driven over a **recording** rather than the bus, which is the
faster loop when the data matters more than the timing: `bag record` a few
seconds, `scope.open_recording`, then seek to an exact instant and assert on
`scope_sample_stats`. Seeking **backwards** is the case worth checking -- a
buffer that kept the position it came from stays perfectly ordered and is
completely wrong, so the assertion is that `t_last` moved back, not that the
samples are in order.

GUI code that is *not* about pixels — selector parsing, message framing, a config
codec — still gets a plain unit test. `libs/agent_control/`'s own suites are the
model: pure logic under the `unit` label, widget-tree behaviour under `gui`.

**Read `docs/developing/agent-control.md` before using the tools.** It has every method, the
selector grammar, the coordinate contract, and the gotchas that otherwise cost an
afternoon — animated widgets defeating single-screenshot comparisons, zenoh
discovery seeing only live traffic, and what `accepted: false` and
`mouse_transparent` actually mean.

## Conventions

- **One classification table feeds both the tiles and the graph.**
  `map_rules::classify()` decides, from one tag parse, how a way is DRAWN and how
  it is ROUTED. A rule that lives in only one of them is the "route goes down a
  road that isn't drawn on the map" bug, and it costs a day before anyone
  suspects the cause. That single table is the whole reason `tools/map_build`
  exists rather than a Lua profile beside a C++ one.
- **`tools/` runs on the workstation and never ships; `nodes/` runs on the
  vehicle.** The boundary is what keeps a tool that holds tens of gigabytes of
  scratch state out of a deployment manifest. `sims/` is workstation-only too.
- **A simulator is the device, not a sim protocol.** `sims/` runs the device's
  own firmware and puts it on the topics, in the schema, that the real device's
  bridge would: every `serve` is `sims/host`'s `BoardServer`, which publishes
  each CAN port through can_zenoh's `BridgedChannel`, the same code `can_bridge`
  uses, so nothing downstream can tell. Do not give a simulator a socket or
  topic format of its own. A board gives the host a constexpr `BoardSpec`
  (`sims/host/board.h`: options, ports, named signals, a factory) and gets
  `serve`, `run`, its config keys and the shared agent methods from it.
  Every board does; what only it has are methods it adds beside them. The MCP
  server reads `sim list --json`, so a new board needs no edit there. A board's CPU
  (`sims/cpu/hc08`, `sims/cpu/e200`) schedules devices through
  `sims/common`'s `Timed` and `Schedule`, so the host and the board layers stay
  CPU-neutral.
- **`sims/` is sorted by what a thing is, not by who needed it first.** `cpu/`
  is a core; `soc/` is fixed silicon (cores plus on-die peripherals at their
  addresses, plus the boot ROM's work); `boards/` is the whole product -- its
  SoC, the parts on the PCB, and what is wired to them. A SoC or a board is
  never configured at run time: a variant or a respin is a new type, and its
  composition is described in constexpr tables checked by `static_assert`
  (memory map, interrupt wiring, the board's buses). The SoC maps its devices
  from the tables in its `map.h` (`common/soc_map.h`); a device never maps
  itself, because the checks see only what is in a table. On-die IP used by more than
  one SoC goes in `peripherals/`, a part on the PCB in `devices/`, an
  outside-world model (a load, a sensor) in `plant/`, and a firmware container
  format in `firmware/` -- each when its first user arrives, generalised only as
  far as the boards that exist need.
- **What an instruction does is written once**, in the core's
  `semantics.h`, over a domain: numbers (interpreter), IR nodes (JIT), P-code
  (decompiler). So the engines agreeing proves nothing about it any more; an
  operation there needs vectors from the manual in `test_semantics.cpp`. The
  C166's JIT keeps its own JBC, JNBS and SCXT, and the ARMv7's its UADD8, USUB8
  and a few of NEON's. The AArch64 JITs of the ARMv7 and the e200 are older than
  all this and keep their own of everything, and what NEON does with elements is
  not in the ARMv7's `semantics.h` (P-code has its name).
- **No target code in the tree.** The firmware a simulator runs is the
  vendor's, and any image built for an emulated part (a kernel, an M1
  application) is built and kept outside the tree; neither does what
  `pdmtool` reads off a unit (`*.hex`, `*.s19`, `dumps/` are ignored).
  Nor do annotations of it: `sim study` keeps those in the user's data
  directory, and its tests assemble their own program.
  An image is always named on the command line (`--firmware`, `--dump`), never
  by an environment variable; a test declares the same as a `mctest::Option`,
  which ctest passes from a CMake cache variable, and skips without it. A hardware
  description is structure, not code: `sims/boards/m150/board/topology/m150.cpp`
  holds the M150's, as tables we maintain (the vendor's description file is
  not in the tree and nothing regenerates from it). The PDM32's
  `pdm_v191.symbols.json`, `scan_table.inc` and `current_cal_dumped.h` are the
  one exception, kept for now; do not add another. See docs/sims/.
- **A new core, SoC or board follows `docs/developing/adding-a-simulator.md`.**
  One pattern, checked by `static_assert` where it can be. Where a part does not
  fit it, change the pattern for all of them rather than adapt around it.
- **Where samples come from is one interface.** `scope::DataSource` has two
  implementations -- the live bus and a recording -- and nothing above it knows
  which it has. Swapping between them (`ScopeSession::setSource()`) has ONE
  ordering rule: panels release their handles against the OLD source before the
  pointer moves, because a handle means nothing to a source that did not issue
  it. The session destroys the old source only after that, precisely so the
  releases have somewhere to go -- and replaces the recorder only after the
  source, because a review of the capture reads the recorder's buffer.
  `scope_test_session` pins both without a bus or a window.
- **A plotted buffer's times must be non-decreasing.**
  `SampleHistory::lowerBound()` is a binary search that assumes it and cannot
  detect otherwise -- it returns a plausible wrong index, and the autoscale, the
  decimation and the cursor readout all compute from the wrong samples with
  nothing logged. Scrubbing backwards is the operation that breaks it, which is
  why a seek clears before it refills.
- **Adding a scope panel** is a 3-step registration documented at the top of
  `apps/scope/include/scope/panel_registry.h`, and works the same way: one line in
  `SCOPE_PANEL_TABLE` and everything else follows. Panels decide for themselves
  what they will plot via `acceptsBinding()`, and hand a binding back via
  `bindingLabels()`/`removeBinding()`, so the signal browser, the drag, the
  context menu and the agent interface need no knowledge of panel types. A panel
  declares a reflected `config_t` AND
  a reflected `stats_t`; the second is not optional, because `scope.stats` and
  `scope.describe_stats` are served by visiting it and a panel without one would
  answer `{}` — which looks exactly like a working panel that has received
  nothing.
- **Not every stream is a number.** `DataSource::bind()` turns a message into a
  `double`; `bindRaw()` hands over the bytes. The raw path stays
  schema-agnostic — the consumer supplies a `RawClassifier` and the source stores
  its answer uninterpreted — because the moment that interface knows what a
  `CarPlayVideo` is, one panel's schema is in the interface every panel shares.
  Two flag bits are reserved: `kSeekPoint` ("you can start here") and `kPreamble`
  ("replay me before the seek point after me"). See `docs/apps/scope.md`.
- **Adding a widget** is a 4-step registration documented at the top of
  `libs/dashboard_widgets/include/dashboard/widget_registry.h`. Follow it exactly; several
  generated things (the config variant, the palette, the YAML decoder) derive
  from that one macro list. Widgets built this way are automatically inspectable
  and settable through `widget_*_config` — no extra work.
- **Pages hide; they never destroy.** A `page_stack` switches pages with
  `hide()`/`show()`, which is what keeps CarPlay's audio playing on another page
  and every hidden gauge's staleness current. Its pages live beside `config:` on
  `widget_config_t`, not in the reflected struct, so a rebuild through
  `widget.set_config` must carry them over -- `MainWindow::rebuildWidget` does,
  and without it changing a stack's `default_page` deletes every page. Widgets
  that can contain widgets are built through `dashboard::buildWidget()`. In the
  editor a stack's page widgets are live `SelectionFrame`s inside the stack's
  frame, and page edits are functions of a history snapshot
  (`editor/page_edits.h`, unit-tested on plain data) applied through
  `Canvas::mutateDocument()`, so they share the undo diff; snapshots carry page
  widget names beside the config for the same reason they carry top-level names. See `docs/apps/dashboard/pages.md`.
- **The screen-handover messages are unconfirmed.** `changeModes` and
  car-to-phone `requestUI` live only in `libs/airplay/screen_modes.cpp`, with the
  evidence for each constant beside it, and `screen_handover.enabled` defaults
  to false. Do not turn it on by default until a phone has accepted them; the
  checklist is in `docs/nodes/carplay.md`.
- **Widget identity**: the optional `id:` in a widget's YAML entry becomes its
  `objectName`, falling back to `<type>#<index>`. Set an `id:` on anything worth
  addressing repeatedly; the derived name shifts when widgets are reordered.
- **Configuration** is YAML via reflected structs (`REFLECT_STRUCT` in
  `libs/reflection/`). The editor's properties panel, the YAML codec and the
  agent interface all walk the same field list — add a field once and all three
  follow.
- **`libs/gsof` parses at compile time, and that is the point.** A wrong GNSS
  field offset yields a plausible latitude, not a crash, so every parser is
  `constexpr` and `gsof_test_records` asserts against real captures in
  `static_assert`s -- if it builds, the offsets are right. The captures come
  from receivers rather than being hand-written, because a vector authored from
  the same reading of the ICD as the parser agrees with the parser even where
  both are wrong. The records added for a BD992 (13, 14, 28, 48, 62, 70, 74, 91,
  92, 96) are the exception: they were validated on live hardware, but a GSOF
  capture is a position fix -- through the satellite azimuths and elevations
  against the timestamp, not only the position records -- so that capture is not
  checked in and SYNTHETIC vectors, labelled as such, cover their arithmetic
  instead. The *command* encodings carry the opposite caveat, stated in their
  test: no receiver has ever seen those bytes,
  and as of 2026-08-23 no port on ours accepts them. See `docs/libs/gsof.md`.
- **`libs/xbus`'s fp16.32 byte order cannot be checked by round-tripping.**
  Xsens sends the low six bytes of `round(v * 2^32)` in the order
  `[b3,b2,b1,b0,b5,b4]` -- fraction first, then integer. A plain six-byte
  big-endian read returns a plausible wrong number (9.81 reads back as
  -12451.84), and an encoder and decoder sharing that mistake agree perfectly.
  What catches it is encoding ONE value as float32 AND as fp16.32 and requiring
  the decodes to match: there is no byte order the two can be wrong in
  together. Removing the swizzle breaks the build at four `static_assert`s.
  The same cross-check at the item level is what proves a payload is sized by
  the format nibble rather than by a constant. See docs/libs/xbus.md.
- **An MTi has two states and one port, and that shapes the whole node.** It
  answers configuration only in Config state and emits data only in Measurement
  state, so reconfiguring STOPS THE DATA and whoever owns the port owns the
  handshake -- unlike the BD992, which configures itself over a second socket
  while the first keeps streaming. `mti610::StreamClient` runs both on its
  reader thread and treats reconfiguration as a request, not a call. An
  unsolicited `WakeUp` means the device reset and must be answered inside
  500 ms, or it comes back up on its STORED configuration while the node keeps
  publishing and nothing says so.
- **`SetOutputConfiguration` replaces the whole list.** XBus cannot change one
  output, so `additive` -- leave what I did not ask for alone -- means
  RE-SENDING those entries. Backwards, it switches off somebody else's data
  silently. The opposite of how the BD992's APPFILE works, and the reason
  `libs/mti610/output_config.h` is free functions over two lists.
- **A marginalised keyframe leaves a prior frozen where it was linearised.**
  `factor_graph::LinearPrior` keeps the first-estimate Jacobians; relinearising
  it lets the smoother invent information about directions it never observed,
  and the covariance goes confidently wrong. The sparse LDLT is `compute()`d
  every iteration, not `factorize()`d on a cached pattern: the pattern changes
  when a keyframe goes, and a stale one read out of bounds -- so `SolverCache`
  reuses an analysis only for an identical pattern, compared in full. Keep
  the estimator's LM damping near zero: `λ·diag(H)` against an IMU chain's
  1e11 diagonal damps exactly the directions GNSS moves, and every keyframe
  ran to the iteration cap with the estimate looking fine.
  `vehicle_estimator_test_solver` is what notices.
- **The installation is a prior that walks, and what it learned is kept by
  hash.** Mounting, lever arm, boresight, magnetometer and barometer get new
  variables every segment,
  joined by a random walk -- not `kStatic`, which only ever grows more certain
  and cannot follow a knocked antenna. The mounting's yaw is learned from
  "straight means no slip", so that gate stays strict; loosen it and a drift
  teaches the mounting its slip angle. Rows in the calibration store are
  matched by a hash of the configured MEANS per group (never the sigmas) and
  are never deleted; `vehicle_estimator_test_calibration_policy` pins the hash
  to values computed outside this code, and changing what is hashed needs a
  model-version bump, or every car's history is orphaned. Test anything that
  applies `R_b_i` on an asymmetric mounting: every half turn, the default MTi
  one included, is its own inverse and hides a mounting used backwards.
- **Course is not heading.** The car slides, so velocity direction says nothing
  about where the body points. The estimator initialises yaw from the
  dual-antenna baseline, or from a magnetometer whose calibration was LEARNED
  (this session or a stored row with as much evidence), and otherwise waits;
  never add a course-over-ground fallback. Sideslip is `atan2(v_y, v_x)` in SAE J670 FRD
  at the configured reference point, positive right.
- **A start without GNSS is the same graph, anchored, with one re-anchor.**
  No position is ever kept across power cycles, so it starts at a placeholder
  and on the HOST clock (there is no GPS time either). Its heading is MAGNETIC
  and flagged so until the first fix rotates it into the true frame,
  declination included. Keep the anchor's position prior tight: a loose one is
  below what the covariance's factorisation can resolve against the IMU chain,
  the window silently has no covariance, and zero sigmas pass every bound --
  which is why nothing may claim valid without a covariance, and the scenario
  harness asserts it on every run. Keyframes run on the IMU's clock whenever
  GNSS is not making them; an outage without them has nowhere to put a
  factor.
- **Gravity leans by the deflection of the vertical, and its sign was
  measured.** NGS's DEFLEC2022 grids live verbatim in Git LFS under
  `models/` (installed beside `bin/`, found by
  `core::paths::resource("models/...")`, mmap'd by `libs/deflec`). Gravity
  gains -g xi north and -g eta east -- confirmed against the geoid's slope,
  not read from a description -- and the interpolation is Catmull-Rom, the
  only bicubic that reproduces NGS's test values. An unfetched checkout has
  LFS pointer files there: configure refuses to install them
  (`REDLINE_REQUIRE_MODELS=ON` fails instead), the loader names them, and the
  node degrades to normal gravity. Test coordinates are NGS's to eight
  decimals: on Mount Whitney's slope four decimals is 0.01" wrong. See
  docs/libs/deflec.md.
- **A long outage's covariance comes from a QR, not the LDLT.** Past a few
  metres of position sigma the normal equations' pivots fall below what an
  LDLT resolves; `jointCovariances` then factors the Jacobian instead (dense
  Householder, ~7 ms, only when needed). Do not "fix" a missing covariance by
  loosening the pivot tolerance: at 1e-13 that factorisation's answer is
  roundoff.
- **The barometer's offset is weather; never store it.** The magnetometer's
  hard and soft iron and the barometer's airflow are installation and are
  kept with the mounting. The offset is learned from GNSS every session.
- **The IMU and GNSS arrival clocks differ by a latency floor, not by zero.**
  `imu.time_offset_s` is that difference, a calibration; wrong, it shows as a
  position error proportional to speed with every test on a stationary car
  passing. `estimator_sim` prints the value its recording needs. PPS/SyncIn
  replaces it later behind the same `TimeMapper`.
- **One csym factor per translation unit.** Tracing a residual is constant
  evaluation and the costliest thing in the build; one per TU keeps it
  parallel and each under the constexpr limits on its own.
  `libs/vehicle_estimator/src/factors/` is the shape.
- **The MOTOTRBO handshake is shaped by five defects a capture could not
  show.** `libs/xpr`'s session sends a 12-byte CONN_REQUEST, reads its assigned
  address from CONN_REPLY+2, advances a rolling flags counter on every data
  message, selects unacknowledged delivery, and correlates replies on the
  transaction id rather than the opcode. Each was wrong once, and every one of
  them fails SILENTLY: the radio drops the frame, or answers the previous
  question. `xpr_test_radio`'s fake radio enforces all five the way the real
  one does -- by refusing to answer -- so they cannot regress into a timeout
  nobody can explain. See docs/design/mototrbo.md.
- **The radio is read-only apart from the channel.** `libs/mototrbo` builds no
  PTT, no Transmit, no RF tuning and no codeplug write; `xcmp.h` lists the
  destructive opcodes that exist on the radio and are deliberately not
  implemented. The one thing that moves is the channel, and the node's
  `allow_channel_change` defaults to false. Do not sweep that opcode table to
  "complete" the enum.
- **DBC tests own their DBCs.** `libs/dbc_parser/tests/dbcs/` holds four
  synthetic files generated by `tests/gen_golden.py` as a systematic sweep over
  byte order, signedness, length, alignment and scaling; the expected values are
  cantools' and are embedded in `tests/golden_data.h`. Nothing under `tests/`
  reads `dbcs/`, so editing a vendor DBC cannot break a parser test. cantools is
  not a build dependency — regenerate only when changing the sweep:
  `python3 -m venv /tmp/ct && /tmp/ct/bin/pip install cantools==44.0.0 && /tmp/ct/bin/python libs/dbc_parser/tests/gen_golden.py`.
  The version is pinned and the script refuses any other: cantools rounds half
  to even and raises on out-of-range values, where the generated code rounds
  half away from zero and saturates, so no golden starts from a tie or from
  outside the field.
  Decoded signals already have their narrowest exact type -- float below
  `max|raw| + |offset/scale|` of 2^20, integer arithmetic for integral scaling,
  see `docs/libs/dbc_parser.md` -- so a cast to the type a field already has is
  noise, and a narrowing cast is worth a second look.
  Dropping product-DBC round-trip coverage is only safe while that sweep stays
  *generated*; hand-picking cases would break the argument.
- **Tile coordinates are XYZ everywhere except on disk.** An `.mbtiles` file
  stores TMS rows; every URL, every style document and every request on the bus
  uses slippy XYZ. The
  flip lives in `mbtiles::Archive::tile()` and nowhere else. A second one
  anywhere in the path renders a perfect map mirrored about the equator, which
  nobody reads as a coordinate bug -- so `mbtiles_test_archive` writes archives
  in TMS and asserts in XYZ. See `docs/libs/mbtiles.md`.
- **The map renderer is ours, and it is on the GPU.** `libs/mvt` decodes Mapbox
  Vector Tiles, `libs/map_render` tessellates them and draws them through
  **QRhi against an offscreen texture** -- never a `QRhiWidget` or a
  `QOpenGLWidget`, both of which bind to a platform surface that does not exist
  under `QT_QPA_PLATFORM=offscreen`. That distinction is the whole design: a
  surface-bound renderer hands back a null map there, which would leave the map
  invisible to `ui_screenshot` and to every `gui` test. Labels stay on QPainter
  because they must not rotate with the map and their collision is
  viewport-global. See `docs/libs/map_render.md`.
- **CAN adapter register fields are counted from zero, and getting it wrong is
  silent.** The PCAN uCAN timing command encodes sjw, tseg1, tseg2 AND brp each
  one less than its value. Encoding only brp that way asked a controller for
  952 kbit/s where 1 Mbit/s was configured, and nothing anywhere reported it:
  a controller that cannot hold sync never wins arbitration, so the channel
  transmits nothing, receives nothing and stays error-free. Two dongles on one
  bus is what found it -- see `docs/design/motec-utc-protocol.md`. When a CAN link carries no
  traffic and reports no errors, suspect the timing encoding before the cable.
- **A latched MoTeC UTC is recovered through `tag`, not through USB.** The
  device can refuse every command on the normal tag with `0x21`, `Open`
  included. Nothing at the USB level helps -- not a reset, not port-power
  disable, not a host reboot -- because the FT245BM in front is only a FIFO
  bridge. Tag 0 is a separate endpoint that stays responsive, and an `Open`
  there clears it; `can_motec` does this automatically. A UTC flooded with
  transmits latched past even that, until power-cycled -- which is why
  `send()` keeps at most two unanswered. See `docs/libs/can_motec.md`.
- **A MoTeC UTC's bit rate is byte +11 of the Mode command (`0x06`).** That
  command was long read as a filter write with trailing padding, so every
  session silently set 1 Mbit/s while the backend claimed the rate could not
  be set; a 1 Mbit/s bench hid it. Six rates exist, a change is a new session,
  and only index 0 has been confirmed on hardware -- see
  `docs/design/motec-utc-protocol.md`. Nothing reads the rate back, so a wrong
  rate still presents as a bus that carries nothing, with no error anywhere.
- **The MoTeC codec is pinned by captured hardware frames, not by the spec.**
  `libs/can_motec/tests/golden/utc_frames.h` holds eleven datagrams from a real
  UTC and every one must re-encode byte-identically. The protocol is
  unpublished, so a hand-written vector would agree with the parser precisely
  where both misread it -- the same argument as `libs/gsof`'s golden records.
- **No `uint8_t` in a reflected config.** yaml-cpp treats `unsigned char` as a
  CHARACTER type: the value 14 is written as the unprintable byte 0x0E and read
  back as a bad conversion, which throws out of the YAML decoder and takes the
  whole layout with it. Nothing in the type says so and it fails at load time,
  not compile time. Use `uint16_t`.
- **Key→schema binding** rides on every zenoh sample as
  `application/capnp;<SchemaName>`. Do not add an out-of-band registry: zenoh has
  no retained messages, so self-description per sample is what lets a
  late-joining tool identify a stream from the first message it sees.
- **Topics also advertise themselves** via a zenoh liveliness token declared in
  `detail::BytePublisher`, so a picker can list a topic before it has published
  anything. That is additive, not a replacement: the per-sample encoding stays
  authoritative, and both are derived from the same constructor arguments so
  they cannot disagree. See `docs/apps/scope.md`.
- **Three liveliness key spaces**, all under a leading `@` segment so zenoh
  treats them as verbatim and no `**` subscriber ever sees them as topics:
  `@redline/adv/<Schema>/<topic>/<zid>` (per publisher),
  `@redline/node/<zid>/<name>` (per process, from `pub_sub::NodeIdentity` —
  declare one in every `main()`), and
  `@redline/svc/<zid>/<Req>/<Resp>/<key>` (per `ZenohService`). They join on the
  zid. **Every parser accepts extra trailing segments and ignores them.** That
  rule is not optional: a directory drops what it cannot parse, so a reader that
  rejected an unknown longer form would make the first added field a silent,
  total outage for every build that predates it — an empty picker looks exactly
  like a bus with no publishers.
- **Samples carry a publish timestamp**, because `SessionManager::buildConfig()`
  enables `timestamping` (zenoh only stamps in router mode by default, and every
  session here is a peer). `SampleMeta` exposes it plus the origin zid — the
  session that actually sent the bytes. Convert with
  `pub_sub::ntp64ToUnixNanos()`; NTP64 is seconds<<32 | fraction, so a naive read
  is off by 2^32 and yields a *plausible* wrong time. It is the publisher's wall
  clock and can be quietly wrong — see `pub_sub/timestamp.h` before relying on it.
- **CLI tools are `cli::Program`** (`libs/cli/`): a table of verbs, one row each.
  Adding a verb is that row plus a file. Global options (`--debug`, `--json`,
  `--connect`, `--mode`) are declared once and work before or after the verb.
  Exit codes are 0 / 1 (failure) / **2 (usage)** — a missing required option must
  not report success.
- **Tool *results* go to stdout via `cli::out()`**, not through spdlog. The
  "never `std::cout`" rule below is about *logging*; routing an answer through
  spdlog stamps it with a timestamp and a source location and makes
  `--json | jq` impossible. Diagnostics stay `SPDLOG_*` on stderr, so
  `inspect list --json > topics.json` still shows its warnings and still produces
  a parseable file.
- **Zenoh keys are `[A-Za-z0-9_-/]`, enforced.** `%` is the mangling separator,
  `@` makes a segment verbatim and therefore invisible to every wildcard
  subscription, and `* $ ? #` are rejected by zenoh outright. Each fails
  silently, so the charset is checked in the editor, at config load, and in the
  publisher. Use `pub_sub::topicKeyProblem()` rather than writing another check.
- **Decoding against the wrong capnp schema is silent** — field offsets just land
  on different bytes and you get a plausible wrong number, not an exception.
  That is why publishers stamp the schema and subscribers check it.
- **Threading**: Qt owns exactly one thread. Zenoh callbacks run on zenoh threads
  and must not block; hop with
  `QMetaObject::invokeMethod(obj, lambda, Qt::QueuedConnection)`. See
  `libs/dashboard_widgets/include/dashboard/expression_subscription.h` for the established
  shape.
- Logging is `SPDLOG_*`, never `std::cout` -- see the stdout carve-out above for
  tool *results*. CLI parsing is cxxopts, through `libs/cli` for multi-verb tools.
- **`docs/` is a public website.** It is built by GitHub Pages on every push to
  `main` and served at dashboard-docs.redline-labs.com, so adding a file there
  publishes it. Every page needs front matter (`title`, `parent`), and which
  section a page goes in is decided by its reader, not its subsystem: apps and
  nodes for people running things, libs for people coding against them, design
  for the reasoning. `docs/developing/writing-docs.md` has the rules and the
  voice; a node or library without a page still gets a row in its section's
  index.
- Comments in this codebase explain *why*, especially where a past bug informed
  the shape of the code. Keep that up; it is the most valuable thing in the tree.
  **Keep them short.** A comment earns its length by what a reader would
  otherwise have to reverse-engineer -- not by restating the code, and not by
  narrating every trap hit on the way to writing it. The same goes for commit
  messages: say what changed, why, and what was not verified, then stop.

## Layout

```
apps/               the GUI applications; siblings that share libs/ and never
                    include from one another
  dashboard/        renders a layout: window, display binding, config override
  editor/           edits one: palette, canvas, properties, undo
  scope/            the time-series visualizer
    panels/<name>/  one panel type per directory, each with its own config.h
                    and stats.h (time_series, video, table, map)
  switchboard/      calls the services on the bus from a generated form
libs/               reusable: dashboard_widgets (every widget under widgets/<name>/,
                    one static lib each with its own config.h; plus the widget
                    table, the layout config and the widget.* agent methods
                    both apps above share), pub_sub (zenoh+capnp), reflection,
                    agent_control, config_codec, qt_helpers, airplay, iap2,
                    apple_usb, plist, canopen, dbc_parser, cli (verb dispatch),
                    text_parse (the constexpr layer under a hand-written text
                    parser; canopen reads EDS files with it),
                    crc (CRCs by profile, constexpr),
                    bag (MCAP record/replay),
                    can + can_pcan/can_socketcan/can_motec/can_trc/can_backends
                  (CAN channels) -- docs/libs/can_motec.md for the MoTeC one,
                    can_zenoh (a channel onto zenoh topics, and zenoh: back),
                    mctest (the TEST()/CHECK() harness, sims/ mostly),
                    byte_stream (the stream, TCP, serial (the tree's only
                    termios code), replay and backoff every device
                    transport shares),
                    gsof (Trimble GSOF, constexpr) + bd992 (its TCP transport),
                    xbus (Xsens XBus, constexpr) + mti610 (its session,
                    over a serial port) -- docs/nodes/mti610_bridge.md,
                    mototrbo (XNL/XCMP, constexpr) + xpr (the radio's session)
                  -- docs/nodes/xpr_bridge.md,
                    pdm_config (a PDM's .pdm file and the image PDM Manager
                    makes of it, constexpr) + pdm_protocol (reading and
                    programming a PDM over CAN) -- docs/tools/pdmtool.md,
                    mbtiles (the map archive) + mvt (vector tiles) -- docs/nodes/map_server.md,
                    protowire (protobuf reader) + osm (PBF) + map_rules
                    (tag -> classification, ONE table) + road_graph (routable
                    graph, contraction hierarchy) -- docs/tools/map_build.md,
                    csym (constexpr symbolic Jacobians) + geodesy + wmm
                    (WMM-HR, parsed at compile time) + deflec (NGS gravity
                    grids, verbatim, mmap'd at run time) + factor_graph (fixed-lag
                    and batch smoothers) + imu_preint + vehicle_estimator (the
                    estimation problem, no bus) + calibration_store (what
                    it learned, kept in SQLite) -- docs/design/state-estimation.md,
                    vehicle_dynamics (a car on four tyres, simulated) --
                    docs/libs/vehicle_dynamics.md
sims/               emulators standing in for hardware, WORKSTATION ONLY:
  common/           what every simulator is wired from: time (Timed,
                    Schedule), IRQ lines, the CAN bus between controllers,
                    snapshot I/O, model_gap, the JIT's host side, and what a
                    debugger asks of a device (debug/)
  cpu/              the cores, each an ISA with an interpreter, a block
                    engine and a JIT: hc08 (CPU08), e200 (Book E + SPE;
                    a JIT each for x86-64 and AArch64),
                    armv7 (Cortex-A9: A32/T32, VFPv3, NEON, the MMU), avr
                    (8-bit AVR; its JIT is x86-64 only), c166 (C166S V2;
                    likewise), hcs12 (CPU12; likewise), mcore (M·CORE M340;
                    its JIT is for x86-64 and AArch64, the latter never run
                    on such a host). Each has its half of the debugger in
                    target.h;
                    a board adds only its own names
  soc/              fixed silicon: gz60 (MC68HC908GZ60), mpc55xx (MPC5554),
                    atmega32c1, xc2300d (XC2331D), mc9s12p (MC9S12P32),
                    sc560002 (an M·CORE part made for ABS units)
  peripherals/      on-die or soft IP more than one SoC carries: flexcan
                    (FlexCAN2; a part is a constexpr Variant), ns16550, mscan
                    (what every MSCAN shares; each SoC has its own device)
  decompile/        C from a core's code: Ghidra's decompiler (vendored,
                    its bugs patched, no SLEIGH), fed P-code and constexpr
                    tables by the core
  annotations/      what has been worked out about a firmware (names, types,
                    comments, with who, why and undo), in SQLite outside the
                    tree; knows no core
  study/            both of those for an agent and the command line, with what
                    the simulator was recorded doing: sim study BOARD, the
                    re_* MCP tools -- docs/sims/study.md. What it writes for the
                    debugger (common/debug/source.h) has the C with its lines and
                    where each variable is; a variable nothing holds is said to
                    be unavailable, never guessed
  host/             what every `serve` is: the real-time/stepped loop, CAN
                    ports bridged onto zenoh, the serve config, agent-method
                    plumbing, and `serve` and `run` made from a BoardSpec
                    (board.h). debug/ is the debugger every simulator
                    shares, over a DebugTarget
  boards/           a whole product, its firmware run on its SoC:
    pdm32/          a MoTeC PDM32 (on soc/gz60), sim
                    serve|run|images|disasm|study pdm32 -- docs/sims/pdm32.md
    m150/           a MoTeC M150 (an MPC5554 on cpu/e200 and soc/mpc55xx, an
                    image built outside the tree), sim
                    serve|run|study m150 -- docs/sims/m150.md
    grayhill3k/     a Grayhill 3K CANopen keypad (on soc/atmega32c1),
                    sim serve|run|study grayhill3k --
                    docs/sims/grayhill3k.md
    blackbox/       a Turbosmart Black Box wastegate controller (on
                    soc/xc2300d), sim serve|run|study blackbox --
                    docs/sims/blackbox.md
    racegrade_tc8/  a RaceGrade TC8 thermocouple amplifier (on
                    soc/mc9s12p), sim serve|run|study racegrade_tc8 --
                    docs/sims/racegrade_tc8.md
    mk60e5/         a Continental MK60E5 ABS/DSC unit in a simulated E92 M3
                    (on soc/sc560002 and libs/vehicle_dynamics), sim
                    serve|run|study mk60e5 -- docs/sims/mk60e5.md
  app/              `sim`, the one executable: sim serve|run BOARD, one board
                    per process; its table of boards is boards.h
  tools/            check_layers.py (the boards' include direction, by hand)
nodes/              single-purpose executables that bridge hardware to zenoh,
                    plus map_server (a file rather than hardware) and the two
                    tools: inspect (look at the bus) and bag (record and replay
                    it -- see docs/nodes/bag.md)
schemas/            .capnp definitions; drop a file in and build -- the registry
                    is generated from the schemas themselves
configs/dashboard/  runtime YAML layouts
configs/scope/      runtime YAML workspaces
configs/motec_pdm/  an illustrative .pdm file; no car is wired like it
tools/              WORKSTATION ONLY, never shipped: map_build (OSM PBF in,
                    tiles + road graph + routing overlay out -- docs/tools/map_build.md)
                    estimator_sim + estimator_offline (simulated drives, and
                    fixed-lag vs whole-drive estimates over a bag), csym_oracle
                    (SymForce reference vectors, not a build dependency)
                    pdmtool (a MoTeC PDM's .pdm file compiled, programmed into
                    the unit and read back; also dumps one --
                    docs/tools/pdmtool.md), grayhill_flash_dump (a 3K keypad, over CAN),
                    blackbox_flash_dump (a Black Box, over its serial port
                    and the chip's ROM bootloader) and mcp_dashboard (the MCP
                    server, Python, uv)
docs/               the public site, one section per audience -- see
                    docs/developing/writing-docs.md before adding a page
```

`config_codec` and `qt_helpers` are the shared layer between the GUI apps.
`config_codec` is the reflected-struct machinery -- YAML both ways, JSON both
ways plus a self-description for tooling, validation by field path, and range
clamping -- and has no Qt in it, deliberately, because the headless config tests
are its main consumer. `qt_helpers` is the Qt-using sibling of the Qt-free
`helpers`: the layered paint-cache widget base, colour conversion, resource
fonts. Anything an app needs that is not about *that* app belongs in one of
these two, not in the app's include tree.

`docs/design/carplay-port.md` is the deepest doc in the tree and doubles as
design rationale for the zenoh, threading and paint-lock decisions. Read it
before changing anything in the CarPlay path; `docs/nodes/carplay.md` is the
how-to-run-it side.