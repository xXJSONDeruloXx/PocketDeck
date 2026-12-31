"""pack_standalone.py <stage/windows of stage_standalone.py> <folder> [address of the packages]

Makes the download of the app that needs no unlock: windows-signed-<hash>.zip and its windows-pack.json (WINDOWS_PACK of app/pack.py). It belongs to the
app/ of the same stage, whose marks.json says where the code of exactly these files is. The same files always give the same zip."""
import hashlib
import json
import pathlib
import sys
import zipfile

stage, out = map(pathlib.Path, sys.argv[1:3])
base = sys.argv[3] if len(sys.argv) > 3 else "https://gitlab.com/api/v4/projects/droiddeck%2FDroidDeck-iOS/packages/generic/release-files"
files = sorted(f for f in stage.rglob("*") if f.is_file() and f != stage / "version")
if stage / "aarch64-windows/ntdll.dll" not in files:
    raise SystemExit(f"{stage} has no Wine")
new = out / "new.zip"
with zipfile.ZipFile(new, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for f in files:
        entry = zipfile.ZipInfo(f.relative_to(stage).as_posix(), (2026, 1, 1, 0, 0, 0))
        entry.create_system, entry.external_attr, entry.compress_type = 3, 0o100644 << 16, zipfile.ZIP_DEFLATED
        z.writestr(entry, f.read_bytes())
data = new.read_bytes()
digest = hashlib.sha256(data).hexdigest()
name = "windows-signed-" + digest[:12]
new.replace(out / (name + ".zip"))
(out / "windows-pack.json").write_text(json.dumps({"urls": [f"{base}/{name}/{name}.zip"], "sha256": digest, "size": len(data)}, indent=1) + "\n")
print(name, len(files), "files,", len(data), "bytes")
