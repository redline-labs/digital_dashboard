"""The sim_* tools against a real pdm32_sim, through the supervisor as an agent reaches it.

Skipped unless the simulator is built and the PDM firmware image is present: the
image is MoTeC's and not in the tree. Run with
`uv run --with pytest pytest tests` from tools/mcp_dashboard.
"""

from __future__ import annotations

import json
import os
from pathlib import Path

import pytest

from redline_mcp import server as srv
from redline_mcp import sim_tools as sim
from redline_mcp.supervisor import APPS, SIMULATORS, LaunchError, binary_for

FIRMWARE = os.environ.get("PDM_FIRMWARE_HEX") or os.path.expanduser("~/src/motec/MoTeC/PDM Manager/1.9/pdm.hex")


def _built() -> bool:
    try:
        binary_for("pdm32_sim")
    except LaunchError:
        return False
    return True


needs_sim = pytest.mark.skipif(
    not _built() or not Path(FIRMWARE).exists(), reason="pdm32_sim not built, or no firmware image"
)


@pytest.fixture
def stepped():
    srv.supervisor.launch(
        "pdm32_sim",
        extra_args=[
            "--stepped",
            "--firmware", FIRMWARE,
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

M150_IMAGE = os.environ.get("M150_IMAGE", "")
M150_SYMBOLS = os.environ.get("M150_SYMBOLS", "")


def _m150_built() -> bool:
    try:
        binary_for("m150_sim")
    except LaunchError:
        return False
    return True


needs_m150 = pytest.mark.skipif(
    not _m150_built() or not M150_IMAGE or not Path(M150_IMAGE).exists() or not M150_SYMBOLS,
    reason="m150_sim not built, or no M150_IMAGE / M150_SYMBOLS",
)


@pytest.fixture
def m150_stepped():
    srv.supervisor.launch(
        "m150_sim",
        extra_args=[
            "--stepped",
            "--image", M150_IMAGE,
            "--symbols", M150_SYMBOLS,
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

BD992_TIMG = os.environ.get("BD992_TIMG", "")


def _bd992_built() -> bool:
    try:
        binary_for("bd992_sim")
    except LaunchError:
        return False
    return True


needs_bd992 = pytest.mark.skipif(
    not _bd992_built() or not BD992_TIMG or not Path(BD992_TIMG).exists(),
    reason="bd992_sim not built, or no BD992_TIMG",
)


@pytest.fixture
def bd992_stepped():
    srv.supervisor.launch(
        "bd992_sim",
        extra_args=["--stepped", "--timg", BD992_TIMG, "-c", str(Path(__file__).with_name("bd992_test.yaml"))],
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

GRAYHILL3K_FLASH = os.environ.get("GRAYHILL3K_FLASH", "")
GRAYHILL3K_EEPROM = os.environ.get("GRAYHILL3K_EEPROM", "")


def _grayhill3k_built() -> bool:
    try:
        binary_for("grayhill3k_sim")
    except LaunchError:
        return False
    return True


needs_grayhill3k = pytest.mark.skipif(
    not _grayhill3k_built()
    or not GRAYHILL3K_FLASH
    or not Path(GRAYHILL3K_FLASH).exists()
    or not GRAYHILL3K_EEPROM
    or not Path(GRAYHILL3K_EEPROM).exists(),
    reason="grayhill3k_sim not built, or no GRAYHILL3K_FLASH / GRAYHILL3K_EEPROM",
)


@pytest.fixture
def grayhill3k_stepped():
    srv.supervisor.launch(
        "grayhill3k_sim",
        extra_args=[
            "--stepped",
            "--flash", GRAYHILL3K_FLASH,
            "--eeprom", GRAYHILL3K_EEPROM,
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

BLACKBOX_DUMP = os.environ.get("BLACKBOX_DUMP", "")


def _blackbox_built() -> bool:
    try:
        binary_for("blackbox_sim")
    except LaunchError:
        return False
    return True


needs_blackbox = pytest.mark.skipif(
    not _blackbox_built() or not BLACKBOX_DUMP or not Path(BLACKBOX_DUMP).is_dir(),
    reason="blackbox_sim not built, or no BLACKBOX_DUMP",
)


@pytest.fixture
def blackbox_stepped():
    srv.supervisor.launch(
        "blackbox_sim",
        extra_args=["--stepped", "--dump", BLACKBOX_DUMP, "-c", str(Path(__file__).with_name("blackbox_test.yaml"))],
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


def test_every_simulator_is_the_one_executable():
    assert {"pdm32_sim", "blackbox_sim"} <= set(SIMULATORS)
    for app in SIMULATORS:
        assert APPS[app].default_args == ("serve", app.removesuffix("_sim"))
