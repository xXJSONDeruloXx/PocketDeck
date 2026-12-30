"""pack.py <out.ipa> <version>: puts the built program and its files into an app package.

LOCAL_SIGNED_STEAM: a folder of tools/prepare_steam.py. Its files are Valve's, so such a package is for one's own phone only."""
import os
import plistlib
import re
import sys
import zipfile

app, build = os.path.dirname(os.path.abspath(__file__)), os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build")
out, version = sys.argv[1:]
with open(os.path.join(app, "Info.plist"), "rb") as f:
    info = plistlib.load(f)
info["CFBundleShortVersionString"] = version
info["CFBundleVersion"] = os.environ.get("BUILD_NUMBER", "1")
files = [os.path.join(build, n) for n in ("DroidDeck", "app.dylib", "libMacShim.dylib")]
files += [os.path.join(app, n) for n in sorted(os.listdir(app)) if n.endswith(".png") or n in ("angle.metal", "unlock.js", "windows-pack.json", "DroidDeck Mobile Data.shortcut")]
files += [os.path.join(app, "..", n) for n in ("LICENSE", "NOTICE.md")]
steam = os.environ.get("LOCAL_SIGNED_STEAM")
if steam and os.environ.get("CI"):
    raise SystemExit("Steam's libraries are for personal builds only")
if steam:  # the app and these libraries have to agree on the names of what the app answers, or Steam never starts
    with open(os.path.join(app, "ValveLoad.m"), encoding="utf-8") as f:
        owned = "".join(re.findall(r'"([^"]*)"', f.read().split("owned[] =")[1].split(";")[0])).split()
    with open(os.path.join(steam, "steamclient.dylib"), "rb") as f:
        client = f.read()
    old = [n for n in owned if n[0].islower() and b"\0_%s\0" % n.encode() in client and b"_Z%s\0" % n[1:].encode() not in client]
    if old:
        raise SystemExit("Steam's libraries were prepared by an older app, prepare them again: " + " ".join(old))
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    def add(name, data, mode):
        entry = zipfile.ZipInfo("Payload/DroidDeck.app/" + name, (2026, 1, 1, 0, 0, 0))
        entry.create_system, entry.external_attr, entry.compress_type = 3, (0o100000 | mode) << 16, zipfile.ZIP_DEFLATED
        z.writestr(entry, data)
    add("Info.plist", plistlib.dumps(info, fmt=plistlib.FMT_BINARY), 0o644)
    with open(os.path.join(app, "..", "unlock", "Info.plist"), "rb") as f:
        helper = plistlib.load(f)
    helper.update({k: info[k] for k in ("CFBundleShortVersionString", "CFBundleVersion")})
    add("PlugIns/Unlock.appex/Info.plist", plistlib.dumps(helper, fmt=plistlib.FMT_BINARY), 0o644)
    with open(os.path.join(build, "UnlockHelper"), "rb") as f:
        add("PlugIns/Unlock.appex/Unlock", f.read(), 0o755)
    for name in sorted(os.listdir(steam)) if steam else []:
        with open(os.path.join(steam, name), "rb") as f:
            add("Frameworks/" + name if name.endswith(".dylib") else name, f.read(), 0o755 if name.endswith(".dylib") else 0o644)
    for path in files:
        with open(path, "rb") as f:
            add(os.path.basename(path), f.read(), 0o755 if path.endswith("DroidDeck") else 0o644)
print("%s: %.1f MB" % (out, os.path.getsize(out) / 1e6))
