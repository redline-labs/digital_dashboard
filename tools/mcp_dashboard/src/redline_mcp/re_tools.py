"""Typed tools for working out what a simulated board's firmware does: `sim study BOARD`, an app of its own here
(blackbox_study).

It decompiles the firmware with what is known of it applied -- names, types, prototypes, comments -- and keeps what an
agent finds out in a store outside the repository, one file for each firmware (docs/sims/study.md). Nothing runs in it;
the board's simulator (blackbox_sim) is a separate app, and the two go well together.
"""

from __future__ import annotations

import json
import tempfile
from pathlib import Path
from typing import Annotated, Any, Literal

from pydantic import Field
from typing_extensions import TypedDict

from .client import AgentError
from .supervisor import LaunchError, studies

# The server's _call, _fail and the running apps, set by register(), as in sim_tools.
_server: dict[str, Any] = {}

# The first answer after a change waits for every function to be decompiled again: seconds, but a debug build is slow.
TIMEOUT_MS = 180_000

Kind = Literal["function", "data", "type", "local", "comment", "switch"]
At = Annotated[
    str, Field(description="An address in hex, a name, or what the C calls a place without one (func_0x00c00200, uRam0000fd08).")
]
Author = Annotated[str, Field(description="Who says so: your name, or the agent's. It is kept in the history.")]


class Edit(TypedDict, total=False):
    """One thing said about the firmware. Only the fields given are changed; null removes one."""

    kind: Annotated[Kind, Field(description="What it is about. Always needed, with `at`.")]
    at: Annotated[
        str,
        Field(
            description="function, data: address or name. type: the name it defines. comment, switch: the instruction's "
            "address. local: the name it has in the C now, or its `place` from re_function."
        ),
    ]
    function: Annotated[str, Field(description="local, comment, switch: the function it is in.")]
    name: Annotated[str | None, Field(description="function, data, local.")]
    prototype: Annotated[
        str | None,
        Field(description="function: in C, e.g. 'uint16_t filter(uint16_t value, state_t *state)'. Parameters are named here."),
    ]
    type: Annotated[str | None, Field(description="data, local: in C, e.g. 'uint16_t[12]'.")]
    volatile: Annotated[bool | None, Field(description="data: an interrupt or the hardware changes it.")]
    definition: Annotated[
        str | None,
        Field(description="type: one struct, union, enum or typedef in C, 'struct pid_t { uint16_t kp; };'. In any order."),
    ]
    targets: Annotated[str | None, Field(description="switch: where it goes, when the C cannot tell: 'C01050,C01052'.")]
    comment: Annotated[str | None, Field(description="function, data, type.")]
    text: Annotated[str | None, Field(description="comment: what it says.")]
    status: Annotated[Literal["inferred", "confirmed"], Field(description="Default inferred: read out of the code.")]
    evidence: Annotated[str, Field(description="What it is known from. A confirmed one needs it.")]
    replace_confirmed: Annotated[bool, Field(description="Needed to change what is confirmed.")]


def ask(method: str, params: dict[str, Any] | None = None) -> Any:
    running = [app for app in _server["running"]() if app in studies()]
    if not running:
        raise LaunchError(f"No study is running. Call app_launch(app=...) with one of: {', '.join(studies()) or 'none is built'}.")
    if len(running) > 1:
        raise LaunchError(f"{' and '.join(sorted(running))} are running; quit all but one.")
    body = {k: v for k, v in (params or {}).items() if v is not None}
    return _server["call"](running[0], method, body | {"_timeout_ms": TIMEOUT_MS})


def answer(method: str, params: dict[str, Any] | None = None) -> str:
    try:
        return json.dumps(ask(method, params), indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _server["fail"](exc)


def re_status() -> str:
    """How much of the firmware is found, named and confirmed, and where that is kept."""
    return answer("status")


def re_worklist(
    what: Annotated[
        Literal["functions", "data", "problems", "never_ran"],
        Field(
            description="problems: what the decompiler warned of, names of local variables that found no place, and jumps "
            "that were seen to go where the C has none. never_ran: functions that no run (re_runs) has reached."
        ),
    ] = "functions",
    limit: Annotated[int, Field(ge=1, le=1000)] = 40,
) -> str:
    """What is left to find out, the most used first. The place to start."""
    return answer("worklist", {"what": what, "limit": limit})


def re_function(
    at: At, disassembly: Annotated[bool, Field(description="Its instructions as well.")] = False
) -> str:
    """A function as C, with everything known applied; then, as JSON, what is said of it and on what evidence, what it
    calls, who calls it, what data it reads and writes, and its local variables."""
    try:
        f = ask("function", {"at": at, "disassembly": disassembly})
    except (AgentError, LaunchError, OSError) as exc:
        return _server["fail"](exc)
    # Code as text: a JSON string would escape every line's end.
    parts = [f.pop("c").strip(), f.pop("disassembly", "").rstrip(), json.dumps(f, indent=1)]
    return "\n\n".join(p for p in parts if p)


def re_annotate(
    edits: Annotated[list[Edit], Field(min_length=1)],
    author: Author,
    reason: Annotated[str | None, Field(description="Why, for the history.")] = None,
) -> str:
    """Says what something in the firmware is: names, prototypes, types, comments. All of the edits are applied as one
    change, or, if one is wrong (a type that does not parse, data that overlaps), none are and it says why.

    What is read out of the code is `inferred`; say `confirmed`, with evidence, only for what was seen to be so: in the
    simulator, on the device, in a document. A confirmed value is not changed without replace_confirmed. `not_found` in
    the answer names local variables that show nowhere now; they are kept. re_undo takes the change back."""
    return answer("annotate", {"edits": edits, "author": author, "reason": reason})


def re_undo(change: Annotated[int, Field(ge=1, description="Its number, from re_annotate or re_history.")], author: Author) -> str:
    """Puts back what a change replaced, as a change of its own. Refused if something of it was changed again since."""
    return answer("undo", {"change": change, "author": author})


def re_history(
    at: Annotated[str | None, Field(description="Only this thing's: address or name.")] = None,
    kind: Kind | None = None,
    limit: Annotated[int, Field(ge=1, le=1000)] = 20,
) -> str:
    """Who said what about the firmware, when and why, the newest first. With `at`, only what was said of that thing."""
    return answer("history", {"at": at, "kind": kind, "limit": limit})


def re_search(
    query: Annotated[str, Field(min_length=1, description="Part of it; upper and lower case are the same.")],
    in_c: Annotated[bool, Field(description="In the C of every function, line by line, instead.")] = False,
    limit: Annotated[int, Field(ge=1, le=1000)] = 50,
) -> str:
    """Looks in names, types, comments and evidence, or in every function's C (a number, a pattern of code)."""
    return answer("search", {"query": query, "in_c": in_c, "limit": limit})


def re_xrefs(at: At, limit: Annotated[int, Field(ge=1, le=10000)] = 200) -> str:
    """Every call, read, write and use of the address of something, and the instruction that does it. Where there are
    runs (re_runs), `seen` is how often, and what went through a pointer or was copied by the hardware is there too."""
    return answer("xrefs", {"at": at, "limit": limit})


def re_types(name: Annotated[str | None, Field(description="Only this one.")] = None) -> str:
    """The structs, unions, enums and typedefs: definition, size, and what is of each."""
    return answer("types", {"name": name})


def re_runs(
    action: Literal["list", "add", "remove"] = "list",
    name: Annotated[
        str | None, Field(description="add, remove: named for what was done meanwhile, 'cold start', 'target over CAN'.")
    ] = None,
    path: Annotated[str | None, Field(description="add: what sim_profile(action='save') wrote (absolute path).")] = None,
    only_in: Annotated[
        str | None, Field(description="list: the functions that ran in this run and in no other.")
    ] = None,
) -> str:
    """What the firmware was seen to do in the simulator, for the other re_* tools to show beside what its code says.

    Record with sim_profile (start, do something with the box, save), then add it here under a name. After that
    re_function says in which runs a function ran, what of it never did and which branches only ever went one way;
    re_xrefs how often each use was seen, and those through a pointer, which the code cannot show; functions that are
    only called through a pointer are found; re_worklist(what="never_ran") lists what no run has reached.

    One run for each thing done tells more than one of everything: only_in then finds the code behind it."""
    if action == "list":
        return answer("runs", {"only_in": only_in})
    return answer(f"runs.{action}", {"name": name, "path": path})


def re_debug() -> str:
    """Gives the running simulator of the same board the firmware's names and C as they are now, so that it can be
    debugged by them: sim_break(function="control:47"), sim_step(lines=True), sim_source, sim_locals, sim_print. Again
    after re_annotate, for the lines may have moved; breakpoints stay at their instructions."""
    try:
        with tempfile.TemporaryDirectory(prefix="redline-re-") as directory:
            path = str(Path(directory) / "source.json")
            ask("symbols", {"path": path})
            study = next(app for app in _server["running"]() if app in studies())
            simulator = study.removesuffix("_study") + "_sim"
            if simulator not in _server["running"]():
                raise LaunchError(f'{simulator} is not running. Call app_launch(app="{simulator}") first.')
            loaded = _server["call"](simulator, "source.load", {"path": path, "_timeout_ms": TIMEOUT_MS})
            return json.dumps({"functions": loaded["functions"], "loaded_into": simulator}, indent=2)
    except (AgentError, LaunchError, OSError) as exc:
        return _server["fail"](exc)


TOOLS = (re_status, re_worklist, re_function, re_annotate, re_undo, re_history, re_search, re_xrefs, re_types, re_runs, re_debug)


def register(mcp, call, fail, running) -> None:
    """Adds the re_* tools to `mcp`; the arguments are sim_tools.register's."""
    _server["call"] = call
    _server["fail"] = fail
    _server["running"] = running
    for tool in TOOLS:
        mcp.tool()(tool)
