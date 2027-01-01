# The framework appends -fno-lto to the link after extra_script.py's flags; this
# runs after that and puts link-time optimisation back on. See extra_script.py.
Import("env")
# Reticulum boards build without LTO on purpose (exceptions + LTO overflow the
# call8 range in this toolchain's unwind code); leave the framework's -fno-lto in
# place. Keep this set in sync with extra_script.py and the [ret] refs.
_RET_ENVS = ("watch206", "tdeck-plus")
if env["PIOENV"] not in _RET_ENVS:
    env["LINKFLAGS"] = [f for f in env["LINKFLAGS"] if f != "-fno-lto"]
    env.Append(LINKFLAGS=["-flto"])