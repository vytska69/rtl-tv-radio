#!/usr/bin/env python3
"""Copy non-system dylibs (Homebrew) into the .app and rewrite load paths."""
import os, shutil, subprocess, sys

app = sys.argv[1]
exe_dir = os.path.join(app, "Contents", "MacOS")
fw = os.path.join(app, "Contents", "Frameworks")
os.makedirs(fw, exist_ok=True)

def deps(path):
    out = subprocess.run(["otool", "-L", path], capture_output=True, text=True, check=True).stdout.splitlines()[1:]
    return [l.strip().split(" (")[0] for l in out]

def resolve(dep, loader):
    if dep.startswith("@loader_path/"):
        return os.path.realpath(os.path.join(os.path.dirname(loader), dep[len("@loader_path/"):]))
    if dep.startswith("@rpath/"):
        name = dep[len("@rpath/"):]
        for d in ["/opt/homebrew/lib", os.path.dirname(loader)]:
            p = os.path.join(d, name)
            if os.path.exists(p):
                return os.path.realpath(p)
        return None
    return os.path.realpath(dep)

def is_system(dep):
    return dep.startswith("/usr/lib/") or dep.startswith("/System/")

done = {}
queue = [os.path.join(exe_dir, f) for f in os.listdir(exe_dir)]
originals = {}  # bundled file -> original source path (for @loader_path resolution)
while queue:
    f = queue.pop()
    src_for_resolve = originals.get(f, f)
    for d in deps(f):
        if is_system(d) or d.startswith("@executable_path") or (d.startswith("@rpath/") and os.path.exists(os.path.join(fw, os.path.basename(d)))) and f in done.values():
            pass
        if is_system(d):
            continue
        real = resolve(d, src_for_resolve)
        if not real or not os.path.exists(real):
            continue
        name = os.path.basename(d) if not d.startswith("@") else os.path.basename(d)
        target = os.path.join(fw, name)
        if real not in done:
            shutil.copy2(real, target)
            os.chmod(target, 0o755)
            subprocess.run(["install_name_tool", "-id", "@rpath/" + name, target], check=True, capture_output=True)
            done[real] = target
            originals[target] = real
            queue.append(target)
        subprocess.run(["install_name_tool", "-change", d, "@rpath/" + os.path.basename(done[real]), f], check=True, capture_output=True)

exe = os.path.join(exe_dir, os.listdir(exe_dir)[0])
r = subprocess.run(["otool", "-l", exe], capture_output=True, text=True).stdout
if "@executable_path/../Frameworks" not in r:
    subprocess.run(["install_name_tool", "-add_rpath", "@executable_path/../Frameworks", exe], check=True)
for t in done.values():
    r = subprocess.run(["otool", "-l", t], capture_output=True, text=True).stdout
    if "@loader_path" not in r:
        subprocess.run(["install_name_tool", "-add_rpath", "@loader_path", t], capture_output=True)

# verify
bad = []
for f in [exe] + list(done.values()):
    for d in deps(f):
        if d.startswith("/opt/") or d.startswith("/usr/local/"):
            bad.append((f, d))
print(f"bundled {len(done)} libraries")
if bad:
    for b in bad: print("UNRESOLVED", b)
    sys.exit(1)
