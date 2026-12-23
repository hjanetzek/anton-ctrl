#!/usr/bin/env python3
"""lv2bundle_test.py - the installed anton.lv2 bundle (cmake --install into a
temporary prefix), as a package carries it. No JACK.

- the files: anton.so, its own libanton.so.1, manifest.ttl, anton.ttl,
  presets.ttl, the shipped presets, zynthian's widget
  (zynthian_widget_anton.py) with anton_shm.py and anton_grid.py beside it;
- anton.so's RPATH is $ORIGIN alone and it needs libanton.so.1; loaded in a
  process without LD_LIBRARY_PATH it maps the bundle's libanton.so.1, not
  the system's (a system with an older anton-ctrl package has one);
- lilv on the manifests alone (as zynthian lists banks: no presets.ttl
  loaded): each bank's label, the plugin's zynthian widget
  (zyngui:widget, ui:binary in the bundle);
- the widget's modules found beside it (with uniwidgets 0.8 importable, e.g.
  PYTHONPATH=~/bastel/github/zynwidgets: the widget loaded from the bundle,
  its anton_shm and anton_grid the bundle's);
- build/lv2_harness on the installed bundle (--quick), LD_LIBRARY_PATH unset.

    tests/lv2bundle_test.py [--build build] [--keep]

Exit 77 when the build has no LV2 bundle.
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
PLUGIN = "urn:anton:lv2"
failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def clean_env(**extra):
    env = {k: v for k, v in os.environ.items() if k not in ("LD_LIBRARY_PATH", "LD_PRELOAD")}
    env.update(extra)
    return env


def install(build, prefix):
    out = subprocess.run(["cmake", "--install", str(build), "--prefix", str(prefix)],
                         capture_output=True, text=True, timeout=300)
    check(out.returncode == 0, "cmake --install into %s (exit %d)%s"
          % (prefix, out.returncode, "" if out.returncode == 0 else ": " + out.stderr[-2000:]))
    found = glob.glob(str(prefix / "**" / "anton.lv2"), recursive=True)
    check(len(found) == 1, "one anton.lv2 bundle installed (%s)" % found)
    return Path(found[0]) if found else None


def test_files(bundle):
    print("-- the bundle's files")
    for name in ("anton.so", "libanton.so.1", "manifest.ttl", "anton.ttl", "presets.ttl",
                 "zynthian_widget_anton.py", "anton_shm.py", "anton_grid.py"):
        check((bundle / name).is_file(), "in the bundle: " + name)
    shipped = sorted(p for p in (REPO / "presets").glob("*/*.eproj"))
    missing = [str(p) for p in shipped if not (bundle / "presets" / p.parent.name / p.name).is_file()]
    check(shipped and not missing, "the shipped presets in presets/ (%d; missing %s)"
          % (len(shipped), missing))
    for name in ("zynthian_widget_anton.py",):
        check((bundle / name).read_bytes() == (REPO / "plugins/lv2/widget" / name).read_bytes(),
              name + " as in plugins/lv2/widget")
    for name in ("anton_shm.py", "anton_grid.py"):
        check((bundle / name).read_bytes() == (REPO / "zynlibs/anton" / name).read_bytes(),
              name + " as in zynlibs/anton")


def test_rpath(bundle):
    print("-- anton.so finds the bundle's libanton.so.1 ($ORIGIN)")
    so = bundle / "anton.so"
    dyn = subprocess.run(["readelf", "-d", str(so)], capture_output=True, text=True).stdout
    paths = [l.split("[", 1)[1].rstrip("]") for l in dyn.splitlines()
             if "(RPATH)" in l or "(RUNPATH)" in l]
    check(paths == ["$ORIGIN"], "RPATH $ORIGIN alone (%s)" % paths)
    check("[libanton.so.1]" in dyn, "NEEDED libanton.so.1")
    ldd = subprocess.run(["ldd", str(so)], capture_output=True, text=True, env=clean_env()).stdout
    line = next((l.strip() for l in ldd.splitlines() if "libanton.so" in l), "")
    check(("=> %s/libanton.so.1 " % bundle) in line + " ", "ldd: " + line)
    # dlopen in a fresh process (no LD_LIBRARY_PATH): the libanton mapped is the bundle's
    probe = ("import ctypes,sys; ctypes.CDLL(sys.argv[1], mode=ctypes.RTLD_LOCAL); "
             "print('\\n'.join(sorted({l.split()[-1] for l in open('/proc/self/maps') "
             "if 'libanton' in l})))")
    out = subprocess.run([sys.executable, "-I", "-c", probe, str(so)], capture_output=True,
                         text=True, env=clean_env(), timeout=60)
    maps = out.stdout.split()
    check(out.returncode == 0 and maps == [str(bundle / "libanton.so.1")],
          "dlopen: libanton mapped from the bundle only (%s%s)"
          % (maps, "" if out.returncode == 0 else "; " + out.stderr[-500:]))
    system = [p for p in ("/usr/lib/libanton.so.1", "/usr/lib64/libanton.so.1",
                          "/usr/local/lib/libanton.so.1") if os.path.exists(p)]
    if system:
        print("   (a system libanton is installed: %s; not used)" % ", ".join(system))


def test_lilv(prefix, bundle):
    print("-- lilv on the manifests alone")
    code = r"""
import sys, lilv
w = lilv.World()
w.load_all()
ns_pset = "http://lv2plug.in/ns/ext/presets#"
ns_rdfs = "http://www.w3.org/2000/01/rdf-schema#"
ns_lv2 = "http://lv2plug.in/ns/lv2core#"
ns_ui = "http://lv2plug.in/ns/extensions/ui#"
ns_rdf = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
plugin = w.new_uri(sys.argv[1])
p = w.get_all_plugins().get_by_uri(plugin)
print("plugin", p is not None)
print("bundle", p.get_bundle_uri() if p else "")
for bank in w.find_nodes(None, w.new_uri(ns_lv2 + "appliesTo"), plugin):
    if w.ask(bank, w.new_uri(ns_rdf + "type"), w.new_uri(ns_pset + "Bank")):
        print("bank", bank, "|", w.get(bank, w.new_uri(ns_rdfs + "label"), None))
for ui in w.find_nodes(plugin, w.new_uri(ns_ui + "ui"), None):
    print("ui", ui, "|", w.get(ui, w.new_uri(ns_rdf + "type"), None), "|",
          w.get(ui, w.new_uri(ns_ui + "binary"), None))
"""
    out = subprocess.run([sys.executable, "-I", "-c", code, PLUGIN], capture_output=True,
                         text=True, env=clean_env(LV2_PATH=str(bundle.parent)), timeout=60)
    if out.returncode != 0 and "No module named 'lilv'" in out.stderr:
        print("SKIP lilv: python3 lilv not installed")
        return
    lines = out.stdout.splitlines()
    check(out.returncode == 0 and "plugin True" in lines, "lilv finds the plugin in %s%s"
          % (bundle.parent, "" if out.returncode == 0 else ": " + out.stderr[-500:]))
    banks = {l.split()[1]: l.split("|", 1)[1].strip() for l in lines if l.startswith("bank ")}
    check(banks == {"urn:anton:bank:automation": "Automation",
                    "urn:anton:bank:sequencer": "Sequencer", "urn:anton:bank:mpe": "MPE"},
          "the banks with their labels from manifest.ttl (%s)" % banks)
    uis = [[f.strip() for f in l[3:].split("|")] for l in lines if l.startswith("ui ")]
    check(len(uis) == 1 and uis[0][1] == "http://zynthian.org/ns/lv2/zyngui#widget"
          and uis[0][2] == (bundle / "zynthian_widget_anton.py").as_uri(),
          "the zynthian widget: zyngui:widget, ui:binary the bundle's (%s)" % uis)


def test_widget(bundle):
    print("-- the widget's modules beside it")
    code = r"""
import importlib.util, sys
try:
    import uniwidgets
except ImportError:
    uniwidgets = None
if not hasattr(uniwidgets, "Virtual"):
    print("nouniwidgets"); sys.exit(0)
spec = importlib.util.spec_from_file_location("zynthian_widget_anton", sys.argv[1])
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
for name in ("anton_shm", "anton_grid"):
    print(name, mod._load(name).__file__)
"""
    # (not -I: uniwidgets may come from PYTHONPATH; run in the bundle's parent, no zynlibs there)
    out = subprocess.run([sys.executable, "-c", code, str(bundle / "zynthian_widget_anton.py")],
                         capture_output=True, text=True, timeout=60, cwd=str(bundle.parent),
                         env=clean_env(QT_QPA_PLATFORM="offscreen"))
    if out.stdout.strip() == "nouniwidgets":
        print("SKIP the widget's import: no uniwidgets 0.8 (PYTHONPATH=.../zynwidgets)")
        return
    got = dict(l.split(None, 1) for l in out.stdout.splitlines() if l.startswith("anton_"))
    check(out.returncode == 0 and got == {n: str(bundle / (n + ".py"))
                                          for n in ("anton_shm", "anton_grid")},
          "the widget loads anton_shm and anton_grid from the bundle (%s%s)"
          % (got, "" if out.returncode == 0 else "; " + out.stderr[-800:]))


def test_harness(build, bundle):
    print("-- build/lv2_harness on the installed bundle (LD_LIBRARY_PATH unset)")
    out = subprocess.run([str(build / "lv2_harness"), str(bundle), "--quick"],
                         capture_output=True, text=True, timeout=600, env=clean_env())
    for line in out.stdout.splitlines():
        if line.startswith("FAIL"):
            print("   " + line)
    check(out.returncode == 0, "lv2_harness passed on the installed bundle (exit %d)"
          % out.returncode)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=str(REPO / "build"))
    parser.add_argument("--keep", action="store_true", help="keep the temporary prefix")
    args = parser.parse_args()
    build = Path(args.build).resolve()
    if not (build / "anton.lv2" / "anton.so").exists() or not (build / "lv2_harness").exists():
        print("SKIP: no anton.lv2 in %s (-DLV2=ON, the LV2 headers)" % build)
        return 77
    prefix = Path(tempfile.mkdtemp(prefix="anton-lv2-install-"))
    try:
        bundle = install(build, prefix)
        if bundle:
            test_files(bundle)
            test_rpath(bundle)
            test_lilv(prefix, bundle)
            test_widget(bundle)
            test_harness(build, bundle)
    finally:
        if args.keep:
            print("kept", prefix)
        else:
            shutil.rmtree(prefix, ignore_errors=True)
    print("FAILED: %d" % len(failures) if failures else "all bundle checks passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
