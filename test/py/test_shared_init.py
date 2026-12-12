#!/usr/bin/env python3
"""Shared init from Python. Checked by test/check_shared_init_trace.py.

S: two holders of one DFTracer in Python, and a child started with the
   "spawn" method that takes its own two references. Each process records
   until its own last finalize.
M: Python and C in one process. Python inits, C (through ctypes) joins, and
   both record. Python finalizes first, and both keep recording until the
   finalize of C."""
import ctypes
import multiprocessing
import os
import sys

import dftracer.dftracer as native

# C keeps the name and category by pointer until the region ends.
C_APP = b"C_APP"
C_NAMES = {name: name.encode() for name in ("c", "c_after")}


def events(name):
    for _ in range(5):
        native.log_event(name, "PY_APP", native.get_time(), 1)


def start_two_holders(run):
    native.initialize(None, None, -1)
    native.initialize(None, None, -1)
    # The checker pairs the traces of one run by this id.
    native.set_app_metadata_int("run", run)


def stop_two_holders(who, after):
    """Records `after` between the two finalize calls."""
    native.finalize()
    if not native.is_active():
        sys.exit(f"{who}: not active after one of two finalize calls")
    events(after)
    before = native.get_time()
    native.finalize()
    if native.is_active():
        sys.exit(f"{who}: still active after its last finalize")
    # A span around the last finalize, as a decorator takes it, is not negative.
    if native.get_time() < before:
        sys.exit(f"{who}: the clock went back at the last finalize")
    # Calls after the last finalize do nothing.
    native.exit_event()
    if native.enter_event() != 0:
        sys.exit(f"{who}: an event call after its last finalize did something")
    native.log_event("late", "PY_APP", 0, 1)


def child(run):
    start_two_holders(run)
    events("child")
    stop_two_holders("child", "child_after")


def spawn_case():
    # Reading the clock before init gives the time and does not start
    # DFTracer.
    if native.get_time() <= 0 or native.is_active():
        sys.exit("a clock read before init failed or started DFTracer")
    run = os.getpid()
    start_two_holders(run)
    events("parent_before")
    spawn = multiprocessing.get_context("spawn")
    proc = spawn.Process(target=child, args=(run,))
    proc.start()
    proc.join()
    if proc.exitcode != 0:
        sys.exit(f"spawned child failed with exit code {proc.exitcode}")
    stop_two_holders("parent", "parent_after")


def loaded_core():
    """The C API of the libdftracer_core that the Python module loaded: a
    symbol lookup on the module's handle also searches its dependencies."""
    core = ctypes.CDLL(native.__file__)
    core.initialize_region.restype = ctypes.c_void_p
    core.initialize_region.argtypes = [
        ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
    core.finalize_region.argtypes = [ctypes.c_void_p]
    return core


def c_regions(core, name):
    for _ in range(5):
        core.finalize_region(core.initialize_region(C_NAMES[name], C_APP, 0))


def expect_active(core, want, where):
    if native.is_active() != want or core.dftracer_is_active() != want:
        sys.exit(f"{where}: Python is_active() {native.is_active()}, "
                 f"C dftracer_is_active() {core.dftracer_is_active()}, "
                 f"expected {want}")


def mixed_case():
    core = loaded_core()
    expect_active(core, 0, "before init")
    native.initialize(None, None, -1)
    expect_active(core, 1, "after the Python init")
    # The checker finds the one trace of this run by this id.
    native.set_app_metadata_int("run", os.getpid())
    core.initialize_no_bind(None, None, None)
    events("py")
    c_regions(core, "c")
    native.finalize()
    expect_active(core, 1, "after the Python finalize")
    events("py_after")
    c_regions(core, "c_after")
    core.finalize()
    expect_active(core, 0, "after the C finalize")


if __name__ == "__main__":
    case = sys.argv[1] if len(sys.argv) > 1 else "S"
    if case == "S":
        spawn_case()
    elif case == "M":
        mixed_case()
    else:
        sys.exit(f"usage: {sys.argv[0]} S|M")
