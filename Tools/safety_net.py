"""The clean-up's safety net: run the checks and say whether anything changed.

  python Tools/safety_net.py --save          record what the game says now (the baseline)
  python Tools/safety_net.py                 run again and list every line that differs
  python Tools/safety_net.py --all           Cape Town and London too (Monaco alone otherwise)
  python Tools/safety_net.py london          one city by name (monaco, capetown, london)

Per city: one headless run with --drivecheck (every log line the game prints, timings stripped, sorted,
since workers print in any order) and one with --dumproads (the solved roads, as a hash). The baseline
is kept in Saved/SafetyNet. A clean-up step must leave all of it the same.
"""
import hashlib, os, re, subprocess, sys, time

GODOT = r"C:\Users\User\Downloads\Godot_v4.7.2-stable_win64.exe\Godot_v4.7.2-stable_win64_console.exe"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEEP = os.path.join(ROOT, "Saved", "SafetyNet")
CITIES = {"monaco": ("43.7390", "7.4276"), "capetown": ("-33.9206", "18.4182"), "london": ("51.5074", "-0.1278")}
TIMING = re.compile(r"\b[0-9.]+ ?(ms|s)\b(?! of)|scan_[0-9_]+piece")


def fresh():
    """Road solves stored in the last day are removed, so every run solves afresh (one read back from the store is rounded,
    and differs a hair). Never GEODRIVE_NOSTORE: that solve is stopped by the clock, and differs run to run"""
    store = os.path.join(os.environ["LOCALAPPDATA"], "Geodrive", "Cache", "roads")
    built = time.time() - 86400.0   # (the last day's: a rebuild that leaves the solver's files alone keeps its store's name)
    for name in os.listdir(store) if os.path.isdir(store) else []:
        if name.endswith(".roadbin") and os.path.getmtime(os.path.join(store, name)) >= built:
            os.remove(os.path.join(store, name))


def run(lat, lon, *more):
    fresh()
    out = subprocess.run([GODOT, "--headless", "--fixed-fps", "60", "--path", os.path.join(ROOT, "Godot"), "--",
                          "--lat=" + lat, "--lon=" + lon, *more], capture_output=True, text=True, errors="replace")
    return out.stdout


def lines(city):
    lat, lon = CITIES[city]
    log = run(lat, lon, "--drivecheck")
    kept = sorted(TIMING.sub("T", l) for l in log.splitlines()
                  if l.startswith("Geodrive: [") and "[Timing]" not in l and "build steps" not in l and "[BuildingOverlap]" not in l and "[BuildingFlicker]" not in l)
    dump = os.path.join(KEEP, city + "_roads.json")
    if os.path.exists(dump):
        os.remove(dump)
    run(lat, lon, "--dumproads=" + dump.replace("\\", "/"))
    digest = hashlib.md5(open(dump, "rb").read()).hexdigest() if os.path.exists(dump) else "no dump written"
    scan = re.search(r"every fault written to (\S+\.csv)", log)
    if scan and os.path.exists(scan.group(1)):
        kept.append("every fault, as listed: " + hashlib.md5(open(scan.group(1), "rb").read()).hexdigest())
    drive = next((l for l in log.splitlines() if "[Drive]" in l and "drivable" in l), "no [Drive] line")
    kept.append("roads as solved: " + digest)
    return kept, drive


def main():
    os.makedirs(KEEP, exist_ok=True)
    save = "--save" in sys.argv
    changed = False
    named = [c for c in CITIES if c in sys.argv]
    for city in (CITIES if "--all" in sys.argv else named or ["monaco"]):
        now, drive = lines(city)
        path = os.path.join(KEEP, city + ".txt")
        print("%s: %s" % (city, drive.replace("Geodrive: [Drive] ", "")))
        if save or not os.path.exists(path):
            open(path, "w", encoding="utf-8").write("\n".join(now) + "\n")
            print("  baseline saved (%d lines)" % len(now))
            continue
        was = open(path, encoding="utf-8").read().splitlines()
        gone, new = sorted(set(was) - set(now)), sorted(set(now) - set(was))
        if not gone and not new:
            print("  the same (%d lines)" % len(now))
            continue
        changed = True
        print("  CHANGED: %d lines gone, %d new" % (len(gone), len(new)))
        for l in gone[:40]:
            print("  - " + l[:300])
        for l in new[:40]:
            print("  + " + l[:300])
    sys.exit(1 if changed else 0)


main()
