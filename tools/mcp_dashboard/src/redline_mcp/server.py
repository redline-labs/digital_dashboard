"""MCP server exposing the dashboard and editor control interface."""

from __future__ import annotations

import base64
import json
from typing import Annotated, Any, Literal

from mcp.server.mcpserver import Image, MCPServer
from pydantic import Field

from . import re_tools, sim_tools
from .client import AgentError
from .supervisor import AppName, LaunchError, Supervisor

# Repeated verbatim on every tool that takes an `app`. The type is already a
# closed enum, which makes a second instance of any type unrepresentable in the
# schema; this says why, so the constraint reads as intentional rather than as
# a gap.
APP_FIELD = Field(
    default=None,
    description=(
        "Which app to target: 'dashboard', 'editor', 'scope', 'switchboard', 'pdm32_sim', 'm150_sim', 'bd992_sim', "
        "'grayhill3k_sim' or 'blackbox_sim' (the simulator, for app_logs/app_call/app_methods). Optional when only one app is "
        "running ('blackbox_study' too); a simulator is never the default. There is at most one instance of each type."
    ),
)

TARGET_FIELD = Field(
    description=(
        "Widget selector. One of: '#my_id' (the YAML `id:`), "
        "'mercedes_190e_speedometer#0' (derived name), "
        "'MainWindow/CarPlayWidget[0]' (tree path), or 'w7' (a ref from "
        "ui_snapshot). Matching nothing, or more than one widget, is an error "
        "that lists the candidates."
    )
)

INSTRUCTIONS = """\
Drives the Redline dashboard, editor, scope and switchboard headlessly (Qt
'offscreen' platform) so you can see and interact with them without a human at
the screen, and supervises the nodes they need behind them.

TWO KINDS OF PROCESS. dashboard, editor, scope and switchboard are controllable:
they take a control socket, and every ui_/input_/widget_/scope_/editor_ tool
works on them. switchboard (the service caller) has no typed tools; drive it with
app_call and the switchboard.* methods (app_methods lists them): services,
select, form, set_fields, reset, submit (returns a call_id), result, history.
map_server is a supervised NODE: launch it, read it with app_logs, quit it, and
nothing else -- it is headless and has no control socket.

SIMULATORS stand in for hardware. Different boards run together (one of each):
the sim_* tools then need board="pdm32" to say which. pdm32_sim runs MoTeC's PDM32 firmware on an
emulated MCU and puts its CAN on the bus exactly where can_bridge would put a
real PDM's (vehicle/can0/rx, /tx), so motec_pdm, scope and the dashboard cannot
tell the difference. It needs the firmware image (PDM_FIRMWARE_HEX, or
extra_args ["--firmware", path]); a scenario wires its loads and inputs:

    app_launch(app="pdm32_sim",
               extra_args=["--scenario", "sims/boards/pdm32/scenarios/short_output.json"])

Drive it with the sim_* tools: sim_set_input / sim_set_load / sim_set_battery
change what is wired to the connector, sim_read / sim_outputs / sim_signals
read it back, sim_break / sim_watch debug the firmware. It runs in real time;
add "--stepped" to extra_args for time that moves only on sim_run / sim_step.

m150_sim runs an M1 application on an emulated MoTeC M150 (an MPC5554), its
CAN1 on vehicle/can0. It needs a flash image built outside the tree
(M150_IMAGE, or extra_args ["--image", path]) and, for names, the image's ELF
files (extra_args ["--symbols", "kernel.elf,app.elf"]). The same sim_* debugger
tools drive it, plus sim_console for its log; the connector tools are the PDM's.

bd992_sim boots a Trimble BD992's .timg (BD992_TIMG, or extra_args ["--timg",
path]) on an emulated Zynq-7010: two Cortex-A9 cores, so sim_registers and
sim_step follow one selected core (the one that stopped; sim_set name "core" to
change it). CAN1 is on vehicle/can0. sim_console has what the serial ports
printed; app_call methods serial / serial.send read and feed a port as hex.
A blank unit keeps its CAN pins on a serial function: once the application runs
(about 6 s simulated), app_call serial.send {port: "pl.uart0", data:
"02004803" "00FE01" "4A03"} (the receiver's DCOL mux-select, answered 06) moves
them to CAN, and it claims J1939 address 0xDA at 250 kbit/s.

grayhill3k_sim is a Grayhill 3K CANopen keypad (an ATmega32C1) on vehicle/can0,
for nodes/grayhill_keypad to talk to. It needs the flash and EEPROM read off one
(GRAYHILL3K_FLASH, GRAYHILL3K_EEPROM, or extra_args ["--flash", path,
"--eeprom", path]). sim_press_key presses its keys, sim_leds reads its
indicators and brightnesses.

blackbox_sim is a Turbosmart Black Box (an electronic wastegate controller, on an
XC2331D) on vehicle/can0. It needs the flash read off one (BLACKBOX_DUMP, or
extra_args ["--dump", directory]). sim_inputs lists what is on its analog and PWM
inputs; app_call input.set {input: "supply.v", value: 13.8} changes one, and
serial / serial.send are the port behind its USB connector, as hex.

WORKING OUT A FIRMWARE. app_launch(app="blackbox_study") serves the Black Box's
code as C, with all that is known of it applied, to the re_* tools (it needs the
same BLACKBOX_DUMP). re_worklist says what is left; re_function shows a function,
who uses it and what it uses; re_annotate names and types things, all of a batch
or none; re_undo takes a change back. Say on what evidence. To make sure of a
guess, run blackbox_sim beside it: app_call(app="blackbox_study",
method="symbols", params={"path": p}) writes the names, and the simulator takes
them with extra_args ["--symbols", p], so sim_break and sim_backtrace know them.
What the firmware really does tells more than its code: sim_profile(start), do
one thing with the box, sim_profile(save, path), then re_runs(action="add",
name="that thing", path). re_function and re_xrefs then show it beside the C.
app_call methods export / import are the store as text, to compare and merge.

Launch a node when what you are looking at depends on it. A map widget with no
map_server behind it draws its background and says "No reply from map_server",
which is a screenshot that tells you nothing about the map:

    app_launch(app="map_server", config="configs/map_server.yaml")
    app_launch(app="dashboard", config="configs/dashboard/map_demo.yaml")

app_launch waits for each to be SERVING before it returns, so that pair is not a
race.

AT MOST ONE OF EACH TYPE RUNS AT A TIME. There is no support for running two
dashboards: instances share a zenoh bus, so a second one would observe samples
injected at the first. `app_launch` on a type that is already running REPLACES
that instance (any unsaved editor or scope state is lost). To run several
together, call `app_launch` once per type.

COORDINATES: every coordinate in this interface is in logical pixels, local to
the widget you name. There are no screen coordinates anywhere. `ui_screenshot`
returns `scale` and `logical_rect` alongside the image, so a pixel (px, py) you
picked off a screenshot converts to a click position with
`x = px/scale + logical_rect[0]`, `y = py/scale + logical_rect[1]`.

This is what makes the CarPlay widget work like anything else: it renders the
phone's video into a QImage and normalises positions itself, so a coordinate read
off its screenshot is already the right thing to send to input_click.

Typical loop: app_launch -> ui_snapshot (to see what exists and get ids) ->
ui_screenshot (to see it) -> input_click / input_key -> ui_screenshot again.
When something looks wrong, app_logs is usually faster than guessing.
"""

mcp = MCPServer("redline", instructions=INSTRUCTIONS)
supervisor = Supervisor()


def _fail(exc: Exception) -> str:
    """Render an error as something actionable rather than a bare traceback."""
    if isinstance(exc, AgentError):
        detail = {k: v for k, v in exc.data.items() if k != "reason"}
        text = f"{exc.reason}: {exc}"
        if detail:
            text += "\n" + json.dumps(detail, indent=2)
        return text
    return f"{type(exc).__name__}: {exc}"


def _call(app: AppName | None, method: str, params: dict[str, Any] | None = None) -> Any:
    instance = supervisor.get(app)
    if not instance.controllable:
        # Said plainly here rather than letting the connect fail on a socket
        # that was never created. "Connection refused" on a process that is
        # running perfectly well reads as a crash, and the next move after that
        # is usually to relaunch something that did not need relaunching.
        raise LaunchError(
            f"{instance.app} is a supervised node, not a controllable app: it has no "
            f"control socket, so '{method}' does not apply to it. It can be launched, "
            f"read with app_logs, and quit."
        )
    return instance.client.call(method, params)


def _screenshot_content(result: dict[str, Any]) -> list[Any]:
    """Split a capture result into an image plus its coordinate metadata.

    The metadata always travels with the image -- an image whose scale is unknown
    cannot be turned back into a click position, which would defeat the point.
    """
    meta = {k: v for k, v in result.items() if k != "image_png_base64"}
    parts: list[Any] = [json.dumps(meta, indent=2)]
    encoded = result.get("image_png_base64")
    if encoded:
        # to_image_content(), not the Image itself: the server only serializes
        # content types when they are returned inside a list, and a bare Image
        # comes back as "Unable to serialize unknown type" -- which fails every
        # screenshot, i.e. the one tool you cannot work around by guessing.
        parts.append(Image(data=base64.b64decode(encoded), format="png").to_image_content())
    return parts


# --------------------------------------------------------------------- lifecycle


@mcp.tool()
def app_launch(
    app: Annotated[AppName, Field(description="Which app to launch.")],
    config: Annotated[
        str | None,
        Field(
            default=None,
            description=(
                "Path to a YAML config, relative to the repo root, e.g. "
                "'configs/dashboard/mercedes_190e_dash.yaml'. Required for the "
                "dashboard; optional for the editor (it opens empty without one)."
            ),
        ),
    ] = None,
    extra_args: Annotated[
        list[str] | None,
        Field(default=None, description="Additional command-line arguments."),
    ] = None,
) -> str:
    """Launch an app headless with the control interface, or a supporting node.

    Two kinds:

      * dashboard, editor, scope, switchboard -- Qt apps with a control socket.
        Everything that inspects, screenshots or clicks works on these.
      * map_server -- a headless node, supervised only: launch it, read it with
        app_logs, quit it. It has no control socket, so ui_/input_/widget_ calls
        do not apply to it and say so.

    Launch a node when the app under test needs it. A map widget with no
    map_server behind it draws its background and reports "No reply from
    map_server", which is a screenshot that says nothing about the map:

        app_launch(app="map_server", config="configs/map_server.yaml")
        app_launch(app="dashboard", config="configs/dashboard/map_demo.yaml")

    ONE INSTANCE PER TYPE. If this type is already running, it is QUIT AND
    REPLACED -- any unsaved editor state is lost. Running two dashboards is not
    supported. To have several up at once, call this once for each.

    Waits for readiness before returning, so the next call can address widgets
    immediately -- and for a node, so the app launched after it does not race a
    server still opening a 512 MB archive. If the process dies on startup, the
    failure comes back with its output rather than as a timeout.
    """
    try:
        instance = supervisor.launch(app, config, extra_args)
    except (LaunchError, OSError) as exc:
        return _fail(exc)

    return json.dumps(
        {
            "app": instance.app,
            "pid": instance.process.pid,
            "config_path": instance.config_path,
            "socket_path": instance.socket_path or None,
        },
        indent=2,
    )


@mcp.tool()
def app_list() -> str:
    """List the running processes: what they are, whether they are still up.

    `controllable` false marks a supervised node -- see app_launch. At most one
    row per type.
    """
    return json.dumps(supervisor.list(), indent=2)


@mcp.tool()
def app_quit(app: Annotated[AppName, Field(description="Which app to quit.")]) -> str:
    """Stop an app or node and clean up its process."""
    return "stopped" if supervisor.quit(app) else f"no {app} was running"


@mcp.tool()
def app_restart(
    app: Annotated[AppName, Field(description="Which app to restart.")],
) -> str:
    """Relaunch an app with the same config it was started with.

    Use after rebuilding, to pick up the new binary.
    """
    try:
        current = supervisor.get(app)
        config = current.config_path
    except LaunchError as exc:
        return _fail(exc)

    try:
        instance = supervisor.launch(app, config)
    except (LaunchError, OSError) as exc:
        return _fail(exc)
    return json.dumps({"app": instance.app, "pid": instance.process.pid}, indent=2)


@mcp.tool()
def app_info(app: Annotated[AppName | None, APP_FIELD] = None) -> str:
    """Report app identity, config path, Qt platform, and top-level windows."""
    try:
        return json.dumps(_call(app, "app.info"), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def app_logs(
    app: Annotated[AppName | None, APP_FIELD] = None,
    since_seq: Annotated[
        int,
        Field(
            default=0,
            description=(
                "Return records from this sequence number onwards. Feed back the "
                "`next_seq` from your previous call to get only what is new. "
                "0 means from the oldest record still held."
            ),
        ),
    ] = 0,
    level: Annotated[
        str | None,
        Field(
            default=None,
            description="Minimum severity: trace, debug, info, warn, err, critical.",
        ),
    ] = None,
    grep: Annotated[
        str | None,
        Field(default=None, description="Case-insensitive substring of the message."),
    ] = None,
    logger: Annotated[
        str | None,
        Field(default=None, description="Exact logger name. Qt's own messages use 'qt'."),
    ] = None,
    limit: Annotated[
        int, Field(default=200, description="Maximum records; keeps the newest.")
    ] = 200,
) -> str:
    """Read a process's logs.

    For an app this is its in-process ring: structured, filterable, with a
    cursor. For a supervised node it is the captured stdout and stderr, since
    there is no ring to query -- `source` in the reply says which you got, and
    `since_seq`/`logger` do not apply to the latter.

    This is usually faster than guessing when something looks wrong. The app logs
    each stage of its work, and Qt's own diagnostics (QPA errors, layout
    warnings) are bridged into the same stream under the 'qt' logger -- a
    screenshot that came back wrong often has a Qt line behind it.

    A `dropped` field means the ring wrapped and records were lost before you
    read them; poll more often if you see it.
    """
    try:
        instance = supervisor.get(app)
        if not instance.controllable:
            # A node has no in-process ring to query, so this is its captured
            # output instead. Deliberately the same TOOL rather than a second
            # one: "read the logs" is the same intent whichever kind of process
            # answered, and the fields that cannot apply are simply absent.
            lines = list(instance.output)
            if grep:
                needle = grep.lower()
                lines = [line for line in lines if needle in line.lower()]
            if level:
                lines = [line for line in lines if f"[{level.lower()}]" in line.lower()]
            return json.dumps(
                {
                    "app": instance.app,
                    "source": "process output",
                    "note": (
                        "A supervised node has no in-process log ring; these are its "
                        "captured stdout and stderr. since_seq and logger do not apply."
                    ),
                    "truncated": len(lines) > limit,
                    "lines": [line.rstrip("\n") for line in lines[-limit:]],
                },
                indent=2,
            )

        return json.dumps(
            instance.client.call(
                "app.logs",
                {
                    "since_seq": since_seq,
                    "level": level,
                    "grep": grep,
                    "logger": logger,
                    "limit": limit,
                },
            ),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


# ---------------------------------------------------------------------- inspect


@mcp.tool()
def ui_snapshot(
    app: Annotated[AppName | None, APP_FIELD] = None,
    target: Annotated[
        str | None,
        Field(default=None, description="Root to snapshot from. Defaults to all windows."),
    ] = None,
    depth: Annotated[
        int, Field(default=-1, description="Maximum depth; -1 for unlimited.")
    ] = -1,
    interactive_only: Annotated[
        bool,
        Field(
            default=False,
            description=(
                "Drop pure scaffolding (layout containers, Qt internals). Keeps "
                "anything with an explicit id and all custom widgets. Start here: "
                "it is far cheaper to read."
            ),
        ),
    ] = False,
    include_invisible: Annotated[
        bool, Field(default=False, description="Include hidden widgets.")
    ] = False,
) -> str:
    """List the addressable widgets: id, class, path, geometry, visibility, ref.

    This is the map of what you can click and screenshot. `rect` is widget-local
    (the space input_click takes); `window_rect` is where the widget sits in its
    window. A `mouse_transparent` flag means the widget does not normally receive
    clicks -- the usual reason a click appears to do nothing.
    """
    try:
        return json.dumps(
            _call(
                app,
                "ui.snapshot",
                {
                    "target": target,
                    "depth": depth,
                    "interactive_only": interactive_only,
                    "include_invisible": include_invisible,
                },
            ),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def ui_find(
    query: Annotated[str, Field(description="Substring matched against id and class name.")],
    app: Annotated[AppName | None, APP_FIELD] = None,
) -> str:
    """Search widgets by id or class name, case-insensitively."""
    try:
        return json.dumps(_call(app, "ui.find", {"query": query}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def ui_screenshot(
    app: Annotated[AppName | None, APP_FIELD] = None,
    target: Annotated[
        str | None,
        Field(default=None, description="Widget to capture. Defaults to the main window."),
    ] = None,
    region: Annotated[
        list[int] | None,
        Field(
            default=None,
            description="Widget-local crop as [x, y, width, height]. Defaults to the whole widget.",
        ),
    ] = None,
    max_dim: Annotated[
        int,
        Field(default=1024, description="Longest edge of the returned image, in pixels."),
    ] = 1024,
    if_changed_from: Annotated[
        str | None,
        Field(
            default=None,
            description=(
                "A `hash` from an earlier screenshot. If the view is unchanged, no "
                "image is returned. Use this when polling for an effect -- it makes "
                "the no-change case nearly free."
            ),
        ),
    ] = None,
    annotate: Annotated[
        bool,
        Field(
            default=False,
            description=(
                "Overlay numbered boxes on the addressable widgets and return a "
                "mark->selector map. Use this when several widgets look alike and "
                "you need to be sure which one you are aiming at."
            ),
        ),
    ] = False,
) -> list[Any]:
    """Capture a widget as a PNG, with the metadata needed to click on it.

    Returns `scale`, `logical_rect`, `image_size` and `dpr` alongside the image.
    Convert an image pixel to a click position with x = px/scale + logical_rect[0].

    If the result carries a `warning` about non-backing-store widgets, the image
    is NOT a faithful view: something in that subtree composites outside Qt's
    backing store and captures as black.
    """
    try:
        result = _call(
            app,
            "ui.screenshot",
            {
                "target": target,
                "region": region,
                "max_dim": max_dim,
                "if_changed_from": if_changed_from,
                "annotate": annotate,
            },
        )
    except (AgentError, LaunchError, OSError) as exc:
        return [_fail(exc)]
    return _screenshot_content(result)


# ------------------------------------------------------------------------ input


@mcp.tool()
def input_click(
    target: Annotated[str, TARGET_FIELD],
    app: Annotated[AppName | None, APP_FIELD] = None,
    x: Annotated[
        float | None,
        Field(default=None, description="Widget-local x. Omit (with y) to click the centre."),
    ] = None,
    y: Annotated[float | None, Field(default=None, description="Widget-local y.")] = None,
    button: Annotated[
        Literal["left", "right", "middle"], Field(default="left", description="Mouse button.")
    ] = "left",
    modifiers: Annotated[
        str | None,
        Field(default=None, description="Held modifiers, '+'-joined, e.g. 'ctrl+shift'."),
    ] = None,
    count: Annotated[int, Field(default=1, description="1 for a click, 2 for a double click.")] = 1,
    screenshot: Annotated[
        bool,
        Field(default=False, description="Also return a screenshot of the window afterwards."),
    ] = False,
) -> list[Any]:
    """Click a widget, in widget-local logical pixels.

    Coordinates are NOT screen coordinates. Take a ui_screenshot of the same
    target, then convert: x = px/scale + logical_rect[0].

    The reply's `accepted` says whether the widget handled the press. False means
    the click was delivered but nothing consumed it -- normal for a decorative
    widget, a real clue for one you expected to react.
    """
    try:
        result = _call(
            app,
            "input.click",
            {
                "target": target,
                "x": x,
                "y": y,
                "button": button,
                "modifiers": modifiers,
                "count": count,
                "screenshot": screenshot,
            },
        )
    except (AgentError, LaunchError, OSError) as exc:
        return [_fail(exc)]

    shot = result.pop("screenshot", None)
    parts: list[Any] = [json.dumps(result, indent=2)]
    if shot:
        parts.extend(_screenshot_content(shot))
    return parts


@mcp.tool()
def input_key(
    keys: Annotated[
        str, Field(description="Key sequence in portable form: 'Ctrl+S', 'Delete', 'F5'.")
    ],
    app: Annotated[AppName | None, APP_FIELD] = None,
    target: Annotated[
        str | None,
        Field(default=None, description="Widget to send to. Defaults to the focus widget."),
    ] = None,
    screenshot: Annotated[
        bool, Field(default=False, description="Also return a screenshot afterwards.")
    ] = False,
) -> list[Any]:
    """Send a key sequence to a widget (or to whatever has focus)."""
    try:
        result = _call(
            app, "input.key", {"target": target, "keys": keys, "screenshot": screenshot}
        )
    except (AgentError, LaunchError, OSError) as exc:
        return [_fail(exc)]

    shot = result.pop("screenshot", None)
    parts: list[Any] = [json.dumps(result, indent=2)]
    if shot:
        parts.extend(_screenshot_content(shot))
    return parts


@mcp.tool()
def input_type(
    text: Annotated[str, Field(description="Literal text to type.")],
    app: Annotated[AppName | None, APP_FIELD] = None,
    target: Annotated[
        str | None,
        Field(default=None, description="Widget to type into. Defaults to the focus widget."),
    ] = None,
    screenshot: Annotated[
        bool, Field(default=False, description="Also return a screenshot afterwards.")
    ] = False,
) -> list[Any]:
    """Type literal text into a widget, one key event per character."""
    try:
        result = _call(
            app, "input.type", {"target": target, "text": text, "screenshot": screenshot}
        )
    except (AgentError, LaunchError, OSError) as exc:
        return [_fail(exc)]

    shot = result.pop("screenshot", None)
    parts: list[Any] = [json.dumps(result, indent=2)]
    if shot:
        parts.extend(_screenshot_content(shot))
    return parts


@mcp.tool()
def ui_wait_for(
    target: Annotated[str, TARGET_FIELD],
    app: Annotated[AppName | None, APP_FIELD] = None,
    condition: Annotated[
        Literal["exists", "visible", "gone", "enabled"],
        Field(default="visible", description="What to wait for."),
    ] = "visible",
    timeout_ms: Annotated[
        int, Field(default=3000, description="How long to wait before giving up.")
    ] = 3000,
) -> str:
    """Wait until a widget reaches a state, pumping the app's event loop.

    Use this instead of taking a screenshot and hoping: it is the difference
    between a check that is deterministic and one that is a race. The reply says
    whether the condition was met and how long it took.
    """
    try:
        return json.dumps(
            _call(
                app,
                "ui.wait_for",
                {
                    "target": target,
                    "condition": condition,
                    "timeout_ms": timeout_ms,
                    # The dispatcher's own deadline has to outlast the wait, or it
                    # gives up first and reports a busy GUI thread instead of a
                    # plain timeout.
                    "_timeout_ms": timeout_ms + 5000,
                },
            ),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def input_drag(
    target: Annotated[str, TARGET_FIELD],
    from_x: Annotated[float, Field(description="Start x, widget-local.")],
    from_y: Annotated[float, Field(description="Start y, widget-local.")],
    to_x: Annotated[float, Field(description="End x, widget-local.")],
    to_y: Annotated[float, Field(description="End y, widget-local.")],
    app: Annotated[AppName | None, APP_FIELD] = None,
    steps: Annotated[
        int, Field(default=10, description="Intermediate move events between press and release.")
    ] = 10,
    hold_ms: Annotated[
        int, Field(default=0, description="Pause after pressing, before moving.")
    ] = 0,
    screenshot: Annotated[
        bool, Field(default=False, description="Also return a screenshot afterwards.")
    ] = False,
) -> list[Any]:
    """Press, move and release: a mouse drag in widget-local coordinates.

    This is the right tool for a CarPlay swipe and for moving or resizing a
    widget on the editor canvas. It is NOT the tool for dragging from the editor
    palette onto the canvas -- that uses Qt's QDrag, whose nested event loop
    reads real platform events and cannot be driven synthetically. Use
    editor_palette_drag for that.

    A drag shorter than Qt's startDragDistance comes back with a warning, since
    Qt may read it as a click.
    """
    try:
        result = _call(
            app,
            "input.drag",
            {
                "target": target,
                "from_x": from_x,
                "from_y": from_y,
                "to_x": to_x,
                "to_y": to_y,
                "steps": steps,
                "hold_ms": hold_ms,
                "screenshot": screenshot,
            },
        )
    except (AgentError, LaunchError, OSError) as exc:
        return [_fail(exc)]

    shot = result.pop("screenshot", None)
    parts: list[Any] = [json.dumps(result, indent=2)]
    if shot:
        parts.extend(_screenshot_content(shot))
    return parts


@mcp.tool()
def input_drop(
    target: Annotated[str, TARGET_FIELD],
    x: Annotated[float, Field(description="Drop x, widget-local.")],
    y: Annotated[float, Field(description="Drop y, widget-local.")],
    mime: Annotated[
        dict[str, str],
        Field(description='Mime payload, e.g. {"text/plain": "carplay"}.'),
    ],
    app: Annotated[AppName | None, APP_FIELD] = None,
    screenshot: Annotated[
        bool, Field(default=False, description="Also return a screenshot afterwards.")
    ] = False,
) -> list[Any]:
    """Synthesize a drag-and-drop onto a widget that accepts drops.

    Sends the real QDragEnter/QDragMove/QDrop sequence straight to the target,
    bypassing the drag source (QDrag::exec cannot be driven synthetically). The
    receiving side -- the accept/reject logic and the drop handler -- runs for
    real, which is where the behaviour worth testing lives.

    If the widget rejects the drag on entry you get an error naming the formats
    you sent, which usually means they do not match what its handler looks for.
    """
    try:
        result = _call(
            app,
            "input.drop",
            {"target": target, "x": x, "y": y, "mime": mime, "screenshot": screenshot},
        )
    except (AgentError, LaunchError, OSError) as exc:
        return [_fail(exc)]

    shot = result.pop("screenshot", None)
    parts: list[Any] = [json.dumps(result, indent=2)]
    if shot:
        parts.extend(_screenshot_content(shot))
    return parts


# --------------------------------------------------------------------- editor


@mcp.tool()
def editor_palette() -> str:
    """List the widget types that can be added, with their friendly names."""
    try:
        return json.dumps(_call("editor", "editor.palette"), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_items() -> str:
    """List what is currently on the editor canvas, with ids and geometry."""
    try:
        return json.dumps(_call("editor", "editor.items"), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_add_widget(
    type: Annotated[str, Field(description="Widget type, e.g. 'carplay'. See editor_palette.")],
    x: Annotated[int, Field(description="Canvas x.")],
    y: Annotated[int, Field(description="Canvas y.")],
    width: Annotated[
        int | None,
        Field(default=None, description="Width; omit (with height) to use the size hint."),
    ] = None,
    height: Annotated[int | None, Field(default=None, description="Height.")] = None,
    container: Annotated[
        str | None,
        Field(
            default=None,
            description="A page_stack selector to add the widget to one of its pages; x and y are then relative to the stack.",
        ),
    ] = None,
    page: Annotated[
        str | int | None,
        Field(default=None, description="With container: the page name or index. Omit for the page being shown."),
    ] = None,
) -> str:
    """Add a widget to the editor canvas and select it.

    Goes through the same Canvas::addWidget that a palette drag ends up calling,
    so the result is identical to dragging one in by hand. With `container` it
    goes on a page_stack's page instead.
    """
    params: dict[str, Any] = {"type": type, "x": x, "y": y, "width": width, "height": height}
    if container is not None:
        params["container"] = container
        if page is not None:
            params["page"] = page
    try:
        return json.dumps(_call("editor", "editor.add_widget", params), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_palette_drag(
    type: Annotated[str, Field(description="Widget type to drag in.")],
    x: Annotated[float, Field(description="Canvas x to drop at.")],
    y: Annotated[float, Field(description="Canvas y to drop at.")],
) -> str:
    """Drag a widget from the palette onto the canvas, the way a user would.

    Builds the mime payload exactly as WidgetPalette::startDrag does and feeds it
    to the real drop path. Prefer this over editor_add_widget when you want to
    exercise the drag-and-drop code rather than just arrange a layout: it covers
    everything except the few lines inside QDrag::exec().
    """
    try:
        return json.dumps(
            _call("editor", "editor.palette_drag", {"type": type, "x": x, "y": y}), indent=2
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_move(
    target: Annotated[str, TARGET_FIELD],
    x: Annotated[int, Field(description="New canvas x.")],
    y: Annotated[int, Field(description="New canvas y.")],
) -> str:
    """Move a widget on the editor canvas to an exact position."""
    try:
        return json.dumps(_call("editor", "editor.move", {"target": target, "x": x, "y": y}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_resize(
    target: Annotated[str, TARGET_FIELD],
    width: Annotated[int, Field(description="New width.")],
    height: Annotated[int, Field(description="New height.")],
) -> str:
    """Resize a widget on the editor canvas."""
    try:
        return json.dumps(
            _call("editor", "editor.resize", {"target": target, "width": width, "height": height}),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_select(target: Annotated[str, TARGET_FIELD]) -> str:
    """Select a widget on the canvas, as clicking it would."""
    try:
        return json.dumps(_call("editor", "editor.select", {"target": target}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_pages(target: Annotated[str, Field(description="A page_stack selector, e.g. '#main_pages'.")]) -> str:
    """List a page_stack's pages in the editor: name, in_cycle, whether it is the
    page being previewed, and the widgets on it."""
    try:
        return json.dumps(_call("editor", "editor.pages", {"target": target}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_page_edit(
    target: Annotated[str, Field(description="A page_stack selector.")],
    action: Annotated[
        Literal["add", "remove", "rename", "set_in_cycle", "move", "show"],
        Field(
            description=(
                "add: a new page (optional `name`). remove: `page` (not the last). rename: `page` to `name`; "
                "default_page, triggers and page buttons aimed at it follow. set_in_cycle: `page`, `in_cycle`. "
                "move: `page` to position `index`. show: preview `page` (not an edit)."
            )
        ),
    ],
    page: Annotated[str | int | None, Field(default=None, description="Page name or index.")] = None,
    name: Annotated[str | None, Field(default=None, description="For add and rename.")] = None,
    in_cycle: Annotated[bool | None, Field(default=None, description="For set_in_cycle.")] = None,
    index: Annotated[int | None, Field(default=None, description="For move: the new position, from 0.")] = None,
) -> str:
    """Change a page_stack's pages in the editor. Every change but `show` is one
    undo step. Returns the pages afterwards."""
    method = {
        "add": "editor.add_page",
        "remove": "editor.remove_page",
        "rename": "editor.rename_page",
        "set_in_cycle": "editor.set_page",
        "move": "editor.move_page",
        "show": "editor.show_page",
    }[action]
    params: dict[str, Any] = {"target": target}
    for key, value in (("page", page), ("name", name), ("in_cycle", in_cycle), ("index", index)):
        if value is not None:
            params[key] = value
    try:
        return json.dumps(_call("editor", method, params), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_move_to_page(
    target: Annotated[str, TARGET_FIELD],
    page: Annotated[str | int, Field(description="The page name or index to move it to, on the same stack.")],
) -> str:
    """Move a widget on a page_stack's page to another page of that stack."""
    try:
        return json.dumps(_call("editor", "editor.move_to_page", {"target": target, "page": page}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_delete(target: Annotated[str, TARGET_FIELD]) -> str:
    """Remove a widget from the editor canvas."""
    try:
        return json.dumps(_call("editor", "editor.delete", {"target": target}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_set_mode(
    editor_mode: Annotated[
        bool,
        Field(
            description=(
                "True: grid and selection chrome, frames capture clicks. False: "
                "frames become mouse-transparent and clicks reach the live widgets."
            )
        ),
    ],
) -> str:
    """Toggle the editor's edit/live mode.

    Worth knowing: in live mode the frames set WA_TransparentForMouseEvents, so a
    click aimed at a frame does nothing. ui_snapshot reports that flag.
    """
    try:
        return json.dumps(_call("editor", "editor.set_mode", {"editor_mode": editor_mode}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_save(path: Annotated[str, Field(description="Where to write the YAML.")]) -> str:
    """Save the editor canvas as a dashboard YAML config."""
    try:
        return json.dumps(_call("editor", "editor.save", {"path": path}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_load(path: Annotated[str, Field(description="YAML config to open.")]) -> str:
    """Load a dashboard YAML config into the editor canvas."""
    try:
        return json.dumps(_call("editor", "editor.load", {"path": path}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


WINDOW_FIELD = Field(description="A window's index, or its name. See editor_windows.")


@mcp.tool()
def editor_windows() -> str:
    """List the config's windows: name, display, scale, size, and which is shown.

    A config holds one or more windows and the canvas shows one at a time. Every
    other editor tool acts on the window being shown.
    """
    try:
        return json.dumps(_call("editor", "editor.windows"), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_select_window(window: Annotated[int | str, WINDOW_FIELD]) -> str:
    """Show another window on the canvas. Not an edit; nothing is changed."""
    try:
        return json.dumps(_call("editor", "editor.select_window", {"window": window}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_add_window(
    name: Annotated[str | None, Field(default=None, description="Window name; omit for a fresh one.")] = None,
    display: Annotated[
        str | None,
        Field(default=None, description="'primary' or 'secondary'; omit for the first one no window has."),
    ] = None,
    width: Annotated[int | None, Field(default=None, description="Design width; omit (with height) for the default.")] = None,
    height: Annotated[int | None, Field(default=None, description="Design height.")] = None,
) -> str:
    """Add a window to the config and show it. Undoable.

    Refused when the name is taken or every display already has a window: the
    loader rejects both, so the editor will not build a file it cannot open.
    """
    try:
        return json.dumps(
            _call(
                "editor",
                "editor.add_window",
                {"name": name, "display": display, "width": width, "height": height},
            ),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def editor_remove_window(window: Annotated[int | str, WINDOW_FIELD]) -> str:
    """Remove a window from the config. Undoable. The last window cannot be removed."""
    try:
        return json.dumps(_call("editor", "editor.remove_window", {"window": window}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


# --------------------------------------------------------------- widget config


@mcp.tool()
def widget_describe_config(
    app: Annotated[AppName | None, APP_FIELD] = None,
    type: Annotated[
        str | None,
        Field(
            default=None,
            description="Widget type name, e.g. 'mercedes_190e_speedometer'. Or pass target.",
        ),
    ] = None,
    target: Annotated[
        str | None, Field(default=None, description="A live widget to describe instead.")
    ] = None,
) -> str:
    """List a widget's settable fields: names, types, defaults, enum values, docs.

    Read this before widget_set_config rather than guessing field names -- an
    unknown field is rejected outright, and the descriptions come from what the
    widget's author wrote.
    """
    try:
        return json.dumps(
            _call(app, "widget.describe_config", {"type": type, "target": target}), indent=2
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def pages_list(app: Annotated[AppName | None, APP_FIELD] = None) -> str:
    """Every page_stack in the app: id, current and previous page, each page's
    widgets and whether it is visible, and each trigger's state (valid, primed,
    how often it has fired). A trigger that is not primed has never heard from
    its topic -- the first thing to rule out when a button "does nothing"."""
    try:
        return json.dumps(_call(app, "pages.list"), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def pages_command(
    target: Annotated[str, Field(description="The page_stack's id.")],
    action: Annotated[
        Literal["next", "prev", "go_to", "back"],
        Field(description="next/prev cycle (skipping in_cycle: false pages); go_to needs page; back toggles."),
    ],
    page: Annotated[str | None, Field(default=None, description="Page name, for go_to.")] = None,
    app: Annotated[AppName | None, APP_FIELD] = None,
) -> str:
    """Change a page_stack's page directly, without the bus. Returns the current
    and previous page and whether anything changed. The bus route is
    zenoh_publish on dashboard/pages/<id>/command (PageStackCommand)."""
    params: dict[str, Any] = {"target": target, "action": action}
    if page is not None:
        params["page"] = page
    try:
        return json.dumps(_call(app, "pages.command", params), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def widget_get_config(
    target: Annotated[str, TARGET_FIELD],
    app: Annotated[AppName | None, APP_FIELD] = None,
) -> str:
    """Read a live widget's current configuration as JSON."""
    try:
        return json.dumps(_call(app, "widget.get_config", {"target": target}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def widget_set_config(
    target: Annotated[str, TARGET_FIELD],
    config: Annotated[
        dict[str, Any],
        Field(
            description=(
                "Only the fields to change. Everything you do not name keeps its "
                "current value. Nested structs take nested objects."
            )
        ),
    ],
    app: Annotated[AppName | None, APP_FIELD] = None,
    screenshot: Annotated[
        bool, Field(default=False, description="Also return a screenshot afterwards.")
    ] = False,
) -> list[Any]:
    """Change a live widget's configuration and rebuild it in place.

    The change is all-or-nothing: if any field is unknown or the wrong type, the
    call is rejected and nothing changes, with the problems listed. Geometry, id
    and position are preserved, so selectors and refs stay valid.
    """
    try:
        result = _call(app, "widget.set_config", {"target": target, "config": config})
    except (AgentError, LaunchError, OSError) as exc:
        return [_fail(exc)]

    parts: list[Any] = [json.dumps(result, indent=2)]
    if screenshot:
        try:
            shot = _call(app, "ui.screenshot", {"target": target})
            parts.extend(_screenshot_content(shot))
        except (AgentError, LaunchError, OSError) as exc:
            parts.append(_fail(exc))
    return parts


# ----------------------------------------------------------------------- zenoh


@mcp.tool()
def zenoh_list(
    app: Annotated[AppName | None, APP_FIELD] = None,
    key: Annotated[
        str, Field(default="**", description="Key expression filter, e.g. 'vehicle/**'.")
    ] = "**",
    window_ms: Annotated[
        int, Field(default=1000, description="How long to listen for traffic.")
    ] = 1000,
) -> str:
    """List the zenoh topics currently carrying traffic, with schema and rate.

    Topics are discovered by listening, because zenoh has no retained messages
    and no registry. An empty result means nothing published during the window,
    NOT that nothing exists -- a slow publisher looks the same as an absent one.
    Try a longer window_ms before concluding a topic is missing.
    """
    try:
        return json.dumps(
            _call(app, "zenoh.list", {"key": key, "window_ms": window_ms, "_timeout_ms": window_ms + 5000}),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def zenoh_read(
    key: Annotated[str, Field(description="Exact zenoh key, e.g. 'vehicle/speed_mps'.")],
    app: Annotated[AppName | None, APP_FIELD] = None,
    timeout_ms: Annotated[
        int, Field(default=2000, description="How long to wait for a sample.")
    ] = 2000,
) -> str:
    """Read the next sample on a zenoh key, decoded to JSON.

    Works for every schema in the registry with no per-schema support, because
    the decode goes through Cap'n Proto's dynamic API using the schema name the
    publisher stamps on each sample.
    """
    try:
        return json.dumps(
            _call(app, "zenoh.read", {"key": key, "timeout_ms": timeout_ms, "_timeout_ms": timeout_ms + 5000}),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def zenoh_publish(
    key: Annotated[str, Field(description="Zenoh key to publish on.")],
    schema: Annotated[
        str, Field(description="Schema name, e.g. 'VehicleSpeed'. See zenoh_describe_schema.")
    ],
    fields: Annotated[
        dict[str, Any],
        Field(description='Message fields, e.g. {"speedMps": 27.0, "timestamp": 0}.'),
    ],
    app: Annotated[AppName | None, APP_FIELD] = None,
) -> str:
    """Publish a message onto the vehicle bus. This is the fastest feedback loop.

    Set a value, screenshot the gauge that subscribes to it, and see whether the
    needle moved -- no test_data_publisher, no CAN bus, no car. Publishing stamps
    the same encoding a real publisher uses, so subscribers accept it and their
    schema checks stay quiet.

    Rejected all-or-nothing if any field is unknown or the wrong type, with the
    problems listed. Note it publishes to the whole bus, so anything else
    listening sees it too.
    """
    try:
        return json.dumps(
            _call(app, "zenoh.publish", {"key": key, "schema": schema, "fields": fields}),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def zenoh_rate(
    key: Annotated[str, Field(description="Key expression to measure.")],
    app: Annotated[AppName | None, APP_FIELD] = None,
    window_ms: Annotated[int, Field(default=1000, description="Measurement window.")] = 1000,
) -> str:
    """Measure how fast a key is publishing. Useful for 'is this stream alive?'."""
    try:
        return json.dumps(
            _call(app, "zenoh.rate", {"key": key, "window_ms": window_ms, "_timeout_ms": window_ms + 5000}),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def zenoh_describe_schema(
    app: Annotated[AppName | None, APP_FIELD] = None,
    schema: Annotated[
        str | None,
        Field(default=None, description="Schema name. Omit to list every known schema."),
    ] = None,
) -> str:
    """List the fields of a capnp schema, or every schema the build knows about.

    Read this before zenoh_publish rather than guessing field names.
    """
    try:
        return json.dumps(_call(app, "zenoh.describe_schema", {"schema": schema}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


# ----------------------------------------------------------------------- scope

# These are ergonomics, not capability. Every scope.* method is reachable
# through app_call from the moment the C++ side registers it; a typed wrapper
# buys a schema the model can see without asking, which is worth having for the
# verbs used constantly and not worth writing for the rest.

SCOPE_APP: AppName = "scope"


@mcp.tool()
def scope_panels() -> str:
    """List the scope's panels, what each plots, and the panel types available."""
    try:
        return json.dumps(_call(SCOPE_APP, "scope.panels"), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_add_panel(
    type: Annotated[
        str, Field(default="time_series", description="Panel type; see scope_panels.")
    ] = "time_series",
    id: Annotated[
        str | None,
        Field(default=None, description="Stable id for the panel. Generated when omitted."),
    ] = None,
) -> str:
    """Add a panel to the scope window.

    New panels tab onto the last one rather than splitting the window, because a
    fifth panel in a four-way split is unreadable. Drag the tab to split.
    """
    params: dict[str, Any] = {"type": type}
    if id:
        params["id"] = id
    try:
        return json.dumps(_call(SCOPE_APP, "scope.add_panel", params), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_remove_panel(panel: Annotated[str, Field(description="Panel id.")]) -> str:
    """Remove a panel and release the signals it was subscribed to."""
    try:
        return json.dumps(_call(SCOPE_APP, "scope.remove_panel", {"panel": panel}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_browser() -> str:
    """List the topics and fields the scope can plot.

    Topics are listed from advertisements: every publisher declares a zenoh
    liveliness token when it starts, so a topic appears here whether or not it
    has ever published anything. There is nothing to rescan and no window to
    wait for -- an empty list means no publisher is running.

    A topic whose publisher has gone away stays listed and is marked
    unreachable, so a binding is never silently lost.
    """
    try:
        return json.dumps(_call(SCOPE_APP, "scope.browser"), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_add_signal(
    panel: Annotated[str, Field(description="Panel id to add the signal to.")],
    zenoh_key: Annotated[str, Field(description="Topic, e.g. 'vehicle/engine/rpm'.")],
    field: Annotated[
        str | None,
        Field(default=None, description="Field name, e.g. 'rpm'. Resolved through the browser."),
    ] = None,
    schema: Annotated[
        str | None,
        Field(
            default=None,
            description=(
                "Schema name, e.g. 'EngineRpm'. Only needed when the browser has not seen "
                "the topic -- pass it to skip a scan."
            ),
        ),
    ] = None,
    type_category: Annotated[
        str | None,
        Field(default=None, description="capnp category ('float', 'uint', ...) when passing schema."),
    ] = None,
) -> str:
    """Plot a signal on a panel.

    The usual form names a topic and a field and lets the browser supply the
    rest, which needs a scan to have happened. Passing schema explicitly works
    before any scan.

    A panel refuses what it cannot show -- a time-series plot declines
    non-numeric fields and whole topics -- and the refusal names the candidate.
    """
    params: dict[str, Any] = {"panel": panel, "zenoh_key": zenoh_key}
    if field is not None:
        params["field"] = field
    if schema is not None:
        params["schema"] = schema
    if type_category is not None:
        params["type_category"] = type_category
    try:
        return json.dumps(_call(SCOPE_APP, "scope.add_signal", params), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_remove_signal(
    panel: Annotated[str, Field(description="Panel id.")],
    index: Annotated[int, Field(description="Zero-based index into the panel's traces.")],
) -> str:
    """Stop plotting one of a panel's signals."""
    try:
        return json.dumps(
            _call(SCOPE_APP, "scope.remove_signal", {"panel": panel, "index": index}), indent=2
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_browser_drag(
    panel: Annotated[str, Field(description="Panel id to drop onto.")],
    zenoh_key: Annotated[str, Field(description="Topic of the field to drag.")],
    field: Annotated[str, Field(description="Field name to drag.")],
) -> str:
    """Drag a signal from the browser onto a panel, exercising the drop path.

    Use scope_add_signal to just add a signal. Use this when the drag-and-drop
    behaviour itself is what you want to check: it drives the drop TARGET
    directly, because QDrag::exec() runs a nested loop over real platform events
    that synthesized ones cannot advance. Covers accept/reject and the drop
    handler; only the few lines inside exec() are left out.
    """
    try:
        return json.dumps(
            _call(
                SCOPE_APP,
                "scope.browser_drag",
                {"panel": panel, "zenoh_key": zenoh_key, "field": field},
            ),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_time_base(
    window_seconds: Annotated[
        float | None, Field(default=None, description="Seconds of history shown at once.")
    ] = None,
    mode: Annotated[
        str | None, Field(default=None, description="'live' or 'paused'.")
    ] = None,
    render_rate_hz: Annotated[
        int | None, Field(default=None, description="Redraw rate, 1-120.")
    ] = None,
    cursor: Annotated[
        float | None,
        Field(default=None, description="Shared cursor time. Pass with clear_cursor to unset."),
    ] = None,
    clear_cursor: Annotated[
        bool, Field(default=False, description="Remove the shared cursor.")
    ] = False,
    view: Annotated[
        list[float] | None,
        Field(default=None, description="[begin, end]: place the window outright."),
    ] = None,
    pan: Annotated[
        float | None, Field(default=None, description="Slide the window by this many seconds.")
    ] = None,
    zoom: Annotated[
        float | None,
        Field(default=None, description="Multiply the span. Below 1 zooms in."),
    ] = None,
    zoom_anchor: Annotated[
        float | None,
        Field(default=None, description="Instant to hold fixed while zooming. Centre by default."),
    ] = None,
    fit: Annotated[
        bool, Field(default=False, description="Show everything available.")
    ] = False,
    following: Annotated[
        bool | None,
        Field(default=None, description="Whether the right edge tracks the source."),
    ] = None,
    seek: Annotated[
        float | None,
        Field(default=None, description="Move the playhead. Seekable sources only."),
    ] = None,
    playing: Annotated[
        bool | None, Field(default=None, description="Start/stop playback. Seekable only.")
    ] = None,
    rate: Annotated[
        float | None, Field(default=None, description="Playback speed multiplier, 0.05-50.")
    ] = None,
) -> str:
    """Read or change the shared time base, and report what the source can do.

    Pausing freezes the view, not the data: buffers keep filling, so unpausing
    shows what arrived meanwhile rather than a gap. The cursor is shared across
    panels, so every panel reads out the same instant.

    NAME ONLY ONE of view/pan/zoom/fit/seek per call. They all move the window,
    so composing two produces a result that cannot be read back from the
    request; the call is rejected rather than guessed at.

    Any of them turns `following` off -- you cannot hold a span still while it
    is pinned to now -- and on a seekable source stops playback. Pass
    `following=True` in the same call to put it back, or `fit=True`, which on a
    live source lands against the live edge and resumes following by itself.

    On a recorded source THE VIEW'S RIGHT EDGE IS THE PLAYHEAD: moving the view
    seeks, which is what refills the panels' buffers. `sample_stats` is how you
    check that actually happened.

    Called with no arguments this just reports the current state.
    """
    params: dict[str, Any] = {}
    if window_seconds is not None:
        params["window_seconds"] = window_seconds
    if mode is not None:
        params["mode"] = mode
    if render_rate_hz is not None:
        params["render_rate_hz"] = render_rate_hz
    if clear_cursor:
        params["cursor"] = None
    elif cursor is not None:
        params["cursor"] = cursor
    if view is not None:
        params["view"] = view
    if pan is not None:
        params["pan"] = pan
    if zoom is not None:
        params["zoom"] = (
            {"factor": zoom, "anchor": zoom_anchor} if zoom_anchor is not None else zoom
        )
    if fit:
        params["fit"] = True
    if following is not None:
        params["following"] = following
    if seek is not None:
        params["seek"] = seek
    if playing is not None:
        params["playing"] = playing
    if rate is not None:
        params["rate"] = rate
    try:
        return json.dumps(_call(SCOPE_APP, "scope.time_base", params), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_density(
    buckets: Annotated[
        int, Field(default=200, description="How many time slices to count over, 1-4096.")
    ] = 200,
) -> str:
    """Count messages per time slice across everything the view can reach.

    This is what the overview strip draws behind the window handle, as numbers.
    A screenshot cannot tell you whether that background is the real shape of
    the recording or an artefact -- the same reason `scope_sample_stats` beats a
    picture. The bucket sum against `scope.capture`'s `messages` is the
    assertion worth making.

    `exact` is False when the source declined to answer cheaply rather than
    slowly: a bag counts from its part index, which knows how many messages a
    part holds but not where inside it they fell, so a single-part recording is
    one flat block and says so.
    """
    try:
        return json.dumps(
            _call(SCOPE_APP, "scope.density", {"buckets": buckets}), indent=2
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_source(
    path: Annotated[
        str | None, Field(default=None, description="Bag DIRECTORY to review.")
    ] = None,
    online: Annotated[
        bool | None,
        Field(
            default=None,
            description="True attaches to the bus and starts capturing; False detaches and "
            "lands on the session capture.",
        ),
    ] = None,
    review_capture: Annotated[
        bool, Field(default=False, description="Review what the online session captured.")
    ] = False,
    save_to: Annotated[
        str | None, Field(default=None, description="Write the capture out as a bag directory.")
    ] = None,
) -> str:
    """Report or change what is behind the panels: the bus, a bag, or the capture.

    Scope starts OFFLINE and opens no zenoh session until you set `online=True`.
    Going online starts a capture of the WHOLE BUS, so `review_capture` reaches
    signals nobody thought to plot at the time.

    The capture is a SNAPSHOT of the online session, not a tail: going offline
    stops it. So the interval you spend scrubbing is not captured -- go back
    online before you need the next one.

    With no arguments this reports the current source: `mode` (online/offline),
    `kind` (live/recorded/empty) and `decodes_pending`. A recorded source decodes
    each signal once on a background thread, so anything reading `sample_stats`
    or taking a screenshot before that reaches zero is looking at an unfinished
    picture rather than a broken one.
    """
    try:
        if path is not None:
            _call(SCOPE_APP, "scope.open_recording", {"path": path})
        elif review_capture:
            _call(SCOPE_APP, "scope.review_capture", {})
        elif online is not None:
            _call(SCOPE_APP, "scope.set_mode", {"mode": "online" if online else "offline"})
        if save_to is not None:
            _call(SCOPE_APP, "scope.save_recording", {"path": save_to})
        return json.dumps(_call(SCOPE_APP, "scope.source", {}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_sample_stats(
    panel: Annotated[
        str | None, Field(default=None, description="Limit to one panel. All panels when omitted.")
    ] = None,
) -> str:
    """Report what each plotted signal has actually received.

    Counts, drops, the retained time span, and min/max/last. This is how you
    check a plot without looking at it: a screenshot shows a line, this says
    what the line is made of. `dropped` above zero means samples were discarded
    before reaching the plot, which makes the trace a lie about the data.
    """
    params: dict[str, Any] = {}
    if panel:
        params["panel"] = panel
    try:
        return json.dumps(_call(SCOPE_APP, "scope.sample_stats", params), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_panel_config(
    panel: Annotated[str, Field(description="Panel id.")],
    config: Annotated[
        dict[str, Any] | None,
        Field(
            default=None,
            description="Fields to change. Omit to read the current config instead.",
        ),
    ] = None,
    describe: Annotated[
        bool, Field(default=False, description="Return the config's field schema instead.")
    ] = False,
) -> str:
    """Read, describe or change a panel's configuration.

    Setting is partial but all-or-nothing: only the fields you name are touched,
    and an unknown field name is an error rather than a silent no-op. Changing
    the traces list rebinds the panel's signals.
    """
    try:
        if describe:
            return json.dumps(
                _call(SCOPE_APP, "scope.panel_describe_config", {"panel": panel}), indent=2
            )
        if config is None:
            return json.dumps(
                _call(SCOPE_APP, "scope.panel_get_config", {"panel": panel}), indent=2
            )
        return json.dumps(
            _call(SCOPE_APP, "scope.panel_set_config", {"panel": panel, "config": config}),
            indent=2,
        )
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def scope_workspace(
    path: Annotated[str, Field(description="Path to a workspace YAML file.")],
    save: Annotated[
        bool, Field(default=False, description="Save to the path instead of loading from it.")
    ] = False,
) -> str:
    """Load or save a scope workspace.

    A workspace is the panels, what each plots, the time base and the dock
    arrangement. Loading replaces everything currently open.
    """
    try:
        method = "scope.save" if save else "scope.load"
        return json.dumps(_call(SCOPE_APP, method, {"path": path}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


# ------------------------------------------------------------------ escape hatch


@mcp.tool()
def app_call(
    method: Annotated[
        str, Field(description="RPC method name, e.g. 'ui.snapshot'. See app_methods.")
    ],
    app: Annotated[AppName | None, APP_FIELD] = None,
    params: Annotated[
        dict[str, Any] | None, Field(default=None, description="Method parameters.")
    ] = None,
) -> str:
    """Call any control-interface method directly.

    An escape hatch for methods this server has no typed wrapper for yet --
    including any the application registered for itself. Use app_methods to see
    what the running build supports.
    """
    try:
        return json.dumps(_call(app, method, params or {}), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


@mcp.tool()
def app_methods(app: Annotated[AppName | None, APP_FIELD] = None) -> str:
    """List the RPC methods the running application supports."""
    try:
        return json.dumps(_call(app, "rpc.methods"), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _fail(exc)


# ------------------------------------------------------------------ simulators

def _running() -> list[str]:
    return [a["app"] for a in supervisor.list() if a["running"]]


sim_tools.register(mcp, _call, _fail, _running)
re_tools.register(mcp, _call, _fail, _running)
