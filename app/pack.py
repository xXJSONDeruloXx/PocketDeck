"""pack.py <out.ipa> <version>: puts the built program and its files into an app package.

LOCAL_SIGNED_STEAM: a folder of tools/prepare_steam.py. Its files are Valve's, so such a package is for one's own phone only.
STANDALONE: a folder of tools/stage_standalone.py. The app then needs no unlock and brings the code for Windows games. Their files are
a download like the usual ones (WINDOWS_PACK, a windows-pack.json for them), and of Steam it has the list of the packages to download (STEAM_PACKAGES, a steam-packages.json of tools/pin_steam.py). DEVELOPMENT=1 keeps the ways in for tests."""
import hashlib
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

app, build = os.path.dirname(os.path.abspath(__file__)), os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build")
out, version = sys.argv[1:]
with open(os.path.join(app, "Info.plist"), "rb") as f:
    info = plistlib.load(f)
info["CFBundleShortVersionString"] = version
info["CFBundleVersion"] = os.environ.get("BUILD_NUMBER", "1")
title = os.environ.get("APP_NAME") or info["CFBundleName"]
program = re.sub(r"[^A-Za-z0-9]", "", title)
info.update({"CFBundleName": title, "CFBundleDisplayName": title, "CFBundleExecutable": program,
             "CFBundleIdentifier": os.environ.get("BUNDLE_ID") or info["CFBundleIdentifier"]})
standalone = os.environ.get("STANDALONE")
if standalone and not os.environ.get("BUNDLE_ID"):  # the usual app keeps the id of its first releases, so that an update finds its files
    info["CFBundleIdentifier"] = "io.github.xxjsonderuloxx.pocketdeck"
if standalone:
    if not os.environ.get("WINDOWS_PACK"):
        raise SystemExit("STANDALONE needs WINDOWS_PACK from the same stage (tools/pack_standalone.py)")
    with open(os.environ["WINDOWS_PACK"], "rb") as f:
        windows_pack = f.read()
    if not os.environ.get("STEAM_PACKAGES"):
        raise SystemExit("STANDALONE needs STEAM_PACKAGES from tools/pin_steam.py")
    with open(os.environ["STEAM_PACKAGES"], "rb") as f:
        packages = f.read()
    steam_build = json.loads(packages)["version"].encode()
    # os.walk silently skips a missing stage or a linked Frameworks directory.
    libraries = ("arm64", "arm64ec", "proton", "direct3d12", "libwindows", "libvulkan_kosmickrisp")
    if os.path.islink(os.path.join(standalone, "Frameworks")):
        raise SystemExit("STANDALONE must include a Frameworks directory, not a symlink")
    for name in ["marks.json", "windows.state"] + ["Frameworks/" + lib + ".dylib" for lib in libraries]:
        path = os.path.join(standalone, name)
        if not os.path.isfile(path) or not os.path.getsize(path):
            raise SystemExit("Missing or empty STANDALONE input: " + path)
    wanted = json.loads(windows_pack)
    zip_path, windows_zip = os.path.join(os.path.dirname(os.environ["WINDOWS_PACK"]), wanted["urls"][0].rsplit("/", 1)[1]), None
    if os.path.isfile(zip_path):
        with open(zip_path, "rb") as f:
            windows_zip = f.read()
        if hashlib.sha256(windows_zip).hexdigest() != wanted["sha256"]:
            raise SystemExit("Not the zip that WINDOWS_PACK names: " + zip_path)
    elif not os.environ.get("DEVELOPMENT"):  # a development build may download it, which makes it smaller to install
        raise SystemExit("The App Store build brings the Windows files: missing " + zip_path)
    info["DDStandalone"] = True
    if os.environ.get("DEVELOPMENT"):
        info["DDDevelopment"] = True
    for key in ("LSApplicationQueriesSchemes", "NSBonjourServices", "CFBundleURLTypes"):  # only for unlocking
        info.pop(key, None)
    info["NSLocalNetworkUsageDescription"] = "Steam looks for other Steam devices on this network."
    if shutil.which("xcrun"):  # with Xcode: the icon as the App Store wants it, and what the app was built with
        def said(*command):
            return subprocess.run(command, check=True, capture_output=True, text=True).stdout.strip()
        assets = tempfile.mkdtemp(dir=build)
        said("xcrun", "actool", os.path.join(app, "Assets.xcassets"), "--compile", assets, "--platform", "iphoneos", "--app-icon", "AppIcon",
             "--minimum-deployment-target", info["MinimumOSVersion"], "--target-device", "iphone", "--target-device", "ipad",
             "--output-partial-info-plist", os.path.join(assets, "icon.plist"))
        with open(os.path.join(assets, "icon.plist"), "rb") as f:
            info.update(plistlib.load(f))
        sdk, sdk_build = (said("xcrun", "--sdk", "iphoneos", "--show-sdk-" + n) for n in ("version", "build-version"))
        xcode = said("xcodebuild", "-version").split()  # Xcode 27.3 Build version 27C47
        major, minor, patch = (xcode[1].split(".") + ["0", "0"])[:3]
        info.update({"DTPlatformName": "iphoneos", "DTPlatformVersion": sdk, "DTPlatformBuild": sdk_build, "DTSDKName": "iphoneos" + sdk, "DTSDKBuild": sdk_build,
                     "DTXcode": major.zfill(2) + minor + patch, "DTXcodeBuild": xcode[-1], "DTCompiler": "com.apple.compilers.llvm.clang.1_0",
                     "BuildMachineOSBuild": said("sw_vers", "-buildVersion")})
files = [os.path.join(build, n) for n in (("PocketDeck",) if standalone else ("PocketDeck", "app.dylib", "libMacShim.dylib"))]
files += [os.path.join(app, n) for n in sorted(os.listdir(app)) if n.endswith(".png") or n in ("angle.metal", "unlock.js", "windows-pack.json", "DroidDeck Mobile Data.shortcut")]
files += [os.path.join(app, "..", n) for n in ("LICENSE", "NOTICE.md")]
if standalone:
    files = [f for f in files if os.path.basename(f) not in ("unlock.js", "windows-pack.json", "DroidDeck Mobile Data.shortcut", "angle.metal")]
    if "DTXcode" in info:
        files = [f for f in files if not os.path.basename(f).startswith("AppIcon")] + [os.path.join(assets, n) for n in sorted(os.listdir(assets)) if n != "icon.plist"]
steam = os.environ.get("LOCAL_SIGNED_STEAM")
if steam and standalone:
    raise SystemExit("The app that needs no unlock has no files of Valve's")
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
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=int(os.environ.get("LEVEL", "9"))) as z:
    def add(name, data, mode):
        entry = zipfile.ZipInfo("Payload/%s.app/%s" % (program, name), (2026, 1, 1, 0, 0, 0))
        entry.create_system, entry.external_attr, entry.compress_type = 3, (0o100000 | mode) << 16, zipfile.ZIP_DEFLATED
        z.writestr(entry, data)
    add("Info.plist", plistlib.dumps(info, fmt=plistlib.FMT_BINARY), 0o644)
    if standalone:
        add("steam-packages.json", packages, 0o644)
        # What the App Store asks of each app: nothing is collected, and why it uses the functions that could tell one phone from another
        reasons = {"FileTimestamp": ["C617.1", "3B52.1"], "SystemBootTime": ["35F9.1"], "DiskSpace": ["E174.1", "85F4.1"], "UserDefaults": ["CA92.1"]}
        add("PrivacyInfo.xcprivacy", plistlib.dumps({
            "NSPrivacyTracking": False, "NSPrivacyTrackingDomains": [], "NSPrivacyCollectedDataTypes": [],
            "NSPrivacyAccessedAPITypes": [{"NSPrivacyAccessedAPIType": "NSPrivacyAccessedAPICategory" + k, "NSPrivacyAccessedAPITypeReasons": v}
                                          for k, v in reasons.items()]}), 0o644)
        add("windows-pack.json", windows_pack, 0o644)
        if windows_zip:
            add("windows.zip", windows_zip, 0o644)
        add("steam-build.txt", steam_build, 0o644)
        def framework(path):  # the App Store takes a library only like this
            name = os.path.basename(path).removesuffix(".dylib")
            with open(path, "rb") as f:
                add("Frameworks/%s.framework/%s" % (name, name), f.read(), 0o755)
            add("Frameworks/%s.framework/Info.plist" % name, plistlib.dumps({
                "CFBundleDevelopmentRegion": "en", "CFBundleExecutable": name, "CFBundleIdentifier": info["CFBundleIdentifier"] + "." + name.replace("_", "-"),
                "CFBundleInfoDictionaryVersion": "6.0", "CFBundleName": name, "CFBundlePackageType": "FMWK", "CFBundleShortVersionString": version,
                "CFBundleVersion": info["CFBundleVersion"], "CFBundleSupportedPlatforms": ["iPhoneOS"], "MinimumOSVersion": info["MinimumOSVersion"]}, fmt=plistlib.FMT_BINARY), 0o644)
        for name in ("app", "libMacShim", "pieces"):
            framework(os.path.join(build, name + ".dylib"))
        for folder, _, names in sorted(os.walk(standalone)):
            for name in sorted(names):
                path = os.path.join(folder, name)
                if name.endswith(".dylib"):
                    framework(path)
                    continue
                with open(path, "rb") as f:
                    add(os.path.relpath(path, standalone).replace(os.sep, "/"), f.read(), 0o644)
    else:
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
            main = path == files[0]
            add(program if main else os.path.basename(path), f.read(), 0o755 if main else 0o644)
print("%s: %.1f MB" % (out, os.path.getsize(out) / 1e6))
