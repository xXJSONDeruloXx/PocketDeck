"""pack.py [dev]: puts our part of Wine (ours.txt) into a zip. make.sh starts it, in the container.
By itself it makes the one that the app downloads: it goes into the release that app/windows-pack.json then names. dev: dev.zip, for dev.sh."""
from pathlib import Path
from kosmickrisp import receipt
import link_stamp
import hashlib, json, os, sys, zipfile

dev = sys.argv[1:] == ["dev"]
with open("/ours/ours.txt") as f:
    wanted = {n for line in f if line[0] != "#" for n in line.split()}
files = {"without.txt": "/ours/without.txt"}
for root, names in (("/madeira", ("arm64ec-windows", "aarch64-windows")),
                    ("/ours/out", ("arm64ec-windows", "aarch64-windows", "i386-windows", "compat", "libwindows.dylib", "libvulkan_kosmickrisp.dylib", "windows.state", "cacert.pem"))):
    for name in names:
        top = os.path.join(root, name)
        found = [top] if os.path.isfile(top) else [os.path.join(d, f) for d, _, fs in os.walk(top) for f in fs]
        for f in found:
            # the programs and driver libraries that inside.sh builds as ARM64EC go in by where they are: their names would take Madeira's 32-bit ones along
            if name.endswith("-windows") and os.path.basename(f) not in wanted and not (f.startswith("/ours/out/arm64ec-windows/") and f.endswith((".exe", ".sys"))):
                continue
            files[os.path.relpath(f, root)] = f
# A separate Docker volume can still contain the driver from before a patch change.
driver = Path("/ours/out") / receipt.driver
if not driver.is_file():
    raise SystemExit("Missing KosmicKrisp driver. Run bash wine/make.sh vulkan before pack.")
data = driver.read_bytes()
receipt.check(driver.parent, data)
verified = link_stamp.checked()
verified[receipt.driver] = data
files.update({name: driver.parent / name for name in verified})
to = "/to/dev.zip" if dev else "/to/windows.zip"
with zipfile.ZipFile(to, "w") as z:
    for name in sorted(files):
        content = verified[name] if name in verified else Path(files[name]).read_bytes()
        z.writestr(zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0)), content, zipfile.ZIP_DEFLATED, 1 if dev else 9)
    if dev:
        z.writestr("version", "dev")
if not dev:
    with open(to, "rb") as f:
        sha = hashlib.sha256(f.read()).hexdigest()
    name = "windows-" + sha[:12]
    pack = {"urls": ["https://github.com/xXJSONDeruloXx/PocketDeck/releases/download/%s/%s.zip" % (name, name),
                     "https://gitlab.com/api/v4/projects/droiddeck%%2FDroidDeck-iOS/packages/generic/release-files/%s/%s.zip" % (name, name)], "sha256": sha, "size": os.path.getsize(to)}
    os.replace(to, "/to/" + name + ".zip")
    with open("/app/windows-pack.json", "w", newline="\n") as f:
        f.write(json.dumps(pack, indent=1) + "\n")
    print(*pack["urls"], sep="\n")
print(len(files), "files,", sum(os.path.getsize(f) for f in files.values()) // 10**6, "MB unpacked")
