add_subdirectory(helpers)
# CRCs as constexpr profiles. Depends on nothing; its test is on mctest, further
# down, which CMake resolves when it generates.
add_subdirectory(crc)
# The byte stream every device transport is written against, with its TCP and
# replay streams and the reconnect backoff. No device code.
add_subdirectory(byte_stream)
# cpp-httplib behind its warning suppression. Header-only and dependency-free,
# so its position is arbitrary; first because both HTTP users sit far below.
add_subdirectory(httplib_wrapped)
add_subdirectory(apple_mfi_ic) 
add_subdirectory(pub_sub)
add_subdirectory(mcp2221a)
add_subdirectory(i2c_bus)
add_subdirectory(reflection)
# Both build on reflection, so they follow it.
add_subdirectory(config_codec)
add_subdirectory(qt_helpers)
add_subdirectory(agent_control)
add_subdirectory(dbc_parser)
add_subdirectory(core)
# Builds on core for the log pattern, and on pub_sub for --connect/--mode.
add_subdirectory(cli)
# Node health: the reporter every node declares and the monitor `inspect health`
# reads. After core (systemd notifications) and pub_sub.
add_subdirectory(node_health)
# The leaf readers every node's hand-written YAML parser shares. After pub_sub
# (topic key checks).
add_subdirectory(node_config)

# What the board is and what it is doing, read from /proc, /sys and /etc.
# Every reader takes its root so the parsers are testable against a fixture
# tree; the web console serves it.
add_subdirectory(system_info)

# RAUC over D-Bus, for reflashing from the web console. The first and only
# glib consumer in the tree; RAUC offers no library and no stable CLI output,
# so its D-Bus API is the interface.
add_subdirectory(rauc_client)
# Recording and replay (MCAP). After config_codec (reflected YAML) and schemas
# (the schema descriptors it embeds).
add_subdirectory(bag)
# The constexpr layer under a hand-written text parser. Before canopen, which
# reads EDS files with it.
add_subdirectory(text_parse)
add_subdirectory(canopen)
add_subdirectory(can)
add_subdirectory(can_pcan)
add_subdirectory(can_socketcan)
# The MoTeC UTC, over libusb. After `can` for the same reason can_pcan is.
add_subdirectory(can_motec)
# Reads and writes PCAN .trc traces, and turns one into a replay channel. After
# `can`: it uses can::dlc_to_length and implements can::Backend.
add_subdirectory(can_trc)
# A can::Channel onto zenoh topics and back. After can_trc (its recording tap)
# and pub_sub; before can_backends, which offers zenoh: behind a flag.
add_subdirectory(can_zenoh)
add_subdirectory(can_backends)
# The TEST()/CHECK() harness the simulators' tests (sims/) are written in.
add_subdirectory(mctest)
# MoTeC PDM configurations: the .pdm file and its compiler. After mctest, which
# its tests use. No I/O.
add_subdirectory(pdm_config)
add_subdirectory(pdm_protocol)
# The Trimble GSOF protocol: framing, records, command building. Pure bytes,
# no I/O -- `bd992` sits above it with the sockets. Independent of everything
# above, so its position here is only about keeping the hardware libraries
# together.
add_subdirectory(gsof)
# TCP, threads and the read-before-write configuration logic. After `gsof`,
# which it links; nothing in `gsof` may depend on this.
add_subdirectory(bd992)
# The Xsens XBus protocol: framing, MTData2 decoding, command building. Pure
# bytes, no I/O -- `mti610` sits above it with the serial port, the same way
# bd992 sits above gsof. Nothing here may depend on that.
add_subdirectory(xbus)
# The serial port, the reader thread and the Config/Measurement handshake for
# an Xsens MTi-610. After `xbus`, which it links; nothing in `xbus` may depend
# on this.
add_subdirectory(mti610)
# State estimation. csym first: compile-time symbolic differentiation, the
# thing every factor's Jacobian comes from. Depends on nothing; the rest of the
# estimation stack follows it.
add_subdirectory(csym)
# The WGS 84 ellipsoid and its normal gravity. Written over csym's scalar so a
# factor can differentiate through it, hence after csym.
add_subdirectory(geodesy)
# The World Magnetic Model, parsed at compile time. On geodesy's ellipsoid.
add_subdirectory(wmm)
add_subdirectory(deflec)
# The factor graph and the fixed-lag and batch smoothers. After csym, whose
# residuals it optimises; independent of what the variables mean.
add_subdirectory(factor_graph)
# IMU preintegration and its factors. After factor_graph, whose factors it
# builds, and geodesy, whose gravity it uses.
add_subdirectory(imu_preint)
# The vehicle state estimator and its driving simulator. After everything
# above it in the estimation stack.
add_subdirectory(vehicle_estimator)
# A car on its tyres, for closed-loop simulation. After text_parse, which reads
# its tyre files.
add_subdirectory(vehicle_dynamics)
# The estimator's learned installation, kept between sessions in SQLite.
# Generic rows; links nothing above it.
add_subdirectory(calibration_store)
# A display module's record from the rootfs, and the sysfs backlight, IIO light
# and hwmon temperature devices it names. File I/O only; nodes/backlight puts it
# on the bus.
add_subdirectory(display_backlight)
# The mbtiles 1.3 format: an SQLite file full of map tiles. Pure file reading,
# no zenoh and no Qt -- nodes/map_server is what puts it on the bus. The
# dashboard must not link this, and scope deliberately does; see the note in
# its CMakeLists.
add_subdirectory(mbtiles)
# The race-track catalogue, which lives in extra tables INSIDE an .mbtiles.
# After mbtiles, whose Archive must stay unable to see it and whose Writer
# must have closed the file before this one opens it.
add_subdirectory(track_store)
# Just enough protobuf for the two formats in this tree that are protobuf.
# Before mvt and osm, both of which link it.
add_subdirectory(protowire)
# Mapbox Vector Tiles, decoded. After mbtiles only because its real-data test
# reads an archive through it; nothing in the library itself depends on it.
add_subdirectory(mvt)
# OpenStreetMap PBF, decoded. The source everything on the map side is built
# from; see docs/tools/map_build.md.
add_subdirectory(osm)
# One set of rules for what OSM data is. Both the tiler and the graph builder
# call it, which is the whole reason the extractor is ours.
add_subdirectory(map_rules)
# The routable road network on disk, mmap'd. After map_rules, which its
# segment records carry.
add_subdirectory(road_graph)
# A segment on the wire. After road_graph and map_rules, whose types it maps,
# and after schemas, whose vocabulary it maps them to.
add_subdirectory(map_wire)
# Vector tiles to pixels: projection, tessellator, GPU renderer, label layout,
# tile cache. Hoisted out of dashboard/widgets/map so scope can draw a map
# without reaching into the dashboard's include tree. After mvt, which it
# decodes tiles with; it knows nothing about where the bytes came from.
add_subdirectory(map_render)
# The floating buttons both map surfaces overlay on their maps. QWidgets,
# which is exactly what map_render must not hold -- hence a sibling, after it
# only for reading order; it links only Qt.
add_subdirectory(map_controls)
# The same map pass, drawn straight into a QRhiWidget with no readback and no
# blit -- three quarters to nine tenths of the map's paint cost, on a real
# display. A QWidget, so it cannot live in map_render; and it cannot come up
# under QT_QPA_PLATFORM=offscreen at all, so it is an addition to the offscreen
# host rather than a replacement. After map_render, whose MapPass it hosts.
add_subdirectory(map_surface)
# The MOTOTRBO radio protocols: XNL framing and authentication, XCMP commands,
# the on-air control plane, and the NAI data service codecs. Pure bytes, no
# I/O -- `xpr` sits above it with the sockets, the same way bd992 sits above
# gsof. Nothing here may depend on that.
add_subdirectory(mototrbo)
# The radio itself: TCP, the XNL session state machine, and the typed queries
# a node needs. After `mototrbo`, which it links.
add_subdirectory(xpr)
# The MSEL Master Relay protocol. Links the generated dbc_msel_master_relay,
# which is only declared later in dbcs/ -- that subdirectory has to follow this
# one, because the generator it calls is defined in libs/dbc_parser. The forward
# reference is fine: CMake resolves target names when it generates, not when it
# reads.
add_subdirectory(msel)

# Wired CarPlay stack (ported from LIVI, GPL-3.0-or-later).
# plist comes first: both airplay (binary plists on the RTSP channel) and
# apple_usb (XML plists on the usbmux and lockdown sockets) build on it.
add_subdirectory(plist)
add_subdirectory(iap2)
add_subdirectory(airplay)
# Built everywhere. The usbfs/sysfs/TUN transport inside it is Linux-only and
# gets stubbed elsewhere, but the mux/usbmuxd/lockdown protocol layer is
# portable -- which is what makes it testable without a Linux box or a phone.
add_subdirectory(apple_usb)

# The dashboard's widget set and everything both GUI apps need to build a
# layout out of it: the widget table, the reflected layout config, the factory,
# and the widget.* agent methods. Last, because the widgets link most of what
# is above (config_codec, qt_helpers, agent_control, map_render, map_surface,
# map_controls). apps/dashboard renders a layout and apps/editor edits one;
# neither reaches into the other's tree, the same rule scope established.
add_subdirectory(dashboard_widgets)
