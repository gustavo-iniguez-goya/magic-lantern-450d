# checks dependencies between modules (if a module requires some other module to be loaded)
# and between modules and ML core (prints on what cameras the module will load)

# must be run from modules dir
#
# Python 3 version.

import os, sys


def read_dep(file):
    with open(file, encoding="utf-8", errors="replace") as f:
        return [d.strip() for d in f.readlines() if d.strip()]


def read_sym(file):
    syms = []
    with open(file, encoding="utf-8", errors="replace") as f:
        for line in f:
            parts = line.strip().split()
            if len(parts) >= 2:
                syms.append(parts[1])
    return syms


def try_solve_deps(file, deps):
    try:
        syms = read_sym(file)
    except Exception:
        return []
    return [s for s in syms if s in deps]


module = sys.argv[1]

# MODULE_NAME may be shorter than the source directory (timelapse_video ->
# tl_video).  Resolve the directory that owns this module's build products.
module_dir = module
if not os.path.isdir(module_dir):
    for d in sorted(os.listdir(".")):
        if not os.path.isdir(d):
            continue
        if (os.path.isfile(os.path.join(d, module + ".dep")) or
                os.path.isfile(os.path.join(d, module + ".sym"))):
            module_dir = d
            break

modules = [m for m in os.listdir(".") if os.path.isdir(m)]
modules.sort()

platformdir = "../platform/"

cameras = [
    c for c in os.listdir(platformdir)
    if "." in c and c[0] == c[0].upper() and "MASTER" not in c
    and os.path.isdir(os.path.join(platformdir, c))
]
cameras.sort()

# Symbols provided by any camera core are not module dependencies, even when
# a module also exports them (e.g. doom shadows libc helpers such as
# snprintf).  Keep them in deps so the per-camera check still validates them
# against the core actually being targeted.
core_syms = set()
for c in cameras:
    try:
        core_syms.update(read_sym(os.path.join(platformdir, c, "magiclantern.sym")))
    except Exception:
        pass

# what symbols does this module need?
dep_file = os.path.join(module_dir, module + ".dep")
if not os.path.isfile(dep_file):
    # Accept the single .dep in that directory as a fallback.
    candidates = [f for f in os.listdir(module_dir) if f.endswith(".dep")]
    if len(candidates) == 1:
        dep_file = os.path.join(module_dir, candidates[0])
deps = read_dep(dep_file)

# other modules exporting these symbols?
module_deps = []
for m in modules:
    solved = try_solve_deps(os.path.join(m, m + ".sym"),
                            [d for d in deps if d not in core_syms])
    if solved:
        module_deps.append((m, solved))
        deps = list(set(deps) - set(solved))

if module_deps:
    print("Depends on modules: ")
    for m, d in module_deps:
        print("    %s (%s)" % (m, ", ".join(d)))

# which cameras can fulfill the dependencies for this module?
working_cameras = []
not_working_cameras = []
not_checked_cameras = []

for c in cameras:
    # camera with a single firmware version? just use the camera name, skip the version number
    # one camera with two firmware versions? use full name
    cam_name = c.split(".")[0]
    if cam_name in [c2.split(".")[0] for c2 in cameras if c2 != c]:
        cam_name = c

    cam_sym = os.path.join(platformdir, c, "magiclantern.sym")

    solved = try_solve_deps(cam_sym, deps)

    if solved or not deps:
        unsolved_deps = list(set(deps) - set(solved))
        if unsolved_deps:
            not_working_cameras.append((cam_name, unsolved_deps))
        else:
            working_cameras.append(cam_name)
    elif os.path.isfile(cam_sym):
        if os.path.getsize(cam_sym) == 0:
            not_checked_cameras.append(cam_name + " (empty sym)")
        else:
            print(solved, deps)
            not_checked_cameras.append(cam_name + " (error)")
    else:
        not_checked_cameras.append(cam_name)

if working_cameras:
    print("Will load on:\n   ", ", ".join(working_cameras))

if not_working_cameras:
    print("Will NOT load on: ")
    for c, d in not_working_cameras:
        if len(d) > 4:
            d = d[:3] + ["and %d others" % (len(d) - 3)]
        print("    %s (%s)" % (c, ", ".join(d)))

if not_checked_cameras:
    print("Not checked (compile ML for these cameras first):\n   ", ", ".join(not_checked_cameras))

if not working_cameras:
    # no cameras working? force dep checking again on next "make" and exit with error
    try:
        os.remove(os.path.join(module_dir, module + ".dep"))
    except OSError:
        pass
    sys.exit(1)
