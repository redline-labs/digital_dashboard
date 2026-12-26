"""The sim_* tools against a real pdm32_sim, through the supervisor as an agent reaches it.

Skipped unless the simulator is built and its firmware image is named: none is in
the tree. From tools/mcp_dashboard, with the options conftest.py lists:
`uv run --with pytest pytest tests --pdm32-firmware /path/to/pdm.hex`.
"""

from __future__ import annotations

import json
from pathlib import Path

import pytest

from redline_mcp import server as srv
from redline_mcp import sim_tools as sim
from redline_mcp import supervisor
from redline_mcp.supervisor import LaunchError, apps, binary_for, boards, simulators


def _built() -> bool:
    try:
        binary_for("pdm32_sim")
    except LaunchError:
        return False
    return True


needs_sim = pytest.mark.skipif(not _built(), reason="pdm32_sim not built")


@pytest.fixture
def stepped(image):
    srv.supervisor.launch(
        "pdm32_sim",
        extra_args=[
            "--stepped",
            "--firmware", image("--pdm32-firmware"),
            "--scenario", "sims/boards/pdm32/scenarios/short_output.json",
            # Its own topics, so a test run never lands on a bench's vehicle/can0.
            "-c", str(Path(__file__).with_name("pdm32_test.yaml")),
        ],
    )
    yield
    srv.supervisor.quit("pdm32_sim")


def j(text: str):
    return json.loads(text)


def test_no_simulator_is_said_plainly():
    srv.supervisor.shutdown()
    assert sim.sim_status().startswith("LaunchError: No simulator is running")


@needs_sim
def test_input_drives_output_then_short_faults(stepped):
    assert j(sim.sim_status())["firmware_run_mode"] == 0
    j(sim.sim_run(until=1.5))
    values = j(sim.sim_read(["out[1].pin", "can:PDM_Output_Status_1"]))["values"]
    assert values["out[1].pin"] == 1
    assert values["can:PDM_Output_Status_1"] == 1
    j(sim.sim_set_load(1, "short"))
    j(sim.sim_run(seconds=0.5))
    out1 = j(sim.sim_outputs())[0]
    assert out1["status"] & 0x02
    assert "fault" in out1["status_text"]


@needs_sim
def test_breakpoint_by_function_and_backtrace(stepped):
    bp = j(sim.sim_break(function="EvaluateCompiledLogicChannels"))["id"]
    stop = j(sim.sim_run(seconds=1.0))
    assert stop["reason"] == "break" and stop["where"] == "EvaluateCompiledLogicChannels"
    assert any("MainLoop" in f["where"] for f in j(sim.sim_backtrace()))
    j(sim.sim_clear(id=bp))


@needs_sim
def test_bad_parameters_come_back_with_their_reason(stepped):
    assert sim.sim_can_send(0x123, "zz").startswith("BAD_PARAMS")
    assert sim.sim_write("g_runMode", 1).startswith("BAD_PARAMS")  # memory needs --allow-write


@needs_sim
def test_a_simulator_is_never_the_default_app(stepped):
    # With only the simulator running, a call that names no app has nothing to mean.
    with pytest.raises(LaunchError):
        srv.supervisor.get(None)
    info = j(srv.app_info(app="pdm32_sim"))
    assert info["app"] == "pdm32_sim" and info["time"] == "stepped"
    logs = j(srv.app_logs(app="pdm32_sim", grep="firmware"))
    assert logs["records"]


# ---------------------------------------------------------------------------- m150_sim


def _m150_built() -> bool:
    try:
        binary_for("m150_sim")
    except LaunchError:
        return False
    return True


needs_m150 = pytest.mark.skipif(not _m150_built(), reason="m150_sim not built")


@pytest.fixture
def m150_stepped(image):
    srv.supervisor.launch(
        "m150_sim",
        extra_args=[
            "--stepped",
            "--image", image("--m150-image"),
            "--symbols", image("--m150-symbols"),
            "-c", str(Path(__file__).with_name("m150_test.yaml")),
        ],
    )
    yield
    srv.supervisor.quit("m150_sim")


@needs_m150
def test_m150_the_same_debugger_tools(m150_stepped):
    # the tools find the one simulator running
    assert j(sim.sim_status())["engine"] == "jit"
    bp = j(sim.sim_break(function="fw_main"))["id"]
    stop = j(sim.sim_run(seconds=1.0))
    assert stop["reason"] == "break" and stop["where"] == "fw_main" and stop["id"] == bp
    regs = j(sim.sim_registers())
    assert regs["pc"] == stop["pc"] and "r31" in regs
    assert j(sim.sim_disasm(count=1))[0]["text"] == "stwu r1,-64(r1)"
    assert any(f["where"].startswith("main+") for f in j(sim.sim_backtrace()))
    j(sim.sim_clear())
    assert j(sim.sim_step(count=3))["reason"] == "step"
    j(sim.sim_break(function="ltc_init"))
    assert j(sim.sim_run(seconds=0.1))["where"] == "ltc_init"
    j(sim.sim_clear())
    assert j(sim.sim_finish())["where"].startswith("fw_main+")
    assert any("M150 MVP kernel" in line for line in j(sim.sim_console())["lines"])
    assert sim.sim_write("r3", 1).startswith("BAD_PARAMS")  # registers need --allow-write


# ---------------------------------------------------------------------------- bd992_sim


def _bd992_built() -> bool:
    try:
        binary_for("bd992_sim")
    except LaunchError:
        return False
    return True


needs_bd992 = pytest.mark.skipif(not _bd992_built(), reason="bd992_sim not built")


@pytest.fixture
def bd992_stepped(image):
    srv.supervisor.launch(
        "bd992_sim",
        extra_args=["--stepped", "--timg", image("--bd992-timg"),
                    "-c", str(Path(__file__).with_name("bd992_test.yaml"))],
    )
    yield
    srv.supervisor.quit("bd992_sim")


@needs_bd992
def test_bd992_the_same_debugger_tools(bd992_stepped):
    status = j(sim.sim_status())
    assert status["engine"] == "jit" and len(status["cores"]) == 2
    # the monitor programs PL UART 1's divisor: a write watch stops there, on the core that did it
    w = j(sim.sim_watch(name="0x83C1000C", on="write"))["id"]
    stop = j(sim.sim_run(seconds=1.0))
    assert stop["reason"] == "watch" and stop["id"] == w
    regs = j(sim.sim_registers())
    assert regs["core"] == 0 and "cpsr" in regs
    assert j(sim.sim_read(names=["0x83C1000C", "pl_configured"]))["values"]["0x83C1000C"] == 128
    j(sim.sim_clear())
    assert j(sim.sim_step(count=2))["reason"] == "step"
    assert sim.sim_write("r3", 1).startswith("BAD_PARAMS")  # registers need --allow-write


@needs_bd992
def test_bd992_profile_records_what_runs(bd992_stepped, tmp_path):
    assert j(sim.sim_profile("start"))["recording"] is True
    j(sim.sim_run(seconds=0.5))
    status = j(sim.sim_profile("stop"))
    assert status["recording"] is False and status["bytes"] > 10_000 and status["edges"] > 10
    out = tmp_path / "profile.tsv"
    saved = j(sim.sim_profile("save", path=str(out)))
    assert saved["path"] == str(out)
    lines = out.read_text().splitlines()
    runs = [l.split("\t") for l in lines if l.startswith("R\t")]
    edges = [l.split("\t") for l in lines if l.startswith("E\t")]
    assert runs and edges and len(edges) == status["edges"]
    assert all(int(r[2], 16) > int(r[1], 16) for r in runs)
    assert {e[3] for e in edges} <= {"call", "jump"}
    # stopped: running on records nothing more
    j(sim.sim_run(seconds=0.1))
    assert j(sim.sim_profile("status"))["bytes"] == status["bytes"]
    assert j(sim.sim_profile("clear"))["bytes"] == 0


@needs_bd992
def test_bd992_can_through_the_agent_tools(bd992_stepped):
    # a blank unit's CAN pins are a serial port's; the receiver's own DCOL mux-select command moves them to CAN
    j(sim.sim_run(until=6.0))
    sent = j(sim.sim("serial.send", {"port": "pl.uart0", "data": "02004803" "00FE01" "4A03"}))
    assert sent is not None
    j(sim.sim_run(until=8.4))
    assert j(sim.sim("serial", {"port": "pl.uart0"}))["data"].upper().startswith("06")  # ACK
    claims = j(sim.sim_can_recv(id=0x18EEFFDA))["frames"]
    assert len(claims) >= 2
    # a J1939 request for the address claim is answered
    since = j(sim.sim_can_recv())["next"]
    j(sim.sim_can_send(id=0x18EAFFFE, data="00EE00"))
    j(sim.sim_run(seconds=0.15))  # it debounces
    after = j(sim.sim_can_recv(since=since))["frames"]
    assert any(f["id"] == 0x18EEFFDA for f in after)


# ---------------------------------------------------------------------------- grayhill3k_sim


def _grayhill3k_built() -> bool:
    try:
        binary_for("grayhill3k_sim")
    except LaunchError:
        return False
    return True


needs_grayhill3k = pytest.mark.skipif(not _grayhill3k_built(), reason="grayhill3k_sim not built")


@pytest.fixture
def grayhill3k_stepped(image):
    srv.supervisor.launch(
        "grayhill3k_sim",
        extra_args=[
            "--stepped",
            "--flash", image("--grayhill3k-flash"),
            "--eeprom", image("--grayhill3k-eeprom"),
            "-c", str(Path(__file__).with_name("grayhill3k_test.yaml")),
        ],
    )
    yield
    srv.supervisor.quit("grayhill3k_sim")


@needs_grayhill3k
def test_grayhill3k_keys_leds_and_the_debugger(grayhill3k_stepped):
    j(sim.sim_run(seconds=0.2))
    boot = next(f for f in j(sim.sim_can_recv())["frames"] if f["data"] == "00")
    node = boot["id"] - 0x700
    assert boot["from_device"] is True and boot["port"] == "CAN"
    j(sim.sim_can_send(id=0, data=f"01{node:02X}"))
    # indicator 2 of key 1
    j(sim.sim_can_send(id=0x200 + node, data="0200000000000000"))
    j(sim.sim_run(seconds=0.1))
    leds = j(sim.sim_leds())
    assert leds["indicators"][0] == {"key": 1, "lit": [False, True, False]}
    assert j(sim.sim_press_key(key=4, seconds=0.2))["pressed"] == [4]
    j(sim.sim_run(seconds=0.15))  # it debounces
    assert j(sim.sim_can_recv(id=0x180 + node))["frames"][-1]["data"] == "080000"
    j(sim.sim_run(seconds=0.2))
    assert j(sim.sim_can_recv(id=0x180 + node))["frames"][-1]["data"] == "000000"
    before = j(sim.sim_registers())
    assert "r31" in before and "sreg" in before
    assert j(sim.sim_step(count=2))["reason"] == "step"
    assert j(sim.sim_registers())["cycles"] > before["cycles"]
    assert sim.sim_press_key(key=16).startswith("BAD_PARAMS")  # a 15-key one


# ---------------------------------------------------------------------------- blackbox_sim


def _blackbox_built() -> bool:
    try:
        binary_for("blackbox_sim")
    except LaunchError:
        return False
    return True


needs_blackbox = pytest.mark.skipif(not _blackbox_built(), reason="blackbox_sim not built")


@pytest.fixture
def blackbox_stepped(image):
    srv.supervisor.launch(
        "blackbox_sim",
        extra_args=["--stepped", "--dump", image("--blackbox-dump"),
                    "-c", str(Path(__file__).with_name("blackbox_test.yaml"))],
    )
    yield
    srv.supervisor.quit("blackbox_sim")


@needs_blackbox
def test_blackbox_frames_inputs_and_the_debugger(blackbox_stepped):
    j(sim.sim_run(seconds=0.5))
    frames = j(sim.sim_can_recv())["frames"]
    assert {f["id"] for f in frames} >= set(range(0x100, 0x107))
    assert j(sim.sim_inputs())["supply.v"] == pytest.approx(12.0, abs=0.01)
    j(srv.app_call(app="blackbox_sim", method="input.set", params={"input": "supply.v", "value": 13.8}))
    assert j(sim.sim_inputs())["supply.v"] == pytest.approx(13.8, abs=0.01)
    assert any(s["name"] == "supply.v" and s["settable"] for s in j(sim.sim_io()))
    # its serial port answers a ping
    since = j(srv.app_call(app="blackbox_sim", method="serial"))["next"]
    j(srv.app_call(app="blackbox_sim", method="serial.send", params={"data": "5001"}))
    j(sim.sim_run(seconds=0.1))
    assert len(j(srv.app_call(app="blackbox_sim", method="serial", params={"since": since}))["data"]) == 18
    before = j(sim.sim_registers())
    assert j(sim.sim_step(count=2))["reason"] == "step"
    assert j(sim.sim_registers()) != before


# ---------------------------------------------------------------------------- two boards at once


@needs_grayhill3k
@needs_blackbox
def test_two_boards_run_together_and_board_says_which(grayhill3k_stepped, blackbox_stepped):
    run, registers, status = (sim.with_board(t) for t in (sim.sim_run, sim.sim_registers, sim.sim_status))
    # Neither is meant unless it is named.
    assert "pass board=" in status()
    before = {b: j(status(board=b))["t"] for b in ("grayhill3k", "blackbox")}
    j(run(seconds=0.25, board="blackbox"))
    j(run(seconds=0.5, board="grayhill3k"))
    assert "psw" in j(registers(board="blackbox"))
    assert "r31" in j(registers(board="grayhill3k_sim"))
    # Each kept its own time, and naming one did not outlast the call.
    assert abs(j(status(board="blackbox"))["t"] - before["blackbox"] - 0.25) < 0.01
    assert abs(j(status(board="grayhill3k"))["t"] - before["grayhill3k"] - 0.5) < 0.01
    assert "pass board=" in status()
    assert "No board 'nope'" in status(board="nope")


# ---------------------------------------------------------------------------- which boards there are


@needs_sim
def test_every_simulator_is_the_one_executable():
    assert {"pdm32_sim", "blackbox_sim"} <= set(simulators())
    for app in simulators():
        assert apps()[app].default_args == ("serve", app.removesuffix("_sim"))
        assert not apps()[app].pickable


@pytest.fixture
def made_up(tmp_path, monkeypatch):
    """made_up(rows): `sim`, as far as `sim list --json` goes, listing those; None: failing."""
    binary = tmp_path / supervisor.SIM_BINARY
    binary.parent.mkdir(parents=True)
    monkeypatch.setenv("REDLINE_BUILD_DIR", str(tmp_path))
    monkeypatch.setattr(supervisor, "_boards_cache", None)

    def write(rows):
        said = "exit 1" if rows is None else f"echo run >> {tmp_path}/runs; cat <<'E'\n{json.dumps(rows)}\nE"
        binary.write_text(f"#!/bin/sh\n{said}\n")
        binary.chmod(0o755)

    return write


ROW = {"board": "toaster", "app": "toaster_sim", "summary": "A toaster", "verbs": ["serve", "run", "study"],
       "options": [{"key": "bread", "help": "The bread", "required": True}], "can": [], "serial": [],
       "signals": [{"name": "crumbs"}], "notes": "Hot."}


def test_a_board_needs_no_edit_here(made_up, tmp_path):
    made_up([ROW])
    assert simulators() == ("toaster_sim",) and apps()["toaster_study"].default_args == ("study", "toaster")
    [row] = j(sim.sim_boards())
    assert row["signals"] == 1 and row["options"][0]["key"] == "bread" and row["notes"] == "Hot."
    assert j(sim.sim_boards("toaster"))["signals"] == [{"name": "crumbs"}]
    assert j(sim.sim_boards("toaster_sim"))["app"] == "toaster_sim"
    assert "Known: toaster" in sim.sim_boards("kettle")
    assert "toaster" in sim.with_board(sim.sim_status)(board="kettle")
    # asked once, until it is rebuilt
    assert (tmp_path / "runs").read_text().count("run") == 1
    made_up([ROW, {**ROW, "board": "kettle", "verbs": ["serve", "run"]}])
    assert simulators() == ("toaster_sim", "kettle_sim") and "kettle_study" not in apps()


def test_a_sim_that_cannot_be_asked(made_up):
    # nothing built: the rest still launches, and the reason is given
    assert "scope" in apps() and simulators() == ()
    assert "Build it first" in sim.sim_boards()
    with pytest.raises(LaunchError, match="Unknown app 'toaster_sim'.*Build it first"):
        supervisor.spec_for("toaster_sim")
    for rows in (None, {"board": "toaster"}, [{"board": "toaster"}], ["toaster"]):
        made_up(rows)
        assert simulators() == () and boards().problem
    # one that was there stays while the binary is being replaced: it may be running
    made_up([ROW])
    assert simulators() == ("toaster_sim",)
    made_up(None)
    assert simulators() == ("toaster_sim",)
