#!/usr/bin/env python3
"""FH4 Mod Platform build + package. Usage: build.py [version]
Compiles platform + mods with llvm-mingw, verifies exports, packages
fh4-ui/fh4-modplatform-<version>.zip in the established layout."""
import os, re, shutil, subprocess, sys, zipfile
import xml.etree.ElementTree as ET

VERSION = sys.argv[1] if len(sys.argv) > 1 else "5.0.0"
ROOT = os.path.expanduser("~/workspace/fh4-modplatform")
UI = os.path.expanduser("~/workspace/fh4-ui")
BIN = os.path.expanduser(
    "~/workspace/tools/llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64/bin")
CXX = f"{BIN}/x86_64-w64-mingw32-clang++"
OBJDUMP = f"{BIN}/x86_64-w64-mingw32-objdump"
DLLTOOL = f"{BIN}/x86_64-w64-mingw32-dlltool"
OUT = "/tmp/fh4-build"

# 5.1.5: hardcoded version strings must match the VERSION argument,
# or the build fails before compiling anything. Historical comments
# (e.g. "5.1.4: ...") are not version strings and are not checked.
def _check_version_strings():
    checks = [
        ("src/platform.cpp", [
            r"FH4 Mod Platform ([\d.]+) loaded as dinput8\.dll",
            r"FH4 Mod Platform ([\d.]+) session start",
            r'FH4PlatformVersion\(\)\{ return "([\d.]+)"',
            r"modscommand service ([\d.]+) \(platform-owned",
            r"liverymod=1\.0\.0\\nmodscommand=([\d.]+)\\n",
        ]),
        ("src/modscommand.cpp", [
            r'FH4PlatformRegister\("Mods Page","([\d.]+)"\)',
            r'stub ([\d.]+): page logic',
        ]),
        ("src/fh4_platform_api.h", [
            r"FH4 Mod Platform API \(([\d.]+), API version",
            r'FH4PlatformVersion\(\);\s+// e\.g\. "([\d.]+)"',
        ]),
    ]
    bad = []
    for rel, pats in checks:
        text = open(f"{ROOT}/{rel}").read()
        for pat in pats:
            m = re.search(pat, text)
            if not m:
                bad.append(f"{rel}: pattern not found: {pat}")
            elif m.group(1) != VERSION:
                bad.append(f"{rel}: hardcoded {m.group(1)} != VERSION {VERSION} ({pat})")
    assert not bad, "version string mismatch:\n" + "\n".join(bad)
    print("version strings verified:", VERSION)
_check_version_strings()

shutil.rmtree(OUT, ignore_errors=True)
os.makedirs(f"{OUT}/fh4-mods")

def run(cmd):
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)

# Platform (dinput8 proxy). --export-all-symbols: API exports follow the
# 6 proxy exports; ordinals are not part of the API, names are.
run([CXX, "-O2", "-shared", "-static", "-Wl,--export-all-symbols",
     "-Wl,--no-insert-timestamp", "-o", f"{OUT}/dinput8.dll",
     f"{ROOT}/src/platform.cpp", f"{ROOT}/src/dualsense_platform.cpp",
     f"{ROOT}/src/dinput8_platform.def",
     "-lxinput", "-lwinhttp", "-lsetupapi", "-lhid", "-lole32", "-lwinmm"])

# Import library for mods, generated from the API header declarations.
header = open(f"{ROOT}/src/fh4_platform_api.h").read()
exports = sorted(set(re.findall(r"\b(FH4Platform\w+)\s*\(", header)))
with open(f"{OUT}/dinput8.def", "w") as f:
    f.write("LIBRARY dinput8\nEXPORTS\n" + "\n".join(exports) + "\n")
run([DLLTOOL, "-d", f"{OUT}/dinput8.def", "-l", f"{OUT}/libdinput8.a"])
print("API exports:", len(exports))

MODS = ["modscommand", "autoshow", "liverymod", "probe", "sellcar", "fitmentplus"]
for mod in MODS:
    run([CXX, "-O2", "-shared", "-static", "-Wl,--export-all-symbols",
         "-Wl,--no-insert-timestamp", "-o", f"{OUT}/fh4-mods/{mod}.dll",
         f"{ROOT}/src/{mod}.cpp", f"-L{OUT}", "-ldinput8"])

run([CXX, "-O2", "-static", "-Wl,--no-insert-timestamp",
     "-o", f"{OUT}/fh4-mods/fh4mod.exe", f"{ROOT}/tools/fh4mod.cpp"])

# Verify platform exports cover the header.
dump = subprocess.run([OBJDUMP, "-p", f"{OUT}/dinput8.dll"],
                      capture_output=True, text=True, check=True).stdout
missing = [e for e in exports if e not in dump]
assert not missing, f"missing exports: {missing}"
print("exports verified:", len(exports))

# Package: start from previous zip layout (mediapc/stateflow/docs),
# replace binaries, docs, header, mods.ini version, OLVASSEL.
# Base must be a version zip only: a -source.zip sorts after .zip and
# would silently become the base layout (caught 5.0.4).
prev = sorted([f for f in os.listdir(UI)
               if re.fullmatch(r"fh4-modplatform-\d+\.\d+\.\d+\.zip", f)
               and f != f"fh4-modplatform-{VERSION}.zip"],
              key=lambda f: [int(x) for x in re.findall(r"\d+", f)])[-1]
print("base package:", prev)
stage = f"{OUT}/stage"
with zipfile.ZipFile(f"{UI}/{prev}") as z:
    z.extractall(stage)
shutil.copy(f"{OUT}/dinput8.dll", f"{stage}/dinput8.dll")
for mod in MODS:
    shutil.copy(f"{OUT}/fh4-mods/{mod}.dll", f"{stage}/fh4-mods/{mod}.dll")
shutil.copy(f"{OUT}/fh4-mods/fh4mod.exe", f"{stage}/fh4-mods/fh4mod.exe")
os.makedirs(f"{stage}/docs", exist_ok=True)
for doc in os.listdir(f"{ROOT}/docs"):
    shutil.copy(f"{ROOT}/docs/{doc}", f"{stage}/docs/{doc}")
shutil.copy(f"{ROOT}/src/fh4_platform_api.h", f"{stage}/docs/fh4_platform_api.h")
shutil.copy(f"{ROOT}/src/fh4_log.h", f"{stage}/docs/fh4_log.h")
# 5.1.5: do NOT ship fh4-mods/mods.ini. Extracting must preserve the
# user's toggles; the platform writes shipped defaults only when
# mods.ini is missing and merges otherwise (ensure_mods_ini in
# DllMain). Ship mods.ini.default with the same default content for
# reference/manual restore. Explicitly delete any mods.ini inherited
# from the base zip layout.
_stage_ini = f"{stage}/fh4-mods/mods.ini"
if os.path.exists(_stage_ini):
    os.remove(_stage_ini)
    print("removed inherited stage fh4-mods/mods.ini (toggles preserved)")
assert not os.path.exists(_stage_ini)
# Default content must match ensure_mods_ini() in platform.cpp.
# 5.1.9: Power Unit moved to HUD & Gameplay under Units (no Mods
# [rows] declaration); Sell Price Percent slider stays.
default_ini = (
    "[mods]\n"
    "autoshow=1\n"
    "modscommand=1\n"
    "liverymod=1\n"
    "probe=0\n"
    "sellcar=1\n"
    "fitmentplus=1\n"
    "[settings]\n"
    "autoshow_all=1\n"
    "liverymod_log=1\n"
    "probe_verbose=1\n"
    "updates_on_start=1\n"
    "modscommand_powerunits=0\n"
    "modscommand_speedunits=0\n"
    "modscommand_torqueunits=0\n"
    "sellcar_pricepercent=100\n"
    "[platform]\n"
    "ForceSolo=0\n"
    "[sellcar]\n"
    "Enabled=1\n"
    "[versions]\n"
    "autoshow=1.0.0\n"
    "fitmentplus=1.0.0\n"
    "sellcar=1.0.0\n"
    "liverymod=1.0.0\n"
    f"modscommand={VERSION}\n"
    "[rows]\n"
    "sellcar_pricepercent=Sell Price Percent|1|10|100|5\n"
)
assert "modscommand_powerunits=Power Unit" not in default_ini
assert "sellcar_pricepercent=Sell Price Percent|1|10|100|5" in default_ini
open(f"{stage}/fh4-mods/mods.ini.default", "w").write(default_ini)
open(f"{stage}/OLVASSEL.txt", "w").write(
    f"FH4 Mod Platform {VERSION}\n"
    "Csomagold ki felulirassal a jatek mappajaba.\n"
    "A fh4-mods/mods.ini nincs a csomagban, a mod kapcsolok megmaradnak. "
    "Alapertelmezes: fh4-mods/mods.ini.default; hianyzo mods.ini eseten "
    "a platform inditaskor megirja az alapot.\n"
    f"Teszt: a fh4-mods/platform.log elso nehany soraban {VERSION} legyen. "
    "Jatek indul, betolt, pause menu Mods csempe, INSTALLED MODS "
    "oldal feliratokkal, A = SETTINGS / MOD (bal/jobb ott nem kapcsol, "
    "Enabled a submenu tetejen van es rogton ki van jelolve, le/fel "
    "navigal a submenuben, bal/jobb allit), B vissza es a fokusznak "
    "vissza kell allnia arra a modra, ahonnan bementel, B ujra kilep. "
    "Power Unit NINCS a Mods oldalon: Settings > HUD & Gameplay, "
    "Units sor alatt Speed Unit (Default/km/h/mph), Power Unit (Default/hp/kW/PS), "
    "Torque Unit (Default/Nm/lb-ft) sorok vannak, es az aktualis ertek "
    "felirata is latszik (Default/km/h/mph stb.). Units Metric + Power Unit hp: "
    "garazsban hp, sebesseg km/h marad. DualSense: platform.ini [dualsense] "
    "alapbol InjectXInput=0; csatlakoztatott DualSense-nel a platform.logban "
    "dualsense: connect sor legyen, fh4mod dualsense.test pulzust ad. "
    "Sell Car alatt Sell Price "
    "Percent csuszka (10-100, alap 100). "
    "Kapcsolas utan B-vel kilepve RESTART REQUIRED kerdes jon "
    "(Yes = ujraindit, No = kilep az oldalrol, ujrainditas kesobb). "
    "All / Updates / About oldalak is nyiljanak meg a MODS fulrol. "
    "Sell Car, ride height valtozatlan. Spacer: vegyel es szerelj fel "
    "spacert elol-hatul, aztan restart utan is meg kell lennie "
    "(fitted + owned, 5.1.8 kis PartId-k). "
    "Restart Yes utan ellenorizd: a spacerek es a ride height "
    "ujrainditas utan is megvannak.\n"
    "F9 hot reloadot ebben a tesztben ne hasznalj (ismert korlat: "
    "a shutdown nelkuli modok callbackjei megmaradnak, de az "
    "interface regisztracio torlodik).\n"
    "Log: fh4-mods/platform.log es modscommand.log\n")
# XML sanity on shipped XAML/stateflow.
for base, _, files in os.walk(f"{stage}/mediapc"):
    for fn in files:
        if fn.endswith((".xaml", ".xml")):
            ET.parse(os.path.join(base, fn))
print("XML parse OK")
zip_path = f"{UI}/fh4-modplatform-{VERSION}.zip"
with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as z:
    for base, _, files in os.walk(stage):
        for fn in files:
            full = os.path.join(base, fn)
            z.write(full, os.path.relpath(full, stage))
with zipfile.ZipFile(zip_path) as z:
    bad = z.testzip()
    assert bad is None, bad
print("BUILD_OK", zip_path, os.path.getsize(zip_path), "bytes")
