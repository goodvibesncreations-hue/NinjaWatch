# The framework appends -fno-lto to the link after extra_script.py's flags; this
# runs after that and puts link-time optimisation back on. See extra_script.py.
Import("env")
# watch206 builds without LTO on purpose (exceptions + LTO overflow the call8
# range in this toolchain's unwind code); leave the framework's -fno-lto in place.
if env["PIOENV"] != "watch206":
    env["LINKFLAGS"] = [f for f in env["LINKFLAGS"] if f != "-fno-lto"]
    env.Append(LINKFLAGS=["-flto"])