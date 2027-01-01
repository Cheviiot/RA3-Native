#!/usr/bin/env python3
"""Build helper for RA3 Native on Linux.

All generated and cached material (Capstone, the lifted sources, the CMake build, ccache) lives outside the
repository, under ~/.cache/agent-work by default (override with RA3_CACHE_ROOT for the workspace root).

    python3 linux/dev.py setup          build Capstone, the lift tools and the Steam interface table
    python3 linux/dev.py lift           analyze and lift Data/ra3_1.13.game (cached by hash)
    python3 linux/dev.py build          configure and build ra3native113 (Ninja + ccache + lld)
    python3 linux/dev.py all            setup + lift + build
    python3 linux/dev.py run -- --fullscreen   run the game (extra arguments are passed through)
    python3 linux/dev.py status         show cache paths and stamp files
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RUNTIME = ROOT / "runtime"
LINUX = ROOT / "linux"
HOME = Path.home()
CACHE_ROOT = Path(os.environ.get("RA3_CACHE_ROOT", HOME / ".cache/agent-work"))
DEPS = CACHE_ROOT / "deps/ra3"
BUILD = CACHE_ROOT / "build/ra3-native-linux"
CCACHE_DIR = CACHE_ROOT / "ccache"
CAPSTONE_DIR = DEPS / "capstone"
CAPSTONE_COMMIT = "04fd70b5456c20fc27d1f2b62d6ed0820fc6b081"
STEAM_DIR = DEPS / "sdkh"
STEAM_COMMIT = "7e5ab1859e30dab8162de2327d7fcfd176ce1064"

VERSIONS = {
    "1.13": {
        "exe": "ra3_1.13.game",
        "prefix": "ra313",
        "lifted": "lifted113",
        "gates": "a93130:4:1,4d9620:4",
        "hooks": "",
    },
    "1.12": {
        "exe": "ra3_1.12.game",
        "prefix": "ra312",
        "lifted": "lifted112",
        "gates": "af99f0:4:1,99d300:4",
        "hooks": "afa2a0",
    },
}


def log(msg: str) -> None:
    print(f"[dev] {msg}", flush=True)


def run(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None, check: bool = True) -> subprocess.CompletedProcess:
    log("+ " + " ".join(str(c) for c in cmd))
    return subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None, env=env, check=check)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def ensure_dirs() -> None:
    for d in (DEPS, BUILD, BUILD / "tools", BUILD / "game", CCACHE_DIR):
        d.mkdir(parents=True, exist_ok=True)


def git_fetch_checkout(dest: Path, url: str, commit: str, sparse: str | None = None) -> None:
    if not (dest / ".git").exists():
        dest.mkdir(parents=True, exist_ok=True)
        run(["git", "init", "-q"], cwd=dest)
        run(["git", "remote", "add", "origin", url], cwd=dest)
    head = subprocess.run(["git", "-C", str(dest), "rev-parse", "HEAD"], capture_output=True, text=True)
    if head.returncode == 0 and head.stdout.strip() == commit:
        return
    run(["git", "fetch", "-q", "--depth", "1", "origin", commit], cwd=dest)
    if sparse:
        run(["git", "sparse-checkout", "set", "--no-cone", sparse], cwd=dest)
    run(["git", "checkout", "-q", "FETCH_HEAD"], cwd=dest)


def build_capstone(force: bool = False) -> Path:
    lib = CAPSTONE_DIR / "b/libcapstone.a"
    if force or not lib.exists():
        git_fetch_checkout(CAPSTONE_DIR, "https://github.com/capstone-engine/capstone.git", CAPSTONE_COMMIT)
        run([
            "cmake", "-S", str(CAPSTONE_DIR), "-B", str(CAPSTONE_DIR / "b"), "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", "-DCAPSTONE_ARCHITECTURE_DEFAULT=OFF", "-DCAPSTONE_X86_SUPPORT=ON",
            "-DCAPSTONE_BUILD_SHARED_LIBS=OFF", "-DCAPSTONE_BUILD_TESTS=OFF", "-DCAPSTONE_BUILD_CSTOOL=OFF",
            "-DCAPSTONE_BUILD_CSTEST=OFF", "-DCAPSTONE_BUILD_LEGACY_TESTS=OFF",
        ])
        run(["ninja", "-C", str(CAPSTONE_DIR / "b"), "capstone"])
    if not lib.exists():
        raise SystemExit("capstone build did not produce libcapstone.a")
    return lib


def build_tools(force: bool = False) -> None:
    lib = build_capstone(force=force)
    inc = CAPSTONE_DIR / "include"
    analyze = BUILD / "tools/analyze"
    lift_pe = BUILD / "tools/lift_pe"
    srcs = [ROOT / "tools/analyze.cpp", ROOT / "tools/lift.cpp", ROOT / "tools/lift_pe.cpp", ROOT / "tools/lift.h"]
    newest = max(p.stat().st_mtime for p in srcs)
    if force or not analyze.exists() or analyze.stat().st_mtime < newest:
        run(["g++", "-O2", "-std=c++17", f"-I{inc}", str(ROOT / "tools/analyze.cpp"), str(lib), "-o", str(analyze)])
    if force or not lift_pe.exists() or lift_pe.stat().st_mtime < newest:
        run(["g++", "-O2", "-std=c++17", f"-I{inc}", str(ROOT / "tools/lift.cpp"), str(ROOT / "tools/lift_pe.cpp"), str(lib), "-o", str(lift_pe)])


def build_steam_tables(force: bool = False) -> None:
    out = RUNTIME / "steam_ifaces.inc"
    gen = ROOT / "tools/steam_gen.py"
    if not force and out.exists() and out.stat().st_mtime >= gen.stat().st_mtime:
        return
    git_fetch_checkout(
        STEAM_DIR,
        "https://github.com/rlabrecque/Steamworks.NET",
        STEAM_COMMIT,
        sparse="/CodeGen/steam/*.h",
    )
    run([sys.executable, str(gen), str(STEAM_DIR / "CodeGen/steam"), str(out)])


def game_in_dir(d: Path, exe: str) -> Path | None:
    for base in (d, d / "Data", d / "data", d / "DATA"):
        if base.is_dir():
            for e in base.iterdir():
                if e.name.lower() == exe:
                    return e
    return None


def find_game(version: str, explicit: str | None) -> tuple[Path, Path]:
    exe = VERSIONS[version]["exe"]
    if explicit:
        p = Path(explicit).expanduser()
        if p.is_dir():
            e = game_in_dir(p, exe)
            if not e:
                raise SystemExit(f"{exe} not found in {p} (or its Data folder)")
        elif p.is_file():
            e = p
        else:
            raise SystemExit(f"game path does not exist: {p}")
    else:
        env = os.environ.get("RA3_GAME")
        cands: list[Path] = []
        if env:
            cands.append(Path(env))
        home = Path.home()
        rel = "steamapps/common/Command and Conquer Red Alert 3"
        for lib in (home / ".local/share/Steam", home / ".steam/steam", home / ".var/app/com.valvesoftware.Steam/.local/share/Steam"):
            cands.append(lib / rel)
        cands.append(LINUX / "game")
        e = None
        for c in cands:
            if c.is_dir():
                e = game_in_dir(c, exe)
                if e:
                    break
        if not e:
            raise SystemExit(f"{exe} not found; pass --game <folder> or set RA3_GAME")
    root = e.parent
    if root.name.lower() == "data":
        root = root.parent
    return e, root


def lifted_dir(version: str) -> Path:
    return BUILD / VERSIONS[version]["lifted"]


def cmd_setup(args: argparse.Namespace) -> None:
    ensure_dirs()
    build_capstone(force=args.force)
    build_tools(force=args.force)
    build_steam_tables(force=args.force)
    log("setup done")


def cmd_lift(args: argparse.Namespace) -> None:
    ensure_dirs()
    build_tools()
    exe, root = find_game(args.version, args.game)
    info = VERSIONS[args.version]
    exe_sha = sha256_file(exe)
    lift_pe = BUILD / "tools/lift_pe"
    tool_sha = sha256_file(lift_pe)
    outdir = lifted_dir(args.version)
    stamp_file = outdir / ".stamp.json"
    stamp = {
        "version": args.version,
        "exe": str(exe),
        "exe_sha256": exe_sha,
        "tool_sha256": tool_sha,
        "gates": info["gates"],
        "hooks": info["hooks"],
        "chunks": args.chunks,
    }
    if not args.force and stamp_file.exists():
        try:
            old = json.loads(stamp_file.read_text())
        except Exception:
            old = None
        if old == stamp and len(list(outdir.glob("lifted_*.cpp"))) >= 2:
            log(f"{exe.name}: lift cache is current ({outdir})")
            return
    funcs_prefix = BUILD / "game" / info["prefix"]
    funcs = Path(str(funcs_prefix) + ".functions.txt")
    if args.force or not funcs.exists():
        run([BUILD / "tools/analyze", exe, funcs_prefix])
    newdir = BUILD / f"{outdir.name}.new"
    if newdir.exists():
        shutil.rmtree(newdir)
    newdir.mkdir(parents=True)
    env = os.environ.copy()
    env["RA3_GATES"] = info["gates"]
    if info["hooks"]:
        env["RA3_HOOKS"] = info["hooks"]
    t0 = time.time()
    res = subprocess.run(
        [str(lift_pe), str(exe), str(funcs), "--emit-dir", str(newdir), str(args.chunks)],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    (BUILD / "game" / f"lift-{info['prefix']}.log").write_text(res.stdout)
    if res.returncode != 0:
        sys.stderr.write(res.stdout[-2000:])
        raise SystemExit(f"lift_pe failed with code {res.returncode}")
    files = sorted(newdir.glob("lifted_*.cpp"))
    if len(files) < 2:
        raise SystemExit("lift produced no sources")
    if outdir.exists():
        shutil.rmtree(outdir)
    newdir.rename(outdir)
    stamp["files"] = len(files)
    stamp["lift_seconds"] = round(time.time() - t0, 1)
    (outdir / ".stamp.json").write_text(json.dumps(stamp, indent=2) + "\n")
    log(f"{exe.name}: lifted {len(files)} sources in {time.time() - t0:.1f}s -> {outdir}")


def cmd_build(args: argparse.Namespace) -> None:
    ensure_dirs()
    d = lifted_dir(args.version)
    if not (d / ".stamp.json").exists():
        raise SystemExit(f"no lifted sources in {d}; run: python3 linux/dev.py lift --version {args.version}")
    cmake_build = BUILD / "cmake-build"
    if args.rebuild and cmake_build.exists():
        shutil.rmtree(cmake_build)
    cmake = [
        "cmake", "-S", str(LINUX), "-B", str(cmake_build), "-G", "Ninja",
        f"-DLIFTED_DIR={d}",
        f"-DRA3_LIFTED_OPT={args.opt}",
        f"-DRA3_LINKER={args.linker}",
        "-DRA3_CCACHE=ON",
    ]
    run(cmake)
    env = os.environ.copy()
    env["CCACHE_DIR"] = str(CCACHE_DIR)
    env.setdefault("CCACHE_MAXSIZE", "20G")
    run(["ninja", "-C", str(cmake_build), "-j", str(args.jobs), "ra3native113"], env=env)
    exe = cmake_build / "ra3native113"
    log(f"built {exe} ({exe.stat().st_size / 1e6:.1f} MB)")


def cmd_run(args: argparse.Namespace) -> None:
    exe = BUILD / "cmake-build/ra3native113"
    if not exe.exists():
        raise SystemExit("ra3native113 is not built; run: python3 linux/dev.py build")
    os.execv(str(exe), [str(exe), *args.extra])


def cmd_all(args: argparse.Namespace) -> None:
    ns = argparse.Namespace(**vars(args))
    cmd_setup(ns)
    cmd_lift(ns)
    ns.opt = args.opt
    ns.rebuild = False
    cmd_build(ns)


def cmd_status(args: argparse.Namespace) -> None:
    log(f"root:  {CACHE_ROOT}")
    log(f"tools: {BUILD / 'tools'}")
    for v in VERSIONS:
        stamp = lifted_dir(v) / ".stamp.json"
        if stamp.exists():
            info = json.loads(stamp.read_text())
            log(f"{v}: lifted {info.get('files')} files from {info.get('exe')} sha {info.get('exe_sha256', '')[:16]}...")
        else:
            log(f"{v}: not lifted")
    exe = BUILD / "cmake-build/ra3native113"
    log(f"binary: {exe if exe.exists() else 'not built'}")


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("setup", help="build Capstone, the lift tools and steam_ifaces.inc")
    s.add_argument("--force", action="store_true")
    s.set_defaults(func=cmd_setup)

    l = sub.add_parser("lift", help="analyze and lift the game executable")
    l.add_argument("--version", choices=list(VERSIONS), default="1.13")
    l.add_argument("--game", help="game folder or .game file")
    l.add_argument("--chunks", type=int, default=96)
    l.add_argument("--force", action="store_true")
    l.set_defaults(func=cmd_lift)

    b = sub.add_parser("build", help="build ra3native113")
    b.add_argument("--version", choices=list(VERSIONS), default="1.13")
    b.add_argument("--opt", default="-O1", choices=["-O0", "-O1", "-O2"], help="optimisation of the lifted sources")
    b.add_argument("--jobs", type=int, default=min(os.cpu_count() or 4, 10))
    b.add_argument("--linker", default="lld")
    b.add_argument("--rebuild", action="store_true")
    b.set_defaults(func=cmd_build)

    r = sub.add_parser("run", help="run the game (pass game args after --)", add_help=False)
    r.add_argument("extra", nargs=argparse.REMAINDER)
    r.set_defaults(func=cmd_run)

    a = sub.add_parser("all", help="setup + lift + build")
    a.add_argument("--version", choices=list(VERSIONS), default="1.13")
    a.add_argument("--game")
    a.add_argument("--chunks", type=int, default=96)
    a.add_argument("--force", action="store_true")
    a.add_argument("--opt", default="-O1", choices=["-O0", "-O1", "-O2"])
    a.add_argument("--jobs", type=int, default=min(os.cpu_count() or 4, 10))
    a.add_argument("--linker", default="lld")
    a.set_defaults(func=cmd_all)

    st = sub.add_parser("status", help="show cache and lift state")
    st.set_defaults(func=cmd_status)

    args = p.parse_args()
    if args.cmd == "run":
        if args.extra and args.extra[0] == "--":
            args.extra = args.extra[1:]
    args.func(args)


if __name__ == "__main__":
    main()
