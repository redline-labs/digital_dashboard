"""The re_* tools against a real blackbox_study, through the supervisor as an agent reaches it.

Skipped unless `sim` is built and --blackbox-dump names a unit's flash dump, which is not in the tree. What the firmware's
functions are called is not said here either: the tests find their subjects by asking. The store is a scratch one.
"""

from __future__ import annotations

import json
from pathlib import Path

import pytest

from redline_mcp import re_tools as re
from redline_mcp import server as srv
from redline_mcp import sim_tools as sim
from redline_mcp.supervisor import LaunchError, apps, binary_for, simulators, studies


def _built() -> bool:
    try:
        binary_for("blackbox_study")
    except LaunchError:
        return False
    return True


needs_study = pytest.mark.skipif(not _built(), reason="sim not built")


@pytest.fixture
def study(tmp_path, image):
    srv.supervisor.launch("blackbox_study", extra_args=["--dump", image("--blackbox-dump"),
                                                          "--store", str(tmp_path / "a.db")])
    yield
    srv.supervisor.quit("blackbox_study")


def j(text: str):
    return json.loads(text)


@needs_study
def test_a_study_is_not_a_simulator():
    assert "blackbox_study" in studies()
    assert not set(studies()) & set(simulators())
    assert not apps()["blackbox_study"].pickable


def test_no_study_is_said_plainly():
    srv.supervisor.shutdown()
    assert re.re_status().startswith("LaunchError: No study is running")


@needs_study
def test_name_type_and_undo(study):
    first = j(re.re_worklist(limit=1))["items"][0]["at"]
    before = re.re_function(first)
    assert "\\n" not in before.split("{")[0]  # C, not a JSON string
    done = j(
        re.re_annotate(
            [{"kind": "function", "at": first, "name": "most_used", "comment": "Called a great deal."}], author="test"
        )
    )
    after = re.re_function("most_used", disassembly=True)
    assert "most_used(" in after and "Called a great deal." in after and "RETS" in after
    assert j(re.re_search("great deal"))["found"][0]["name"] == "most_used"
    assert j(re.re_xrefs("most_used"))["count"] > 1
    j(re.re_undo(done["change"], author="test"))
    assert re.re_function(first) == before
    assert len(j(re.re_history(at=first, kind="function"))["changes"]) == 2


@needs_study
def test_a_batch_with_a_mistake_changes_nothing(study):
    at = j(re.re_worklist(limit=1))["items"][0]["at"]
    said = re.re_annotate(
        [{"kind": "function", "at": at, "name": "good"}, {"kind": "type", "at": "bad_t", "definition": "struct {"}],
        author="test",
    )
    assert "bad_t" in said and not said.startswith("{")
    assert j(re.re_status())["change"] == 0
    assert j(re.re_types())["types"] == []


@needs_study
def test_what_the_simulator_saw(study, image, tmp_path):
    srv.supervisor.launch(
        "blackbox_sim",
        extra_args=["--stepped", "--dump", image("--blackbox-dump"),
                    "-c", str(Path(__file__).with_name("blackbox_test.yaml"))],
    )
    path = str(tmp_path / "start.profile")
    try:
        assert j(sim.sim_profile("start"))["recording"]
        sim.sim_run(seconds=1.0)
        assert j(sim.sim_profile("save", path=path))["accesses"] > 100
    finally:
        srv.supervisor.quit("blackbox_sim")
    added = j(re.re_runs("add", name="start", path=path))
    assert added["runs"][0]["name"] == "start"
    assert 20 < added["functions"]["seen"] < added["functions"]["found"]
    never = j(re.re_worklist(what="never_ran"))
    assert never["left"] == added["functions"]["found"] - added["functions"]["seen"]
    assert '"ran_in": []' in re.re_function(never["items"][0]["at"])
    assert len(j(re.re_runs(only_in="start"))["functions"]) == added["functions"]["seen"]
    assert j(re.re_runs("remove", name="start"))["runs"] == []


@needs_study
def test_its_names_are_the_simulators(study, image, tmp_path):
    at = j(re.re_worklist(limit=1))["items"][0]["at"]
    j(re.re_annotate([{"kind": "function", "at": at, "name": "most_used"}], author="test"))
    table = str(tmp_path / "names.json")
    j(srv.app_call(app="blackbox_study", method="symbols", params={"path": table}))
    srv.supervisor.launch(
        "blackbox_sim",
        extra_args=["--stepped", "--dump", image("--blackbox-dump"), "--symbols", table,
                    "-c", str(Path(__file__).with_name("blackbox_test.yaml"))],
    )
    try:
        assert "id" in j(sim.sim_break(function="most_used"))
        stop = j(sim.sim_run(seconds=1.0))
        assert stop["reason"] == "break" and stop["where"].startswith("most_used:")
    finally:
        srv.supervisor.quit("blackbox_sim")


@needs_study
def test_debugging_by_the_c(study, image):
    at = j(re.re_worklist(limit=1))["items"][0]["at"]
    j(re.re_annotate([{"kind": "function", "at": at, "name": "most_used"}], author="test"))
    assert "blackbox_sim is not running" in re.re_debug()
    srv.supervisor.launch(
        "blackbox_sim",
        extra_args=["--stepped", "--dump", image("--blackbox-dump"),
                    "-c", str(Path(__file__).with_name("blackbox_test.yaml"))],
    )
    try:
        assert "not loaded" in sim.sim_step(lines=True)
        assert j(re.re_debug())["functions"] > 20
        where = j(sim.sim_break(function="most_used:1"))["where"]
        stop = j(sim.sim_run(seconds=1.0))
        assert stop["reason"] == "break" and stop["where"] == where and where.startswith("most_used:")
        shown = j(sim.sim_source())
        assert shown["function"] == "most_used" and f"->{shown['line']:4}  " in shown["c"]
        variables = j(sim.sim_locals())["variables"]
        assert any("value" in v for v in variables.values())
        name = next(n for n, v in variables.items() if "value" in v)
        assert j(sim.sim_print([name]))["values"][name] == variables[name]["value"]
        after = j(sim.sim_step(lines=True, over=True))
        assert after["reason"] == "step" and after["where"] != where
    finally:
        srv.supervisor.quit("blackbox_sim")


def debug_by_its_c(board: str, image: list[str], simulator: list[str], store: Path, register: str) -> None:
    """Break at functions of a firmware's C and read their variables, some of which are wider than a register."""
    srv.supervisor.launch(f"{board}_study", extra_args=[*image, "--store", str(store)])
    try:
        assert j(re.re_status())["functions"]["found"] > 50
        assert register in re.re_search(register, in_c=True)  # the chip's own names
        srv.supervisor.launch(
            f"{board}_sim",
            extra_args=["--stepped", *image, *simulator, "-c", str(Path(__file__).with_name(f"{board}_test.yaml"))],
        )
        try:
            assert j(re.re_debug())["functions"] > 50
            words = 0
            for item in j(re.re_worklist(limit=60))["items"]:
                sim.sim_clear()
                j(sim.sim_break(pc="0x" + item["at"]))
                stop = j(sim.sim_run(seconds=0.1))
                if stop["reason"] != "break":
                    continue
                shown = j(sim.sim_source())
                assert f"->{shown['line']:4}  " in shown["c"]
                variables = j(sim.sim_locals())["variables"]
                words += sum(v.get("value", 0) > 0xFF for v in variables.values() if isinstance(v.get("value"), int))
                assert j(sim.sim_step(lines=True, over=True))["reason"] in ("step", "break")
            assert words > 0  # of two registers
        finally:
            srv.supervisor.quit(f"{board}_sim")
    finally:
        srv.supervisor.quit(f"{board}_study")


@needs_study
def test_a_keypad_is_debugged_by_its_c(image, tmp_path):
    """The same on the AVR, whose variables are in registers of a byte."""
    debug_by_its_c("grayhill3k", ["--flash", image("--grayhill3k-flash")], ["--eeprom", image("--grayhill3k-eeprom")],
                   tmp_path / "k.db", "TIMSK0")


@needs_study
def test_a_pdm_is_debugged_by_its_c(image, tmp_path):
    """And on the HC08: big endian, and most variables on the stack."""
    debug_by_its_c("pdm32", ["--firmware", image("--pdm32-firmware")],
                   ["--scenario", "sims/boards/pdm32/scenarios/short_output.json"], tmp_path / "p.db", "T1SC")
