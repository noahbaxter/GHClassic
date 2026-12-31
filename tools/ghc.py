#!/usr/bin/env python3
"""Build GH Classic from a disc, play it, and run scenarios, on macOS, Linux and Windows.

    tools/ghc.py play [--no-build] [--isolated] [disc] [GHClassic options, e.g. --res native]
    tools/ghc.py build [disc] [--skip-recomp] [--lto]
    tools/ghc.py bind [--isolated] [keyboard | <n>]   set up a controller; with no device, list them
    tools/ghc.py arm [out] [--scenario <file>] [--speed <x>] [--secs 30] [--disc <image>] [--shot-every 60]
                     [--res 1080p] [--set <name>=<value> ...] [--series <name>]
    tools/ghc.py record <scenario> [--res 1080p] [--secs 900] [--set <name>=<value> ...]
                        [--series <name>]
    tools/ghc.py scenarios [-j 4] [--speed 2] [--review] [--discs gh2,gh1] [--releases] [name ...]
    tools/ghc.py release [--skip-build] [disc]  this platform's player package, into build/release
    tools/ghc.py ci                          what builds without a disc, into build/ci
    tools/ghc.py procedural [name ...]       draw tools/procedural's pictures again
    tools/ghc.py review [backlog <folder> ... | archive <folder> ... | archive --landed]  what review/ holds; park or put it away
    tools/ghc.py sandbox [--4x3] [--no-build]  the hub's guitarist, playing what sandbox.dta says, live

play builds everything from the disc on its first run, then brings the C++
build up to date before each launch (not the recompile) unless --no-build.
play and bind keep saves, settings and bindings where an installed stable
build does, whichever tree or track this is; --isolated keeps them in this
tree's build/data instead, apart from everything.
The disc defaults to the GH2 image in game/, which is only ever read;
everything made lands in build/, which is safe to delete. build and release
also take the disc's boot executable alone (SLUS_214.47), which is all the
recompile reads. Europe's disc plays too when the build finds its executable,
SLES_544.42 beside that one or a Europe image in game/, to patch from.

From the system: Python (.python-version's or newer), git, and a C++ compiler (Xcode's on macOS, gcc
or clang on Linux, nothing on Windows, where llvm-mingw is fetched into
build/). CMake, Ninja and Pillow come from build/venv, made from
requirements.txt; CMake fetches the game's libraries at pinned versions, once
for every checkout, into the user's cache (~/Library/Caches/GHClassic on
macOS, ~/.cache on Linux, %LOCALAPPDATA% on Windows).

build --linux and --windows, on macOS, make the game for those systems
(x86_64) into build/linux and build/windows, to copy to one and run; --all
makes macOS's too. Both with llvm-mingw's macOS clang and lld, fetched into
build/toolchain: Windows's with the headers and libraries it carries, as the
Windows build's own; Linux's against Ubuntu 22.04's, the release baseline,
unpacked beside it (tools/sysroot.py) and found by the system's pkg-config,
with Wayland's scanner built for this system for SDL.

arm runs the game once, hidden and muted, with --fast-boot --seed 1, no
save and default settings: a first boot. out (default
runs/<date>_<time>_<scenario's name>, so runs sort oldest first and none
overwrites another) gets run.log, frames/ (frame_0012.30s.png, seconds
since launch), shots/ from the scenario's (shot name) steps, and on macOS
stack.txt, a 3 s sample taken if it is still alive at --secs. The shots, on
one sheet (shots.png) and each full size, go to the main checkout's
review/<branch>/<date>_<time>_<name>/, the run's own set, where everything to
look at goes and nothing is loose. scenarios runs the files in scenarios/
through arm side by side, the sheets staying in each run as shots.png unless
--review: a run passes when it reaches its last step and quits with no FAIL
or STALL in its log, and a pass's frames/ are deleted. Both clear runs/ of
runs older than three days.

record runs a scenario as arm does and makes it videos, picture and sound,
in the run's set, review/<branch>/<date>_<time>_<scenario's name>/, beside
its shots: the game pipes each frame to ffmpeg as it draws and writes its
mixed sound beside it, both on the game's clock, so it can run faster than
real time. Without (record) steps the whole run is one video,
<scenario's name>.mp4; with them, each (record on name) to (record off) is
its own, <name>.mp4. A run stopped at --secs keeps what it drew. Once every
clip is in review/, the run keeps only its run.log. With
--series <name>, arm and record add to one set, review/<branch>/<date>_<name>/,
made the first time and found again after, each take's files named by its
time, so the takes of something being worked on sit side by side.

release packages a build for players, who bring their own disc: a zip of
the game beside PUT_DISC_HERE on Windows and Linux, a disk image on macOS.
It only writes build/release, named for the tag it is built at (v0.5);
.github/workflows/release.yml runs it on each platform when a tag is pushed.

procedural runs each script in tools/procedural, which draw pictures by rule:
from nothing (a zebra rug's stripes and pile, a word in a traced font), into
assets/ where the build embeds them, or by transforming art off the discs in
game/, into build/procedural, never kept in the repo.

review/ has a folder per branch, named for it with / as - (feature-dancer),
holding what that branch's trees made; a detached tree's is
detached-<commit>. review lists them with each branch's last commit and how
it stands: checked out in a tree, landed in dev, or gone. Only branches
being worked on keep theirs at the top: backlog parks a folder in
review/_backlog/ as it is, and a branch's next record or shot brings it back
out. archive moves folders into review/_archive/, each video made small (540
lines, crf 30) and every still kept; --landed archives every folder, parked
or not, whose branch landed or is gone.
"""
import argparse
import hashlib
import io
import os
import re
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
import zipfile
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

from releases import content, discs_arg, find_disc, find_europe, main_checkout, releases

ROOT = Path(__file__).resolve().parent.parent
# The Python GH Classic is built and tested on, the oldest it supports: CI
# runs it, the README states it, and every pin in requirements.txt must
# install on it (ensure_venv).
PYTHON = (ROOT / ".python-version").read_text().strip()
if sys.version_info < tuple(int(n) for n in PYTHON.split(".")):
    sys.exit(f"GH Classic needs Python {PYTHON} or newer, not {sys.version.split()[0]}")
BUILD = ROOT / "build"
VENV = BUILD / "venv"
TOOLS = BUILD / "tools"
RECOMP = BUILD / "recomp"
GAME = BUILD / "game"
ELF = RECOMP / "gh2.elf"
MACOS = sys.platform == "darwin"
WINDOWS = sys.platform == "win32"
EXE = ".exe" if WINDOWS else ""
VENV_BIN = VENV / ("Scripts" if WINDOWS else "bin")
VENV_PYTHON = VENV_BIN / f"python{EXE}"
# The wheels each platform CI builds on can take: Linux's in Ubuntu 22.04's
# glibc 2.35, macOS's on Apple silicon.
PLATFORM_TAGS = {
    "linux": [f"manylinux_2_{n}_x86_64" for n in range(17, 36)] + ["manylinux2014_x86_64"],
    "windows": ["win_amd64"],
    "macos": [f"macosx_{n}_0_{arch}" for n in range(11, 16) for arch in ("arm64", "universal2")],
}

# Every checkout's CMake fetches its libraries into the user's cache, once for
# all of them (cmake/dep_cache.cmake). Outside build/, so deleting one tree's
# build/ leaves the others' sources alone.
if MACOS:
    DEPS = Path.home() / "Library" / "Caches" / "GHClassic" / "deps"
elif WINDOWS:
    DEPS = Path(os.environ.get("LOCALAPPDATA", Path.home())) / "GHClassic" / "deps"
else:
    DEPS = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache")) / "GHClassic" / "deps"
DEP_CACHE = [f"-DCMAKE_PROJECT_TOP_LEVEL_INCLUDES={(ROOT / 'cmake' / 'dep_cache.cmake').as_posix()}",
             f"-DGHC_DEP_CACHE={DEPS.as_posix()}"]

LLVM_MINGW = "llvm-mingw-20260922-ucrt-x86_64"
LLVM_MINGW_URL = f"https://github.com/mstorsjo/llvm-mingw/releases/download/20260922/{LLVM_MINGW}.zip"
LLVM_MINGW_SHA256 = "e3ad77d117a4bea19a7a3b333341824d79a5a371004a10e25b8504e7b3047666"
# The same release's macOS build, whose clang and lld make the Linux and
# Windows builds here (build --linux, --windows): Windows's with the headers
# and libraries it carries, Linux's against Ubuntu 22.04's (tools/sysroot.py).
LLVM_MINGW_MAC = "llvm-mingw-20260922-ucrt-macos-universal"
LLVM_MINGW_MAC_URL = f"https://github.com/mstorsjo/llvm-mingw/releases/download/20260922/{LLVM_MINGW_MAC}.tar.xz"
LLVM_MINGW_MAC_SHA256 = "52e5f5a7b131021d0c39a37a38fa380a1da7885cd04bd61afd0cd4ecfb8bc1f3"
SYSROOT = BUILD / "toolchain" / "ubuntu-22.04-x86_64"
# Each system built here, by name: its tree and the game in it.
CROSS = {"linux": (BUILD / "linux", "GHClassic"), "windows": (BUILD / "windows", "GHClassic.exe")}
# Ubuntu 22.04's Wayland, whose scanner SDL runs as it builds to write its
# Wayland code: built for this system from the release's source.
WAYLAND = "wayland-1.20.0"
WAYLAND_URL = f"https://wayland.freedesktop.org/releases/{WAYLAND}.tar.xz"
WAYLAND_SHA256 = "b8a034154c7059772e0fdbd27dbfcda6c732df29cae56a82274f6ec5d7cd8725"


def game_binary():
    if MACOS:
        return GAME / "GHClassic.app" / "Contents" / "MacOS" / "GHClassic"
    return GAME / f"GHClassic{EXE}"


def pinned_python():
    """The Python .python-version names where it is installed, else this one:
    a newer Python can lack wheels for the pins and fall back to building
    them from source."""
    if sys.version_info[:2] == tuple(int(n) for n in PYTHON.split(".")):
        return [sys.executable]
    if WINDOWS and shutil.which("py") and not subprocess.run(["py", f"-{PYTHON}", "-c", ""]).returncode:
        return ["py", f"-{PYTHON}"]
    found = shutil.which(f"python{PYTHON}")
    return [found] if found else [sys.executable]


def ensure_venv():
    """build/venv with requirements.txt installed, redone when the file changes."""
    wanted = (ROOT / "requirements.txt").read_text()
    stamp = VENV / "requirements.txt"
    if VENV_PYTHON.exists() and stamp.exists() and stamp.read_text() == wanted:
        return
    if f"Python {PYTHON}+" not in (ROOT / "README.md").read_text():
        sys.exit(f"README.md must say Python {PYTHON}+, as .python-version does")
    print("setting up build/venv", file=sys.stderr)
    subprocess.run([*pinned_python(), "-m", "venv", "--clear", VENV], check=True)
    pip = [VENV_PYTHON, "-m", "pip", "install", "--quiet", "--disable-pip-version-check"]
    # The check below needs pip's --dry-run (22.2); a venv takes the pip its
    # Python bundles, older on Ubuntu 22.04's 3.11.
    subprocess.run([*pip, "--upgrade", "pip"], check=True)
    # Each pin as a wheel for the oldest Python on each platform, before
    # anything is installed: a pin only newer ones have stops here, not on CI.
    with tempfile.TemporaryDirectory() as target:
        for name, tags in PLATFORM_TAGS.items():
            check = [*pip, "--dry-run", "--ignore-installed", "--target", target, "--python-version", PYTHON,
                     "--only-binary=:all:", *(f"--platform={tag}" for tag in tags), "-r", ROOT / "requirements.txt"]
            if subprocess.run(check).returncode:
                sys.exit(f"requirements.txt does not install on Python {PYTHON} for {name}")
    subprocess.run([*pip, "-r", ROOT / "requirements.txt"], check=True)
    stamp.write_text(wanted)


def ensure_llvm_mingw(name=LLVM_MINGW, url=LLVM_MINGW_URL, sha256=LLVM_MINGW_SHA256):
    """llvm-mingw, unpacked into build/toolchain the first time."""
    home = BUILD / "toolchain" / name
    if (home / "bin" / f"clang{EXE}").exists():
        return home
    archive = BUILD / "toolchain" / url.rsplit("/", 1)[1]
    archive.parent.mkdir(parents=True, exist_ok=True)
    print(f"downloading {name}", file=sys.stderr)
    urllib.request.urlretrieve(url, archive)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    if digest != sha256:
        archive.unlink()
        sys.exit(f"{archive.name}: sha256 {digest}, expected {sha256}")
    if archive.suffix == ".zip":
        with zipfile.ZipFile(archive) as zf:
            zf.extractall(archive.parent)
    else:
        with tarfile.open(archive) as tf:
            tf.extractall(archive.parent, filter="tar")
    archive.unlink()
    return home


def ensure_wayland_scanner():
    """wayland-scanner for this system, built into build/toolchain the first
    time from Wayland's scanner.c and wayland-util.c, with expat."""
    home = BUILD / "toolchain" / WAYLAND
    scanner = home / "wayland-scanner"
    if scanner.exists():
        return home
    home.mkdir(parents=True, exist_ok=True)
    print(f"building {WAYLAND}'s wayland-scanner", file=sys.stderr)
    with urllib.request.urlopen(WAYLAND_URL, timeout=60) as response:
        archive = response.read()
    if hashlib.sha256(archive).hexdigest() != WAYLAND_SHA256:
        sys.exit(f"{WAYLAND}.tar.xz: sha256 does not match")
    major, minor, micro = WAYLAND.split("-")[1].split(".")
    with tarfile.open(fileobj=io.BytesIO(archive)) as tf:
        for name in ("scanner.c", "wayland-util.c", "wayland-util.h", "wayland-private.h", "wayland-version.h.in"):
            (home / name).write_bytes(tf.extractfile(f"{WAYLAND}/src/{name}").read())
    version = (home / "wayland-version.h.in").read_text()
    for key, value in (("MAJOR", major), ("MINOR", minor), ("MICRO", micro)):
        version = version.replace(f"@WAYLAND_VERSION_{key}@", value)
    (home / "wayland-version.h").write_text(version.replace("@WAYLAND_VERSION@", f"{major}.{minor}.{micro}"))
    subprocess.run(["cc", "-O2", "-DHAVE_STRNDUP=1", f"-I{home}", home / "scanner.c", home / "wayland-util.c",
                    "-lexpat", "-o", scanner], check=True)
    return home


def cross_env(env, system):
    """The environment a build for another system made here adds: its
    compiler (cmake/<system>-cross.cmake), and for Linux Ubuntu 22.04's
    libraries, found by this system's pkg-config."""
    env = dict(env)
    env["GHC_CROSS_BIN"] = str(ensure_llvm_mingw(LLVM_MINGW_MAC, LLVM_MINGW_MAC_URL, LLVM_MINGW_MAC_SHA256) / "bin")
    if system != "linux":
        return env
    if not shutil.which("pkg-config", path=env["PATH"]):
        sys.exit("build --linux needs pkg-config on PATH, to find SDL's libraries in the sysroot")
    import sysroot  # its zstd is the venv's
    sysroot.build(SYSROOT)
    env["PATH"] = os.pathsep.join([str(ensure_wayland_scanner()), env["PATH"]])
    env["GHC_SYSROOT"] = str(SYSROOT)
    env["PKG_CONFIG_SYSROOT_DIR"] = str(SYSROOT)
    env["PKG_CONFIG_LIBDIR"] = os.pathsep.join(
        str(SYSROOT / d / "pkgconfig") for d in ("usr/lib/x86_64-linux-gnu", "usr/share", "usr/lib"))
    return env


def tool_env():
    """The environment every build step runs in: the venv's CMake and Ninja
    first on PATH, Ninja as CMake's generator, and on Windows llvm-mingw as
    the compiler. disc.py's own libchdr build inherits it too."""
    # A new worktree has lib/'s submodules empty, and every step needs them.
    if (ROOT / ".git").exists() and not all((ROOT / "lib" / m / "CMakeLists.txt").exists()
                                            for m in ("PS2Recomp", "libchdr")):
        print("fetching lib/'s submodules", file=sys.stderr)
        subprocess.run(["git", "submodule", "update", "--init", "--recursive"], cwd=ROOT, check=True)
    env = dict(os.environ)
    path = [str(VENV_BIN)]
    if WINDOWS:
        mingw = ensure_llvm_mingw()
        path.append(str(mingw / "bin"))
        env["CC"] = "x86_64-w64-mingw32-clang"
        env["CXX"] = "x86_64-w64-mingw32-clang++"
    env["PATH"] = os.pathsep.join(path + [env.get("PATH", "")])
    env["CMAKE_GENERATOR"] = "Ninja"
    return env


def run(cmd, env, log=None, quiet=False):
    """cmd, stopping the driver if it fails. With log, its output goes there
    and the tail is shown on failure; quiet hides stdout only."""
    cmd = [str(c) for c in cmd]
    # Windows looks a bare name up on this process's PATH, not env's.
    cmd[0] = shutil.which(cmd[0], path=env["PATH"]) or cmd[0]
    if log:
        with open(log, "w") as out:
            result = subprocess.run(cmd, env=env, stdout=out, stderr=subprocess.STDOUT)
        if result.returncode:
            sys.stderr.writelines(Path(log).read_text(errors="replace").splitlines(True)[-20:])
    else:
        result = subprocess.run(cmd, env=env, stdout=subprocess.DEVNULL if quiet else None)
    if result.returncode:
        sys.exit(f"failed ({result.returncode}): {' '.join(cmd)}")


LOGS = BUILD / "logs"
TTY = sys.stderr.isatty()


def colour(code, text):
    return f"\033[{code}m{text}\033[0m" if TTY else text


def theirs(warning):
    """Whether a warning is third-party code's (a fetched dependency's,
    libchdr's, or a sysroot's headers), which we report but do not fix here."""
    return "_deps/" in warning or f"{DEPS.as_posix()}/" in warning.replace("\\", "/") or "/lib/libchdr/" in warning \
        or f"{SYSROOT.as_posix()}/" in warning


def build_step(title, cmd, env, log):
    """One build step, its whole output into build/logs/<log>. On a terminal
    one line counts it along by Ninja's [n/m]. Done, it says how long it took
    and lists any warning in our own code, which should be fixed, beside a
    count of third-party code's; failed, it shows the log's end and stops."""
    cmd = [str(c) for c in cmd]
    # Windows looks a bare name up on this process's PATH, not env's.
    cmd[0] = shutil.which(cmd[0], path=env["PATH"]) or cmd[0]
    LOGS.mkdir(parents=True, exist_ok=True)
    path = LOGS / log
    started = time.time()
    warnings, steps, idle = {}, None, False
    if TTY:
        sys.stderr.write(f"  {title}\033[K")
        sys.stderr.flush()
    with open(path, "w") as out:
        proc = subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                errors="replace")
        for line in proc.stdout:
            out.write(line)
            # A header's warning comes once for each file including it.
            if "warning:" in line or line.startswith("CMake Warning"):
                warnings.setdefault(line.strip(), None)
            idle = idle or line.startswith("ninja: no work to do")
            if step := re.match(r"\[(\d+)/(\d+)\]", line):
                steps = step[2]
                if TTY:
                    sys.stderr.write(f"\r  {title}  {step[1]}/{step[2]}\033[K")
                    sys.stderr.flush()
    code = proc.wait()
    if TTY:
        sys.stderr.write("\r\033[K")
    if code:
        sys.stderr.writelines(path.read_text(errors="replace").splitlines(True)[-30:])
        sys.exit(colour(31, f"{title} failed ({code}); the whole log is {path}"))
    if idle and not warnings:
        return path
    ours = [w for w in warnings if not theirs(w)]
    note = f"{round(time.time() - started)}s" + (f", {steps} step{'s' * (steps != '1')}" if steps else "")
    if ours:
        note += ", " + colour(33, f"{len(ours)} warning{'s' * (len(ours) != 1)} in our code")
    if len(warnings) > len(ours):
        note += f", {len(warnings) - len(ours)} in third-party code"
    print(f"  {title}  {note}" + (f"  ({path.relative_to(ROOT)})" if warnings else ""), file=sys.stderr)
    for warning in ours[:8]:
        print("    " + colour(33, warning), file=sys.stderr)
    return path


def built():
    return ELF.exists() and game_binary().exists()


def build_tools(env, jobs):
    """The analyzer and recompiler, a top-level build of lib/PS2Recomp."""
    configure = ["cmake", "-S", ROOT / "lib" / "PS2Recomp", "-B", TOOLS, "-DCMAKE_BUILD_TYPE=Release",
                 "-DPS2X_BUILD_RUNTIME=OFF", "-DPS2X_BUILD_TEST=OFF", "-DPS2X_BUILD_STUDIO=OFF", *DEP_CACHE]
    build_step("configuring recompiler", configure, env, "tools-configure.log")
    targets = ["--target", "ps2_analyzer", "ps2_recomp", "-j", jobs]
    build_step("building recompiler", ["cmake", "--build", TOOLS, *targets], env, "tools.log")


def tree_version():
    """The tag this tree is, or how git describes it from the last one."""
    return subprocess.run(["git", "describe", "--tags", "--always", "--dirty"], cwd=ROOT, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, text=True).stdout.strip() or "unknown"


def experimental(tag):
    """A tag with -exp (v0.6-exp.1) is the experimental track's: every game in
    one, named and installed apart from the stable one."""
    return "-exp" in tag


def configure_game(tree, env, lto=False, dev_tools=True, extra=()):
    """CMake's configure of the game into tree, on the generated code."""
    tag = tree_version()
    configure = ["cmake", "-S", ROOT, "-B", tree, "-DCMAKE_BUILD_TYPE=Release",
                 f"-DGHC_GENERATED_DIR={RECOMP / 'output'}", f"-DGHC_ENABLE_LTO={'ON' if lto else 'OFF'}",
                 f"-DGHC_DEV_TOOLS={'ON' if dev_tools else 'OFF'}", f"-DGHC_VERSION={tag}", f"-DGHC_EXPERIMENTAL={'ON' if experimental(tag) else 'OFF'}",
                 f"-DPython3_EXECUTABLE={sys.executable}", *DEP_CACHE, *extra]
    build_step("configuring game", configure, env, "game-configure.log")


def build_cross(system, env, jobs, dev_tools=True):
    """The game for another system (CROSS), made here, into its tree: the
    shaders by this system's glslang, from the native tree, built there
    first if need be."""
    glslang = GAME / "_deps" / "glslang-build" / "StandAlone" / f"glslang{EXE}"
    if not glslang.exists():
        if not (GAME / "CMakeCache.txt").exists():
            configure_game(GAME, env, dev_tools=dev_tools)
        build_step("building glslang", ["cmake", "--build", GAME, "--target", "glslang-standalone", "-j", jobs],
                   env, "glslang.log")
    env, tree = cross_env(env, system), CROSS[system][0]
    configure_game(tree, env, dev_tools=dev_tools,
                   extra=[f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake' / f'{system}-cross.cmake'}",
                          f"-DGHC_HOST_GLSLANG={glslang}"])
    build_step(f"building game for {system.capitalize()}",
               ["cmake", "--build", tree, "--target", "GHClassic", "-j", jobs], env, f"{system}.log")


def build(disc=None, recomp=True, lto=False, dev_tools=True, native=True, cross=()):
    env = tool_env()
    jobs = str(os.cpu_count() or 4)
    if recomp:
        disc = disc or find_disc(env)
        shutil.rmtree(RECOMP, ignore_errors=True)
        RECOMP.mkdir(parents=True)
        tools = ROOT / "tools"
        build_step("reading disc's executable",
                   [sys.executable, tools / "disc.py", "boot-elf", disc, RECOMP / "retail.elf"], env, "disc.log")
        build_step("naming its functions",
                   [sys.executable, tools / "symbolize.py", RECOMP / "retail.elf",
                    ROOT / "config" / "gh2-retail.symbols", ELF], env, "symbolize.log")
        # Europe's disc plays when the build has its executable too, to patch from.
        if europe := find_europe(disc, env):
            build_step("patching Europe's executable",
                       [VENV_PYTHON, tools / "disc.py", "patch", RECOMP / "retail.elf", europe,
                        RECOMP / "europe.patch"], env, "patch.log")
        else:
            print("  no Europe executable (SLES_544.42 beside the USA one, or its disc in game/); "
                  "the build plays the USA disc only", file=sys.stderr)

        build_tools(env, jobs)

        # The analyzer writes the recompiler config, and points the generated
        # code at output/ beside it.
        toml = RECOMP / "gh2.toml"
        build_step("analysing", [TOOLS / "ps2xAnalyzer" / f"ps2_analyzer{EXE}", ELF, toml], env, "analyzer.log")

        # The denylist goes into [general], the first table in the analyzer's output.
        deny = [line for line in (ROOT / "config" / "stub-denylist.txt").read_text().splitlines()
                if line and not line.startswith("#")]
        lines = toml.read_text().splitlines(True)
        if "[general]\n" not in lines:
            sys.exit("no [general] table in gh2.toml; the stub denylist was not applied")
        at = lines.index("[general]\n") + 1
        lines.insert(at, "stub_denylist = [" + ",".join(f'"{name}"' for name in deny) + "]\n")
        toml.write_text("".join(lines))

        build_step("recompiling", [TOOLS / "ps2xRecomp" / f"ps2_recomp{EXE}", toml], env, "recomp.log")
        print(f"  generated {len(list((RECOMP / 'output').glob('*.cpp')))} files", file=sys.stderr)

    # Configured after recompiling, so the glob in CMakeLists.txt sees the output.
    if native:
        configure_game(GAME, env, lto, dev_tools)
        build_step("building game", ["cmake", "--build", GAME, "--target", "GHClassic", "-j", jobs], env, "game.log")
    for system in cross:
        build_cross(system, env, jobs, dev_tools)


def cmd_build(argv):
    parser = argparse.ArgumentParser(prog="ghc.py build")
    parser.add_argument("disc", nargs="?")
    parser.add_argument("--skip-recomp", action="store_true", help="rebuild from the existing generated code")
    parser.add_argument("--lto", action="store_true",
                        help="link-time optimisation, as releases have; a minute and a half on every link")
    parser.add_argument("--linux", action="store_true", help="on macOS, the game for Linux x86_64 instead, into build/linux")
    parser.add_argument("--windows", action="store_true",
                        help="on macOS, the game for Windows x86_64 instead, into build/windows")
    parser.add_argument("--all", action="store_true", help="on macOS, the game for macOS, Linux and Windows")
    args = parser.parse_args(argv)
    cross = [s for s in CROSS if args.all or getattr(args, s)]
    if cross and not MACOS:
        sys.exit("builds for other systems are made on macOS")
    if cross and args.lto:
        sys.exit("--lto is for this system's build alone; releases build each system on its own")
    native = args.all or not cross
    build(args.disc, recomp=not args.skip_recomp, lto=args.lto, native=native, cross=cross)
    for system in cross:
        print(f"built: {CROSS[system][0] / CROSS[system][1]}")
    if native:
        print("run: scripts/play.sh" + (f' "{args.disc}"' if args.disc else ""))


def stable_data():
    """Where an installed stable build keeps saves and settings: SDL's pref
    path for org "" and app GHClassic on each platform."""
    if MACOS:
        return Path.home() / "Library" / "Application Support" / "GHClassic"
    if WINDOWS:
        return Path(os.environ.get("APPDATA", Path.home())) / "GHClassic"
    return Path(os.environ.get("XDG_DATA_HOME", Path.home() / ".local" / "share")) / "GHClassic"


def show_launch(disc, args):
    """What a run from here plays from, said before the window opens: the
    build, the game disc and any content discs, mods, and where saves go,
    all read from the arguments the game is given."""
    branch = subprocess.run(["git", "rev-parse", "--abbrev-ref", "HEAD"], cwd=ROOT, stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, text=True).stdout.strip()
    tag = tree_version()
    track = "experimental" if experimental(tag) else "stable"
    home = str(Path.home())
    print(colour(1, f"GH Classic {tag}") + f"  {track}" + (f", {branch}" if branch else ""), file=sys.stderr)
    rows = [("disc", Path(disc).name)]
    flags = dict(zip(args[::2], args[1::2]))
    rows += [("content", Path(path).name) for flag, path in zip(args, args[1:]) if flag == "--content"]
    rows.append(("mods", flags.get("--mods", "none").replace(home, "~")))
    data = flags.get("--data", "")
    rows.append(("saves", (str(stable_data()) + "  (shared)" if data == "stable" else data).replace(home, "~")))
    for label, value in rows:
        print(f"  {colour(2, f'{label:<8}')}{value}", file=sys.stderr)


def data_dir(isolated):
    """GHClassic's --data for a run from here: the stable track's own
    directory, which holds the player's saves, settings and bindings, or with
    isolated this tree's build/data."""
    return ["--data", str(BUILD / "data") if isolated else "stable"]


def cmd_play(argv):
    rebuild = True
    isolated = False
    games = None
    while argv[:1] in (["--no-build"], ["--isolated"], ["--discs"]):
        if argv[0] == "--discs":
            games = discs_arg(argv[1]) if len(argv) > 1 else sys.exit("--discs needs a list")
            argv = argv[2:]
            continue
        rebuild = rebuild and argv[0] != "--no-build"
        isolated = isolated or argv[0] == "--isolated"
        argv = argv[1:]
    disc = None
    if argv and not argv[0].startswith("-"):
        disc, argv = argv[0], argv[1:]

    if not built():
        if not rebuild:
            sys.exit("no build; run tools/ghc.py build")
        build(disc)
    elif rebuild:
        # The C++ brought up to date: a no-op when nothing changed.
        build_step("building game", ["cmake", "--build", GAME, "--target", "GHClassic"], tool_env(), "game.log")
    disc = disc or find_disc(tool_env())
    args = [*content(tool_env(), games), *data_dir(isolated)]
    show_launch(disc, args)
    return subprocess.run([str(game_binary()), disc, *args, *argv]).returncode


def cmd_sandbox(argv):
    """The quickplay hub's guitarist, live: the game in a window on a first
    boot straight into the hub, running sandbox.dta (from
    tools/sandbox/sandbox.dta the first time) each time it is saved, with
    every clip the pre-show weighs playable (hub/menu_guitarist.h)."""
    parser = argparse.ArgumentParser(prog="ghc.py sandbox")
    parser.add_argument("--4x3", action="store_true", dest="narrow", help="a 4:3 picture, not 16:9")
    parser.add_argument("--no-build", action="store_true")
    args, rest = parser.parse_known_args(argv)
    live = ROOT / "sandbox.dta"
    if not live.exists():
        shutil.copy(ROOT / "tools" / "sandbox" / "sandbox.dta", live)
    if not built():
        sys.exit("no build; run tools/ghc.py build")
    if not args.no_build:
        build_step("building game", ["cmake", "--build", GAME, "--target", "GHClassic"], tool_env(), "game.log")
    # A first boot each time, as boot.dta expects, beside the player's own.
    out = ROOT / "runs" / "sandbox"
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    (out / "settings.ini").write_text(f"widescreen = {'false' if args.narrow else 'true'}\n")
    env = {**os.environ, "GHC_SANDBOX": str(live), "GHC_PRESHOW_GALLERY": "1"}
    cmd = [str(game_binary()), find_disc(tool_env()), *content(tool_env(), None),
           "--scenario", str(ROOT / "tools" / "sandbox" / "boot.dta"), "--fast-boot",
           "--save", str(out / "save.bin"), "--settings", str(out / "settings.ini"), *rest]
    print(f"edit and save {live}; the hub plays it")
    return subprocess.run(cmd, env=env, cwd=out).returncode


REVIEW = main_checkout() / "review"
BACKLOG, ARCHIVE = "_backlog", "_archive"  # in review/: parked branches' folders, landed or dropped ones'
# A recorded clip's picture as it goes into review: full size, but compressed.
RECORD_VIDEO = ["-c:v", "libx264", "-preset", "veryfast", "-crf", "28", "-pix_fmt", "yuv420p", "-movflags", "+faststart"]
# An archived video's size: small enough to keep, big enough to tell what it showed.
ARCHIVE_VIDEO = ["-vf", "scale=-2:'min(540,ih)'", "-c:v", "libx264", "-preset", "veryfast", "-crf", "30",
                 "-c:a", "aac", "-b:a", "96k", "-movflags", "+faststart"]


def git_out(*args):
    return subprocess.run(["git", *args], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                          text=True).stdout.strip()


def branch_folder(branch):
    return branch.replace("/", "-")


_review_sets = {}
# --series: one set that each run adds to, for a thing being worked on.
SERIES = None


def series_name(file):
    """A file's name in a run's set: as it is, or in a series, after the
    time the run made it, so a series' takes sort side by side."""
    return f"{time.strftime('%Y-%m-%d_%H%M')}_{file}" if SERIES else file


def review_set(name):
    """Where a run's things to look at go: the main checkout's review/, in
    the folder of the branch this tree has out (detached-<commit> off one),
    in a set of their own named by when the run made its first and what it
    ran, so a folder sorts by time and nothing in it is loose. Everything
    one run makes under `name` (its sheet, its shots, its clips) shares the
    set; a second run in the same minute gets its own. With SERIES, every
    run's goes into that one set, made the first time (<date>_<series>/)
    and found again after, its files named by series_name."""
    if SERIES:
        name = SERIES
    if name in _review_sets:
        return _review_sets[name]
    branch = git_out("branch", "--show-current")
    # A chunk of a bigger branch shares that one's folder: git config
    # branch.<chunk>.review <bigger branch>.
    branch = (branch and git_out("config", f"branch.{branch}.review")) or branch
    folder = branch_folder(branch) if branch else f"detached-{git_out('rev-parse', '--short', 'HEAD') or 'tree'}"
    # A branch worked on again brings its folder back out of _backlog.
    if (REVIEW / BACKLOG / folder).is_dir() and not (REVIEW / folder).exists():
        shutil.move(REVIEW / BACKLOG / folder, REVIEW / folder)
    if SERIES:
        found = sorted((REVIEW / folder).glob(f"*_{SERIES}")) if (REVIEW / folder).is_dir() else []
        if found:
            _review_sets[name] = found[-1]
            return found[-1]
    stem = REVIEW / folder / f"{time.strftime('%Y-%m-%d_%H%M')}_{name}"
    path, again = stem, 2
    while path.exists():
        path, again = stem.with_name(f"{stem.name}_{again}"), again + 1
    path.mkdir(parents=True)
    _review_sets[name] = path
    return path


def prune_runs(days=3):
    """Runs older than that: their output is the tools', rebuilt by the next run."""
    for run in (ROOT / "runs").glob("*"):
        if time.time() - run.stat().st_mtime > days * 86400:
            shutil.rmtree(run, ignore_errors=True) if run.is_dir() else run.unlink()


def arm(out, scenario=None, speed=None, secs=30, disc=None, shot_every=60, env=None, res=None, games=None,
        review=None, release=None, settings=(), perf=False, record=None):
    """One unattended run into out. Returns 'exited before Ns' or 'alive at Ns'.
    With review, its shot sheet goes to review/ under that name rather than out.
    With record, the run's clips also go in that folder (the game's --record)."""
    from PIL import Image

    out = Path(out)
    # GHC_KEEP_RUN: the folder's saves stay, for a run that starts from
    # another's (a run waiting in the outbox, board_offline_resume.dta).
    if not os.environ.get("GHC_KEEP_RUN"):
        shutil.rmtree(out, ignore_errors=True)
    shutil.rmtree(out / "frames", ignore_errors=True)
    (out / "frames").mkdir(parents=True)
    # A scenario's (songs <folder>) steps, beside it: custom songs are
    # scanned at boot, before any step runs. --set's folders still wins.
    if scenario:
        if songs := re.findall(r"^\(songs ([^)]*)\)", Path(scenario).read_text(), re.M):
            here = Path(scenario).resolve().parent
            settings = ["folders=" + ";".join(str(here / s.strip()) for s in songs), *settings]
        settings = [*(f"{k}={v}" for k, v in re.findall(r"^\(setting (\w+) ([^)]*)\)", Path(scenario).read_text(), re.M)),
                    *settings]
    # --set's lines, over the defaults.
    if settings:
        (out / "settings.ini").write_text("".join(f"{s.replace('=', ' = ', 1)}\n" for s in settings))
    out = out.resolve()
    if not built():
        sys.exit("no build; run tools/ghc.py build")
    disc = str(Path(disc or find_disc(env or tool_env())).resolve())

    # No save and default settings, so every run starts from a first boot on
    # any machine and never touches the player's.
    cmd = [str(game_binary()), disc, *content(env or tool_env(), games, release)]
    if scenario:
        cmd += ["--scenario", str(Path(scenario).resolve())]
    if speed:
        cmd += ["--speed", str(speed)]
    if res:
        cmd += ["--res", res]
    if perf:
        cmd += ["--profiler"]
    if record:
        Path(record).mkdir(parents=True, exist_ok=True)
        cmd += ["--record", str(Path(record).resolve())]
    # boot=true is a boot with its logos and intro movie, to test it.
    cmd += [*([] if "boot=true" in settings else ["--fast-boot"]), "--seed", "1", "--hidden", "--mute", "--save", str(out / "save.bin"),
            "--settings", str(out / "settings.ini"), "--shots", str(out / "frames"), "--shot-every", str(shot_every)]

    # Never the players' service, nor a browser signed in to it: a dev one
    # named by GHC_BOARD_URL, else a port nothing answers on.
    game_env = {"GHC_BOARD_URL": "http://127.0.0.1:9", **os.environ, "GHC_NO_BROWSER": "1"}

    # Frames are named by seconds since here, on the clock their mtimes use.
    start = time.time()
    with open(out / "run.log", "wb") as log:
        # Recording, in a group of its own with its ffmpegs.
        proc = subprocess.Popen(cmd, cwd=out, env=game_env, stdout=log, stderr=subprocess.STDOUT,
                                start_new_session=bool(record) and not WINDOWS)
    try:
        proc.wait(timeout=secs)
        state = f"exited before {secs}s"
    except subprocess.TimeoutExpired:
        if MACOS:
            subprocess.run(["sample", str(proc.pid), "3", "-file", str(out / "stack.txt")],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        state = f"alive at {secs}s"
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        if record and not WINDOWS:
            # A killed game's ffmpeg sees its pipe close and ends the clip
            # with what it was sent. Given 30 s to, then killed too.
            for _ in range(300):
                try:
                    os.killpg(proc.pid, 0)
                # macOS says EPERM, not ESRCH, for a group whose leader is gone.
                except (ProcessLookupError, PermissionError):
                    break
                time.sleep(0.1)
            else:
                os.killpg(proc.pid, signal.SIGKILL)

    for ppm in sorted((out / "frames").glob("frame_" + "[0-9]" * 6 + ".ppm")):
        Image.open(ppm).save(out / "frames" / f"frame_{ppm.stat().st_mtime - start:07.2f}s.png")
        ppm.unlink()
    # A scenario's (shot name) steps, into shots/, and all of them on one
    # sheet in rows of six, in the order taken.
    shots = []
    for ppm in sorted((out / "frames").glob("shot_*.ppm"), key=lambda p: p.stat().st_mtime):
        (out / "shots").mkdir(exist_ok=True)
        png = out / "shots" / (ppm.stem.removeprefix("shot_") + ".png")
        Image.open(ppm).save(png)
        ppm.unlink()
        shots.append(png)
    if shots:
        cell_w, cell_h, cols = 324, 228, 6
        sheet = Image.new("RGB", (cell_w * min(cols, len(shots)), cell_h * -(-len(shots) // cols)))
        for i, png in enumerate(shots):
            shot = Image.open(png).convert("RGB")
            shot.thumbnail((320, 224))
            x = (i % cols) * cell_w + (cell_w - shot.width) // 2
            y = (i // cols) * cell_h + (cell_h - shot.height) // 2
            sheet.paste(shot, (x, y))
        sheet.save(out / "shots.png")
        # Into the run's review set: the sheet, and each shot full size.
        if review:
            folder = review_set(review)
            shutil.copy2(out / "shots.png", folder / series_name("shots.png"))
            for png in shots:
                shutil.copy2(png, folder / series_name(png.name))
    return state


def cmd_arm(argv):
    parser = argparse.ArgumentParser(prog="ghc.py arm")
    parser.add_argument("out", nargs="?")
    parser.add_argument("--scenario")
    parser.add_argument("--speed", type=float)
    parser.add_argument("--secs", type=int, default=30, help="real seconds before it is stopped")
    parser.add_argument("--disc")
    parser.add_argument("--shot-every", type=int, default=60)
    parser.add_argument("--res", help="the game's own --res, the size frames and shots come out at")
    parser.add_argument("--discs", type=discs_arg, help="content discs to mount, as gh2,gh1; default every one in game/")
    parser.add_argument("--set", action="append", default=[], metavar="NAME=VALUE", dest="settings",
                        help="a settings.ini line over the defaults, e.g. msaa=1; may repeat")
    parser.add_argument("--profiler", action="store_true", dest="perf",
                        help="the game's --profiler: frametimes.csv in the run, and its summary printed here")
    parser.add_argument("--series", help="add to that one review set, each take named by its time")
    args = parser.parse_args(argv)
    global SERIES
    SERIES = args.series
    name = Path(args.scenario).stem if args.scenario else "run"
    out = Path(args.out) if args.out else ROOT / "runs" / f"{time.strftime('%Y-%m-%d_%H%M%S')}_{name}"
    prune_runs()
    state = arm(out, args.scenario, args.speed, args.secs, args.disc, args.shot_every, res=args.res, games=args.discs,
                review=Path(args.out).name if args.out else name, settings=args.settings, perf=args.perf)
    frames = len(list((out / "frames").iterdir()))
    print(f"{state}, {frames} frames, log {out.resolve() / 'run.log'}")
    for line in (out / "run.log").read_text(errors="replace").splitlines():
        if line.startswith("[perf]"):
            print(line)
    stack = out / "stack.txt"
    if stack.exists():
        # Samples per recompiled function, callers counting their callees' time.
        counts = {}
        for match in re.finditer(r"(\d+) ([A-Za-z_]\w*_0x[0-9a-f]+)", stack.read_text(errors="replace")):
            counts[match[2]] = counts.get(match[2], 0) + int(match[1])
        print("game functions by samples:")
        for fn, n in sorted(counts.items(), key=lambda kv: -kv[1])[:8]:
            print(f"{n:7d}  {fn}")


def cmd_record(argv):
    parser = argparse.ArgumentParser(prog="ghc.py record")
    parser.add_argument("scenario")
    parser.add_argument("--res", default="1080p")
    parser.add_argument("--secs", type=int, default=900, help="real seconds before it is stopped")
    parser.add_argument("--disc")
    parser.add_argument("--discs", type=discs_arg, help="content discs to mount, as gh2,gh1; default every one in game/")
    parser.add_argument("--set", action="append", default=[], metavar="NAME=VALUE", dest="settings",
                        help="a settings.ini line over the defaults, e.g. msaa=1; may repeat")
    parser.add_argument("--series", help="add to that one review set, each take named by its time")
    args = parser.parse_args(argv)
    global SERIES
    SERIES = args.series
    if not shutil.which("ffmpeg"):
        sys.exit("record needs ffmpeg")
    # A path, or a scenario's name alone: scenarios/<name>.dta.
    if not Path(args.scenario).is_file() and (ROOT / "scenarios" / f"{args.scenario}.dta").is_file():
        args.scenario = str(ROOT / "scenarios" / f"{args.scenario}.dta")
    name = Path(args.scenario).stem
    out = ROOT / "runs" / f"{time.strftime('%Y-%m-%d_%H%M%S')}_{name}"
    clips = out / "clips"
    prune_runs()
    # No periodic frames: (shot) steps still come out as a sheet.
    # The game steps its clock a frame at a time, as fast as it makes them.
    state = arm(out, args.scenario, None, args.secs, args.disc, 1 << 30, res=args.res, games=args.discs,
                review=name, settings=args.settings, record=clips)
    print(f"{state}, log {out / 'run.log'}")
    for line in (out / "run.log").read_text(errors="replace").splitlines():
        if line.startswith("[record]") or "FAIL" in line or "STALL" in line:
            print(line)
    # Each clip's picture and sound as one .mp4, in the order they were made.
    videos = sorted(clips.glob("*.ts"), key=lambda p: p.stat().st_mtime)
    made = 0
    for video in videos:
        # A run's one unnamed clip is the scenario's name alone; each clip
        # into the run's review set, beside its shots.
        mp4 = review_set(name) / series_name(f"{name if len(videos) == 1 and video.stem.isdigit() else video.stem}.mp4")
        cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-i", video]
        sound = video.with_suffix(".f32")
        if sound.exists() and sound.stat().st_size:
            # At the game's kAudioRate (host/audio.h).
            cmd += ["-f", "f32le", "-ar", "48000", "-ac", "2", "-i", sound, "-c:a", "aac", "-b:a", "192k",
                    "-shortest"]
        # Compressed as it goes in (the raw picture is several hundred MB a
        # minute), and the raw clip let go once it is in.
        if subprocess.run([*cmd, *RECORD_VIDEO, mp4]).returncode == 0:
            print(f"{mp4} ({mp4.stat().st_size / 1e6:.1f} MB)")
            made += 1
            video.unlink()
            sound.unlink(missing_ok=True)
    if not made:
        return 1
    # Every clip in review/: the run keeps only its log.
    if made == len(videos):
        for left in out.iterdir():
            if left.name != "run.log":
                shutil.rmtree(left, ignore_errors=True) if left.is_dir() else left.unlink()


def cmd_scenarios(argv):
    parser = argparse.ArgumentParser(prog="ghc.py scenarios")
    parser.add_argument("-j", type=int, default=4, dest="jobs")
    # Song clock checks hold to about 4x on an M4 Pro and 3x on a Ryzen 7800X3D,
    # bound by the game thread; 2x holds on both, four at once.
    parser.add_argument("--speed", type=float, default=2)
    parser.add_argument("--review", action="store_true", help="each run's shot sheet into review/")
    parser.add_argument("--discs", type=discs_arg,
                        help="content discs to mount, as gh2,gh1; default every one in game/. A scenario that "
                             "(needs) another skips")
    parser.add_argument("--releases", action="store_true",
                        help="each content disc under game/, folders in it too, in turn as its game's, and each "
                             "Europe GH2 disc as the game disc: the scenarios that (needs) that game, once per "
                             "disc")
    # A hidden run has no screen, so no delay: what mixes the song's time with
    # the highway's, which runs ahead by it, only shows with one.
    parser.add_argument("--screen-delay", metavar="MS", help="as on a screen this late; a windowed Mac's is 27 or 53")
    parser.add_argument("names", nargs="*", help="files in scenarios/ without .dta; none means all")
    args = parser.parse_args(argv)
    if args.screen_delay:
        os.environ["GHC_SCREEN_DELAY"] = args.screen_delay
    # Not dotfiles: pathlib's glob matches them, and a tar made on macOS
    # brings a ._ copy of every file.
    names = args.names or sorted(p.stem for p in (ROOT / "scenarios").glob("*.dta") if not p.name.startswith("."))
    env = tool_env()
    disc = find_disc(env)

    def needs(name):
        found = re.search(r"\(needs ([^)]*)\)", (ROOT / "scenarios" / f"{name}.dta").read_text())
        return found[1].split() if found else []

    runs = [(name, None) for name in names]
    if args.releases:
        runs = [(name, release) for release in releases(env) for name in names if release[0] in needs(name)]

    def one(name, release):
        scenario = ROOT / "scenarios" / f"{name}.dta"
        if release:
            name = f"{name}@{release[1].stem}"
        out = ROOT / "runs" / name
        started = time.time()
        # The longest plays a career's whole first tier, five songs.
        # A gh2 release (Europe's) is the game disc itself.
        game_disc = release[1] if release and release[0] == "gh2" else disc
        state = arm(out, scenario, args.speed, 900, game_disc, env=env, games=args.discs,
                    review=name if args.review else None, release=release)
        log = (out / "run.log").read_text(errors="replace")
        # Anywhere in a line: the watchdog's STALL lands mid-line in the game thread's output.
        failures = [m.group(1) for m in re.finditer(r"\[scenario\] ((?:FAIL|STALL).*)", log)]
        skips = [line.removeprefix("[scenario] ") for line in log.splitlines()
                 if line.startswith("[scenario] SKIP")]
        # A game that dies mid-run exits too, with its steps unfinished.
        if not failures and not skips and not re.search(r"^\[scenario\] (done|\S+ s: \(quit\))", log, re.M):
            failures = ["ended before its last step"]
        verdict = "FAIL" if failures or not state.startswith("exited") else "skip" if skips else "pass"
        # A pass's frames tell nothing (a hundred MB or more a run); a
        # failure's are kept to see what went wrong.
        if verdict == "pass":
            shutil.rmtree(out / "frames", ignore_errors=True)
        note = failures[0] if failures else skips[0] if skips else ""
        return f"{verdict:<4} {name:<16} {round(time.time() - started):4d}s  {note}".rstrip()

    (ROOT / "runs").mkdir(exist_ok=True)
    prune_runs()
    lines = []
    started = time.time()
    with ThreadPoolExecutor(args.jobs) as pool:
        for future in as_completed([pool.submit(one, name, release) for name, release in runs]):
            lines.append(future.result())
            print(lines[-1], flush=True)
    print(f"{len(lines)} scenarios in {round(time.time() - started)}s, {args.jobs} at a time")
    (ROOT / "runs" / "scenarios.txt").write_text("\n".join(lines) + "\n")
    return 1 if any(line.startswith("FAIL") for line in lines) else 0


def cmd_ci(argv):
    """Everything that builds without a disc, with the toolchain a player's
    build uses: the recompiler tools, then the runtime and every library the
    game links, in build/ci. The game itself needs the generated code."""
    argparse.ArgumentParser(prog="ghc.py ci").parse_args(argv)
    env = tool_env()
    jobs = str(os.cpu_count() or 4)
    build_tools(env, jobs)
    ci = BUILD / "ci"
    run(["cmake", "-S", ROOT, "-B", ci, "-DCMAKE_BUILD_TYPE=Release", f"-DGHC_GENERATED_DIR={ci / 'none'}",
         f"-DPython3_EXECUTABLE={sys.executable}"], env, quiet=True)
    run(["cmake", "--build", ci, "-j", jobs, "--target", "ps2_runtime", "chdr-static", "SDL3-static", "volk",
         "vk-bootstrap", "glslang-standalone", "mpeg2", "save_test", "releases_test", "input_test", "seats_test",
         "online_test"], env)
    run([ci / f"save_test{EXE}"], env)
    run([ci / f"releases_test{EXE}"], env)
    run([ci / f"input_test{EXE}"], env)
    run([ci / f"seats_test{EXE}"], env)
    run([ci / f"online_test{EXE}"], env)


def cmd_bind(argv):
    if not built():
        sys.exit("no build; run tools/ghc.py build")
    isolated = argv[:1] == ["--isolated"]
    argv = argv[1:] if isolated else argv
    return subprocess.run([str(game_binary()), "--bind", *argv, *data_dir(isolated)]).returncode


PLACEHOLDER = "Put your Guitar Hero II disc image here (.iso, .chd or .bin).txt"
SOURCE_URL = "https://github.com/noahbaxter/GHClassic"


def notices():
    """Each library built into this platform's game, and its license file.
    glslang only compiles shaders at build time; lzma and miniz are public
    domain; GCC's and LLVM's runtimes waive notices for compiled programs."""
    def src(name):
        # In the shared download cache, as its pointer says (cmake/dep_cache.cmake).
        pointer = GAME / "_deps" / f"{name}-src.path"
        return Path(pointer.read_text().strip()) if pointer.exists() else GAME / "_deps" / f"{name}-src"

    found = [
        ("SDL", src("sdl3") / "LICENSE.txt"),
        ("volk", src("volk") / "LICENSE.md"),
        ("vk-bootstrap", src("vk-bootstrap") / "LICENSE.txt"),
        ("Vulkan Memory Allocator", src("vulkanmemoryallocator") / "LICENSE.txt"),
        ("Vulkan-Headers", src("vulkanheaders") / "LICENSE.md"),
        ("raylib", src("raylib") / "LICENSE"),
        ("GLFW", src("raylib") / "src" / "external" / "glfw" / "LICENSE.md"),
        ("libchdr", ROOT / "lib" / "libchdr" / "LICENSE.txt"),
        ("libmpeg2", src("libmpeg2") / "COPYING"),
        ("libogg", src("ogg") / "COPYING"),
        ("libvorbis", src("vorbis") / "COPYING"),
        ("libopus", src("opus") / "COPYING"),
        ("opusfile", src("opusfile") / "COPYING"),
        ("zstd", ROOT / "config" / "licenses" / "zstd.txt"),
        ("PS2Recomp", ROOT / "lib" / "PS2Recomp" / "LICENSE"),
    ]
    if MACOS:
        found += [("MoltenVK", src("moltenvk") / "LICENSE"),
                  ("sse2neon", src("sse2neon") / "LICENSE")]
    if WINDOWS:
        runtime = BUILD / "toolchain" / LLVM_MINGW / "x86_64-w64-mingw32" / "share" / "mingw32"
        found += [("curl", src("curl") / "COPYING"),
                  ("mingw-w64 runtime", runtime / "COPYING.MinGW-w64-runtime.txt"),
                  ("winpthreads", runtime / "COPYING.winpthreads.txt")]
    return found


def write_licenses(dest, version):
    """LICENSES.txt into dest: GH Classic's own license, then each bundled
    library's."""
    parts = [f"GH Classic {version}. Source: {SOURCE_URL}\n"
             "GH Classic is GPL-3.0; the libraries in it are under their own licenses.\n"]
    for name, path in [("GH Classic", ROOT / "LICENSE"), *notices()]:
        if not path.is_file():
            sys.exit(f"no license file for {name}: {path}")
        text = path.read_text(encoding="utf-8", errors="replace").strip()
        parts.append(f"\n{'=' * 78}\n{name}\n{'=' * 78}\n\n{text}\n")
    # UTF-8 everywhere: Windows' default is cp1252, which some licenses' names
    # do not fit.
    (dest / "LICENSES.txt").write_text("".join(parts), encoding="utf-8")


def release_portable(out, version):
    """A folder to unzip anywhere: the game, its icon and PUT_DISC_HERE, whose
    presence makes the game keep its settings and saves beside it too, and
    recomplauncher.json, which RecompLauncher installs it by."""
    name = "GHClassic-experimental" if experimental(version) else "GHClassic"
    stage = out / name
    (stage / "PUT_DISC_HERE").mkdir(parents=True)
    (stage / "PUT_DISC_HERE" / PLACEHOLDER).write_text("")
    shutil.copy2(game_binary(), stage)
    shutil.copy2(GAME / "icon.png", stage)
    shutil.copy2(ROOT / "config" / "recomplauncher.json", stage)
    write_licenses(stage, version)
    archive = out / f"{name}-{'windows' if WINDOWS else 'linux'}-x64-{version}.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as zf:
        for path in sorted([stage, *stage.rglob("*")]):
            info = zipfile.ZipInfo.from_file(path, path.relative_to(out).as_posix())
            if path.is_dir():
                zf.writestr(info, "")
            else:
                info.compress_type = zipfile.ZIP_DEFLATED
                zf.writestr(info, path.read_bytes())
    return archive


def release_macos(out, version):
    """A disk image of the app beside an Applications link: dragged across, it
    leaves quarantine and App Translocation behind, and keeps its disc and
    saves in Application Support. Signed with GHC_SIGN_IDENTITY (else ad hoc)
    and notarized when APPLE_ID, APPLE_TEAM_ID and APPLE_APP_PASSWORD are set."""
    track = experimental(version)
    stage = out / "dmg"
    stage.mkdir()
    app = stage / ("GHClassic Experimental.app" if track else "GHClassic.app")
    shutil.copytree(GAME / "GHClassic.app", app, symlinks=True)
    write_licenses(app / "Contents" / "Resources", version)
    (stage / "Applications").symlink_to("/Applications")
    identity = os.environ.get("GHC_SIGN_IDENTITY", "-")
    sign = ["codesign", "--force", "--sign", identity]
    # The hardened runtime notarization needs only with a real identity: its
    # library validation turns away an ad hoc MoltenVK, having no team ID.
    if identity != "-":
        sign += ["--options", "runtime", "--timestamp"]
    env = dict(os.environ)
    run([*sign, app / "Contents" / "Frameworks" / "libMoltenVK.dylib"], env)
    run([*sign, app], env)
    archive = out / f"{'GHClassic-experimental' if track else 'GHClassic'}-macos-arm64-{version}.dmg"
    run(["hdiutil", "create", "-volname", "GH Classic Experimental" if track else "GH Classic", "-srcfolder", stage,
         "-ov", "-format", "UDZO", archive], env, quiet=True)
    shutil.rmtree(stage)
    if identity == "-":
        print("ad hoc signed: set GHC_SIGN_IDENTITY to a Developer ID to sign", file=sys.stderr)
        return archive
    run([*sign[:2], "--sign", identity, "--timestamp", archive], env)
    notary = [os.environ.get(k) for k in ("APPLE_ID", "APPLE_TEAM_ID", "APPLE_APP_PASSWORD")]
    if not all(notary):
        print("not notarized: set APPLE_ID, APPLE_TEAM_ID and APPLE_APP_PASSWORD", file=sys.stderr)
        return archive
    run(["xcrun", "notarytool", "submit", archive, "--apple-id", notary[0], "--team-id", notary[1],
         "--password", notary[2], "--wait"], env)
    run(["xcrun", "stapler", "staple", archive], env)
    return archive


def cmd_release(argv):
    parser = argparse.ArgumentParser(prog="ghc.py release")
    parser.add_argument("--skip-build", action="store_true", help="package the existing build")
    parser.add_argument("disc", nargs="?")
    args = parser.parse_args(argv)
    if not args.skip_build:
        build(args.disc, recomp=not (RECOMP / "output").is_dir(), lto=True, dev_tools=False)
    if not game_binary().exists():
        sys.exit("no build; run tools/ghc.py build")
    if "GHC_DEV_TOOLS:BOOL=OFF" not in (GAME / "CMakeCache.txt").read_text():
        sys.exit("that build has the dev tools in it; run tools/ghc.py release without --skip-build")
    version = tree_version()
    out = BUILD / "release"
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    archive = release_macos(out, version) if MACOS else release_portable(out, version)
    print(f"made {archive}")


def cmd_procedural(argv):
    """Each of tools/procedural's pictures, drawn again: the ones drawn from
    nothing into assets/, the ones built on the discs' art into build/."""
    parser = argparse.ArgumentParser(prog="ghc.py procedural")
    parser.add_argument("names", nargs="*", help="only these, e.g. zebra_wall; default all")
    args = parser.parse_args(argv)
    scripts = sorted(p for p in (ROOT / "tools" / "procedural").glob("*.py") if "def main" in p.read_text())
    for script in scripts:
        if args.names and script.stem not in args.names:
            continue
        print(f"drawing {script.stem}")
        subprocess.run([sys.executable, script], check=True)


def human(size):
    return f"{size / 1e9:.1f}G" if size >= 1e9 else f"{size / 1e6:.0f}M"


def files_in(folder):
    return [f for f in folder.rglob("*") if f.is_file() and not f.name.startswith(".")]


def review_branches():
    """Each local branch by its review/ folder's name, with its last commit's
    subject and how it stands: checked out in some tree, landed (no commit
    dev lacks), or neither."""
    checked_out = {line.split()[1].removeprefix("refs/heads/")
                   for line in git_out("worktree", "list", "--porcelain").splitlines() if line.startswith("branch ")}
    branches = {}
    for line in git_out("for-each-ref", "--format=%(refname:short)\t%(contents:subject)", "refs/heads").splitlines():
        branch, subject = line.split("\t", 1)
        if branch in checked_out:
            state = "checked out"
        elif not any(c.startswith("+") for c in git_out("cherry", "dev", branch).splitlines()):
            state = "landed"
        else:
            state = "not checked out"
        branches[branch_folder(branch)] = (state, subject)
    return branches


def archive_folder(folder):
    """A review/ folder into review/_archive/, each video made small and every
    still kept as it is."""
    target = REVIEW / ARCHIVE / folder.name
    # A folder archived again goes beside the first.
    stem, again = target.name, 2
    while target.exists():
        target, again = target.with_name(f"{stem}_{again}"), again + 1
    target.parent.mkdir(exist_ok=True)
    before = sum(f.stat().st_size for f in files_in(folder))
    shutil.move(folder, target)
    for video in sorted(target.rglob("*.mp4")):
        small = video.with_suffix(".small.mp4")
        cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-i", video, *ARCHIVE_VIDEO, small]
        if subprocess.run(cmd).returncode == 0 and small.stat().st_size < video.stat().st_size:
            small.replace(video)
        else:
            small.unlink(missing_ok=True)
    after = sum(f.stat().st_size for f in files_in(target))
    print(f"archived {folder.name}: {human(before)} -> {human(after)}")


def cmd_review(argv):
    """review/'s folders and what each is for; backlog parks them, archive
    puts them away."""
    parser = argparse.ArgumentParser(prog="ghc.py review")
    parser.add_argument("action", nargs="?", choices=["archive", "backlog"])
    parser.add_argument("folders", nargs="*", help="review/ folders to archive or park")
    parser.add_argument("--landed", action="store_true",
                        help="with archive, every folder whose branch landed in dev or is gone, parked ones too")
    args = parser.parse_args(argv)
    REVIEW.mkdir(exist_ok=True)
    branches = review_branches()
    folders = sorted(p for p in REVIEW.iterdir() if p.is_dir() and not p.name.startswith("_"))
    parked = sorted(p for p in (REVIEW / BACKLOG).iterdir() if p.is_dir()) if (REVIEW / BACKLOG).is_dir() else []

    def state(folder):
        if folder.name.startswith("detached-"):
            return "detached tree", ""
        return branches.get(folder.name, ("no branch", ""))

    if args.action == "backlog":
        if not args.folders:
            sys.exit("nothing to park: name folders")
        (REVIEW / BACKLOG).mkdir(exist_ok=True)
        for name in args.folders:
            if not (REVIEW / name).is_dir():
                sys.exit(f"no folder {REVIEW / name}")
            shutil.move(REVIEW / name, REVIEW / BACKLOG / name)
            print(f"parked {name}")
        return

    if args.action == "archive":
        if args.landed:
            picked = [f for f in folders + parked if state(f)[0] in ("landed", "no branch")]
        else:
            picked = [REVIEW / name for name in args.folders]
        if not picked:
            sys.exit("nothing to archive: name folders, or --landed")
        if any(next(f.rglob("*.mp4"), None) for f in picked if f.is_dir()) and not shutil.which("ffmpeg"):
            sys.exit("archive needs ffmpeg to make videos small")
        for folder in picked:
            if not folder.is_dir():
                sys.exit(f"no folder {folder}")
            archive_folder(folder)
        return

    print(f"{'folder':44} {'files':>6} {'size':>6}  branch")
    for folder in folders:
        files = files_in(folder)
        how, subject = state(folder)
        size = human(sum(f.stat().st_size for f in files))
        print(f"{folder.name:44} {len(files):6} {size:>6}  {how}{': ' + subject if subject else ''}")
    loose = [f for f in REVIEW.iterdir() if f.is_file() and not f.name.startswith(".")]
    if loose:
        size = human(sum(f.stat().st_size for f in loose))
        print(f"{'(loose)':44} {len(loose):6} {size:>6}  in no branch's folder: move each into one")
    for kept, what in ((BACKLOG, "parked"), (ARCHIVE, "archived")):
        if (REVIEW / kept).is_dir():
            files = files_in(REVIEW / kept)
            size = human(sum(f.stat().st_size for f in files))
            count = sum(1 for p in (REVIEW / kept).iterdir() if p.is_dir())
            print(f"{kept + '/':44} {len(files):6} {size:>6}  {count} folders {what}")


COMMANDS = {"play": cmd_play, "build": cmd_build, "bind": cmd_bind, "arm": cmd_arm, "record": cmd_record,
            "scenarios": cmd_scenarios, "release": cmd_release, "ci": cmd_ci, "procedural": cmd_procedural,
            "review": cmd_review, "sandbox": cmd_sandbox}


def main():
    if len(sys.argv) < 2 or sys.argv[1] not in COMMANDS:
        sys.exit(__doc__.split("\n\n")[1])
    # Everything runs inside build/venv, where Pillow is.
    ensure_venv()
    if Path(sys.prefix).resolve() != VENV.resolve():
        sys.exit(subprocess.run([str(VENV_PYTHON), __file__, *sys.argv[1:]]).returncode)
    sys.exit(COMMANDS[sys.argv[1]](sys.argv[2:]) or 0)


if __name__ == "__main__":
    main()
