"""stage_standalone.py <to> <Proton's lib/wine> <our ARM64 files> <our ARM64EC files> <our i386 files> <others> <libwindows.dylib> <windows.state> <libvulkan_kosmickrisp.dylib>

Puts together what the app that needs no unlock has for Windows games. <to>/app goes into it (STANDALONE of app/pack.py): the code of all files for ARM64 as
libraries to be signed, and marks.json, see app/SignedFiles.h. <to>/windows holds our files as they were built, which the app downloads, as the usual one
does: virus scanners on PCs know few of Wine's files, and take an app away that brings them. Proton's come from Steam. A folder can be several, with commas
between them; of two files with one name the later one counts. <others> has cacert.pem, without.txt and the folder compat."""
import hashlib
import json
import pathlib
import shutil
import subprocess
import sys

SIGNED = pathlib.Path(__file__).parent.parent / "fexwasm/wine/signed.py"
to, proton = map(pathlib.Path, sys.argv[1:3])
arm64, arm64ec, i386 = ({f.name: f for d in a.split(",") for f in sorted(pathlib.Path(d).iterdir()) if f.is_file()} for a in sys.argv[3:6])
others, libwindows, state, vulkan = map(pathlib.Path, sys.argv[6:])
last, to = to, to.with_name(to.name + ".new")  # the last stage stays until this one is whole
if to.exists():
    shutil.rmtree(to)
(to / "app/Frameworks").mkdir(parents=True)
marks = {}


UNUSED = {"d3d12.dll", "d3d12core.dll", "madeira_d3d12.dll"}  # vkd3d-proton does Direct3D 12 here


def code(name, folders):
    """The library with the code of the files, given as {folder on the phone: files}. A name is in one folder only."""
    work = to / "work"
    work.mkdir()
    (work / "list").write_text("\n".join(str(f) for some in folders.values() for f in some))
    print(name, subprocess.run([sys.executable, str(SIGNED), "--marks", str(work), f"@{work / 'list'}"], check=True, stdout=subprocess.PIPE, text=True).stdout.strip())
    found = json.loads((work / "marks.json").read_text())
    for folder, some in folders.items():
        marks[folder] = {f.name: found[f.name] for f in some if f.name in found}
        missing = [f.name for f in some if f.name not in found and f.name not in UNUSED]
        if missing and folder.startswith("own/"):  # no program could use them
            raise SystemExit(f"no signed code for {', '.join(missing)}: see above")
    shutil.move(work / "code.dylib", to / "app/Frameworks" / (name + ".dylib"))
    shutil.rmtree(work)


def pack(folder, files):
    at = to / "windows" / folder
    at.mkdir(parents=True)
    for f in files:
        if hashlib.sha256(f.read_bytes()).digest() in valves:
            raise SystemExit(f"{f} is Valve's own, the phone has it from Steam")
        shutil.copyfile(f, at / f.name)


valves = {hashlib.sha256(f.read_bytes()).digest() for f in proton.rglob("*") if f.is_file()}
programs = {".dll", ".exe", ".drv", ".sys", ".acm", ".ax", ".cpl", ".ocx", ".com", ".ds", ".tlb", ".msstyles", ".vxd", ".mod16", ".dll16", ".drv16", ".exe16"}
code("proton", {"proton/" + d: [f for f in sorted((proton / d).iterdir()) if f.suffix in programs] for d in ("aarch64-windows", "icu/aarch64-windows")})
TWELVE = "vkd3d-proton/aarch64-windows"
code("direct3d12", {"proton/" + TWELVE: sorted((proton / TWELVE).glob("*.dll"))})
for name, folder, files in (("arm64", "aarch64-windows", arm64), ("arm64ec", "arm64ec-windows", arm64ec)):
    code(name, {"own/" + folder: list(files.values())})
    pack(folder, files.values())
pack("i386-windows", i386.values())
for n in ("cacert.pem", "without.txt"):
    shutil.copyfile(others / n, to / "windows" / n)
shutil.copytree(others / "compat", to / "windows/compat")
(to / "app/marks.json").write_text(json.dumps(marks, separators=(",", ":")))
shutil.copyfile(state, to / "app/windows.state")  # made with libwindows.dylib
for f in (libwindows, vulkan):
    shutil.copyfile(f, to / "app/Frameworks" / f.name)
for part in ("app", "windows"):
    print(part, sum(f.stat().st_size for f in (to / part).rglob("*") if f.is_file()) >> 20, "MB")
print({k: len(v) for k, v in marks.items()})
if last.exists():
    shutil.rmtree(last)
to.rename(last)
