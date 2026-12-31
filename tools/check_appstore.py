"""check_appstore.py <app.ipa>: fails when the App Store build has something of the unlock in it, or something that Apple refuses by itself.

It reads the finished package, so a file or a line that gets past the PUBLIC_ONLY of build.sh is found here. A development build
(DDDevelopment) may still have the ways in for tests, and says so."""
import plistlib
import re
import struct
import sys
import zipfile

# What the unlock is made of, by name. The words are looked for in every file of the package, in any case.
WORDS = [b"stikdebug", b"stikjit", b"clashmi", b"clash mi", b"loopback.yaml", b"enable-jit", b"remotepairing", b"iloader", b"livecontainer", b"jit26_", b"jit_region_",
         b"without jit", b"with jit", b"needs the unlock", b"unlockitself", b"vpnprofile", b"debugger.txt", b"close the debugger"]
# Functions that an app may not import
IMPORTS = {"_csops", "_ptrace", "_mach_memory_entry_ownership", "_pthread_jit_write_protect_np", "_bootstrap_look_up", "_bootstrap_check_in", "_task_for_pid", "_memorystatus_control",
           "_mach_vm_protect", "_mach_vm_region", "_mach_vm_remap", "___ulock_wait", "___ulock_wake"}
FILES = re.compile(r"(^|/)(PlugIns/|unlock\.js$|.*\.shortcut$|.*\.dylib$)")
ASK = struct.pack("<I", 0xD43E01A0)  # brk #0xf00d, the question to a debugger


def text(d):  # the code of a Mach-O file
    at = 32
    for _ in range(struct.unpack_from("<I", d, 16)[0]):
        kind, size = struct.unpack_from("<II", d, at)
        if kind == 0x19:
            for i in range(struct.unpack_from("<I", d, at + 64)[0]):
                s = at + 72 + 80 * i
                if d[s:s + 16].rstrip(b"\0") == b"__text":
                    length, offset = struct.unpack_from("<QI", d, s + 40)
                    yield d[offset:offset + length]
        at += size


def imports(d):
    at = 32
    for _ in range(struct.unpack_from("<I", d, 16)[0]):
        kind, size = struct.unpack_from("<II", d, at)
        if kind == 2:
            symbols, count, strings = struct.unpack_from("<III", d, at + 8)
            for i in range(count):
                name, what = struct.unpack_from("<IB", d, symbols + 16 * i)
                if what & 0xEF == 1:  # undefined and external
                    yield d[strings + name:d.index(b"\0", strings + name)].decode()
        at += size


def check(path):
    wrong = []
    with zipfile.ZipFile(path) as z:
        names = z.namelist()
        top = names[0].split("/")[1]
        info = plistlib.loads(z.read("Payload/%s/Info.plist" % top))
        if not info.get("DDStandalone"):
            wrong.append("this is not the App Store build")
        for key in ("LSApplicationQueriesSchemes", "NSBonjourServices"):
            if key in info:
                wrong.append("Info.plist: " + key)
        for name in names:
            short = name.split("/", 2)[2]
            if FILES.search(short):
                wrong.append("file: " + short)
            d = z.read(name)
            low = d.lower()
            wrong += ["%s: \"%s\"" % (short, w.decode()) for w in WORDS if w in low]
            if d[:4] != b"\xcf\xfa\xed\xfe":
                continue
            wrong += ["%s: imports %s" % (short, n) for n in sorted(set(imports(d)) & IMPORTS)]
            for code in text(d):
                at = code.find(ASK)
                while at >= 0 and at % 4:
                    at = code.find(ASK, at + 1)
                if at >= 0:
                    wrong.append(short + ": asks a debugger")
    return wrong, bool(info.get("DDDevelopment"))


if __name__ == "__main__":
    wrong, development = check(sys.argv[1])
    print("\n".join(wrong) or "nothing of the unlock is in it" + (" (development build: not for the App Store)" if development else ""))
    sys.exit(bool(wrong))
