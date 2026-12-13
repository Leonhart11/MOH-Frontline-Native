"""Build mohf_native.exe on Windows with the kit's own clang and Python: the recompiled game (the generated
chunks and the kit's enhancement hooks, compiled straight into the exe, no DLL) plus the native host.
usage: <build>\\tools\\python\\python.exe build_native.py [build folder]
Objects are kept in <build>\\native_obj, so later builds only recompile what changed."""
import os, sys, glob, hashlib, subprocess, concurrent.futures, time

here = os.path.dirname(os.path.abspath(__file__))
build = sys.argv[1] if len(sys.argv) > 1 else r"E:\Recomps\MOHFrontline-Recomp-v0.2.4-windows-x64\build\MOHFrontline-Recomp"
B = os.path.join(build, "build")
clang = os.path.join(build, "tools", "llvm-mingw", "bin", "clang.exe")
py = sys.executable
# MOHF_PGO_GEN=1: an instrumented build for a fresh profile (claude_pgo.cmd), in its own object folder and exe
pgo_gen = os.environ.get("MOHF_PGO_GEN") == "1"
objdir = os.path.join(build, "native_obj_pgogen" if pgo_gen else "native_obj")
os.makedirs(objdir, exist_ok=True)
if not os.path.exists(clang):
    sys.exit("no clang at " + clang)

tables = os.path.join(objdir, "module_tables.inc")
if not os.path.exists(tables):
    subprocess.run([py, "-I", os.path.join(B, "mod", "gen_module_tables.py"), os.path.join(B, "generated", "generated.h"),
                    os.path.join(B, "generated", "generated_smc.txt"), os.path.join(B, "generated", "main.dol"), tables], check=True)

common = ["-std=gnu11", "-w", '-DDOLRECOMP_CPU_HEADER="core/cpu.h"', '-DMODULE_GAME_ID="GMFE69"', "-DgGMFE69_recomp_EXPORTS",
          "-I" + os.path.join(B, "generated"), "-I" + os.path.join(B, "gx", "include"), "-I" + os.path.join(B, "abi"),
          "-I" + objdir, "-I" + os.path.join(here, "host"), "-I" + os.path.join(B, "generated", "chunks")]
# the kit's mod code from this repository (kit/module-src/mod, the source of the build folder's copy), so changes
# made here (e.g. the settings setters the native settings screen uses) are built without rebuilding the kit
MOD = os.path.join(here, "..", "kit", "module-src", "mod")
if not os.path.exists(os.path.join(MOD, "mohf_settings.c")): MOD = os.path.join(B, "mod")
# the native host's own hooks (inject_native.txt) go into copies of the chunks; unchanged copies keep their dates
nchunks = os.path.join(objdir, "chunks"); os.makedirs(nchunks, exist_ok=True)
subprocess.run([py, "-I", os.path.join(here, "apply_inject.py"), os.path.join(B, "generated", "chunks"), nchunks,
                os.path.join(here, "inject_native.txt")], check=True, stdout=subprocess.DEVNULL)
game = sorted(glob.glob(os.path.join(nchunks, "*.c"))) + \
       [os.path.join(B, "gx", "src", "core", f) for f in os.listdir(os.path.join(B, "gx", "src", "core")) if f.endswith(".c")] + \
       [os.path.join(MOD, f) for f in ("module_export.c", "mohf_mouse.c", "mohf_prof.c", "mohf_frame.c", "mohf_settings.c", "mohf_music.c")
        if os.path.exists(os.path.join(MOD, f))]
host = [os.path.join(here, "host", f) for f in ("main.c", "net.c", "interp.c", "gxfifo.c", "ax.c", "plat_win32.c", "menu.c", "input_win32.c", "gxthread.c", "prompts.c")] + [os.path.join(here, "gx", f) for f in ("gx_render.c", "glq.c", "gx_hle.c")]
deps = glob.glob(os.path.join(here, "host", "*.h")) + glob.glob(os.path.join(here, "host", "*.inc")) + glob.glob(os.path.join(here, "gx", "*"))

# The online version check (net.c build_id): both players must run the same game code, but everyone compiles their own copy,
# so the exe files differ. This hashes what goes into the program instead: the processed chunks, the mod and host sources
# and the options that can change a result. Not in it: folder names, the profile (it only moves code around), line endings.
version = open(os.path.join(here, "version.txt")).read().strip()
def write_build_id():
    h = hashlib.sha256()
    def add(name, data): h.update(("%s %d\n" % (name, len(data))).encode()); h.update(data)
    heads = [os.path.join(objdir, "generated.h"), tables]
    for d in (os.path.join(B, "gx", "include"), os.path.join(B, "gx", "src", "core"), os.path.join(B, "abi"), MOD):
        for r, _, fs in os.walk(d): heads += [os.path.join(r, f) for f in fs if f.endswith((".h", ".inc"))]
    for p in sorted(set(game + host + deps + [p for p in heads if os.path.exists(p)]), key=lambda p: (os.path.basename(p), p.replace(os.sep, "/").split("/")[-2])):
        if not p.endswith((".c", ".h", ".inc")) or os.path.basename(p) == "build_id.h": continue
        add(os.path.basename(p), open(p, "rb").read().replace(b"\r\n", b"\n"))
    add("options", " ".join([version, game_opt, os.environ.get("MOHF_MARCH", ""), "lto" if lto else ""]).encode())
    add("compiler", subprocess.run([clang, "-dumpversion"], capture_output=True, text=True).stdout.strip().encode())
    text = '/* written by build_native.py */\n#define MOHF_VERSION "%s"\n#define MOHF_BUILD_ID 0x%sull\n' % (version, h.hexdigest()[:16])
    p = os.path.join(objdir, "build_id.h")
    if not os.path.exists(p) or open(p).read() != text: open(p, "w").write(text)
    return h.hexdigest()[:16]

def obj_of(src):
    return os.path.join(objdir, os.path.basename(os.path.dirname(src)) + "_" + os.path.basename(src)[:-2] + ".o")
def fresh(src, is_host):
    o = obj_of(src)
    newest = max([os.path.getmtime(src)] + ([os.path.getmtime(d) for d in deps] if is_host else []) +
                 ([os.path.getmtime(os.path.join(objdir, "build_id.h"))] if os.path.basename(src) == "net.c" else []))
    return os.path.exists(o) and os.path.getmtime(o) >= newest
def build_one(args):
    src, opt, is_host = args
    o = obj_of(src)
    r = subprocess.run([clang, opt, *([] if is_host else pgo), *common, "-c", src, "-o", o], capture_output=True, text=True)
    return o, (r.stderr if r.returncode else None)

# the game code as the kit builds it: -O3 with the kit's profile (PGO), so hot paths are laid out the same
prof = os.path.normpath(os.path.join(build, "..", "..", "kit", "profile", "merged.profdata"))
# a profile measured on this native build (claude_pgo.cmd writes it) is used instead of the kit's, which was measured
# on the chunks before the native post-processing and no longer fits them
native_prof = os.path.join(build, "native_pgo.profdata")
if not os.path.exists(native_prof): native_prof = os.path.join(here, "native_pgo.profdata")   # the one a release carries
if os.path.exists(native_prof): prof = native_prof
game_opt = "-O3"
pgo = ["-fprofile-use=" + prof.replace("\\", "/"), "-Wno-profile-instr-unprofiled", "-Wno-profile-instr-out-of-date"] if os.path.exists(prof) else []
# the kit's profile was made from the chunks before the native post-processing: measured on the game thread it now costs
# about 6% (160 -> 150 ms a second in play), so it is left out unless MOHF_PGO=1. MOHF_MARCH=<-march value> targets newer
# CPUs (x86-64-v2 measured no faster); MOHF_GAME_OPT overrides -O3.
if os.environ.get("MOHF_PGO") != "1" and not (prof == native_prof and os.environ.get("MOHF_PGO") != "0"): pgo = []
if pgo_gen: pgo = ["-fprofile-instr-generate"]
if os.environ.get("MOHF_GAME_OPT"): game_opt = os.environ["MOHF_GAME_OPT"]
if os.environ.get("MOHF_MARCH"): common = common + ["-march=" + os.environ["MOHF_MARCH"]]
# MOHF_LTO=1: ThinLTO across the whole program, so small game functions in other chunk files (and the host's fast paths)
# can be inlined into their callers. The link then takes a few minutes. Measure with claude_bench.cmd before keeping it.
lto = ["-flto=thin"] if os.environ.get("MOHF_LTO") == "1" else []
common = common + lto
stamp = os.path.join(objdir, "flags.txt"); flags = " ".join([game_opt] + pgo + common)
# (a new release unpacked into another folder must not recompile everything: the profile by its contents, this folder by name)
if pgo and not pgo_gen: flags = flags.replace(prof.replace(os.sep, "/"), hashlib.sha256(open(prof, "rb").read()).hexdigest()[:16])
flags = flags.replace(here, "<native>")
if not os.path.exists(stamp) or open(stamp, encoding="utf8", errors="replace").read() != flags:
    for o in glob.glob(os.path.join(objdir, "*.o")): os.remove(o)
    open(stamp, "w", encoding="utf8").write(flags)
print("game code: %s%s" % (game_opt, " instrumented for a profile" if pgo_gen else (" with the profile " + prof) if pgo else " (no profile)"), flush=True)
print("version %s, online id %s" % (version, write_build_id()), flush=True)
jobs = [(s, game_opt, False) for s in game] + [(s, "-O2", True) for s in host]
start = time.time(); objs = [obj_of(s) for s, _, _ in jobs]
todo = [j for j in jobs if not fresh(j[0], j[2])]; size = {j[0]: os.path.getsize(j[0]) for j in todo}
done = len(jobs) - len(todo); bytes_all = sum(size.values()); bytes_done = 0; shown = start
print("compiling %d files (only changed ones; the first build takes several minutes)" % len(jobs), flush=True)
with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 4) as pool:
    work = {pool.submit(build_one, j): j[0] for j in todo}
    for f in concurrent.futures.as_completed(work):
        o, err = f.result()
        if err:
            pool.shutdown(wait=False, cancel_futures=True)
            sys.exit("compile failed for %s:\n%s" % (o, err[-4000:]))
        done += 1; bytes_done += size[work[f]]; now = time.time()
        if now - shown >= 2 or done == len(jobs):      # "left": the seconds still to go, once there is enough to tell
            left = "  left %.0f" % ((now - start) * (bytes_all - bytes_done) / bytes_done) if now - start >= 8 else ""
            shown = now; print("  %d/%d  %.0fs%s" % (done, len(jobs), now - start, left), flush=True)
rsp = os.path.join(objdir, "link.rsp")
open(rsp, "w", encoding="utf8").write("\n".join('"%s"' % o.replace("\\", "/") for o in objs) + "\n")
out = os.path.join(build, "mohf_native_pgogen.exe" if pgo_gen else "mohf_native.exe")
# a window program: no console opens beside the game (MOHF_CONSOLE=1 builds one that has it)
r = subprocess.run([clang, *lto, *(["-fprofile-instr-generate"] if pgo_gen else []), "-O3" if lto else "-O2", "-o", out, "@" + rsp, "-luser32", "-lgdi32", "-lwinmm", "-lws2_32", "-lole32", "-lopengl32", "-ldinput8", "-ldxguid", "-lcomctl32", *([] if os.environ.get("MOHF_CONSOLE") == "1" else ["-mwindows"])])
if r.returncode: sys.exit("link failed")
print("built %s in %.0fs" % (out, time.time() - start))
