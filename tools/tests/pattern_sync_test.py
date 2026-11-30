# Builds and runs tools/tests/pattern_sync_test.cpp (HUITRE / SAISON driving the sequencers: a pattern change sent on a
# clock is taken on that clock) on the packaged plugin (dist/Bidoo-*-win-x64.vcvplugin, from make dist) with Rack Pro's
# libRack.dll, in a user folder of its own under build/.
#   python tools/tests/pattern_sync_test.py
# Needs C:/msys64/mingw64 (g++), the SDK in G:/Rack-SDK (or RACK_DIR) and Rack Pro 2 in C:/Program Files/VCV/Rack2Pro.
import glob, os, shutil, subprocess, sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SDK = os.environ.get("RACK_DIR", "G:/Rack-SDK")
RACK = "C:/Program Files/VCV/Rack2Pro"
MINGW = "C:/msys64/mingw64/bin"
OUT = os.path.join(ROOT, "build", "pattern_sync")

def main():
	os.makedirs(OUT, exist_ok=True)
	env = dict(os.environ)
	env["PATH"] = os.pathsep.join([RACK, MINGW, env.get("PATH", "")])
	env["TMP"] = env["TEMP"] = OUT
	exe = os.path.join(OUT, "pattern_sync_test.exe")
	src = os.path.join(ROOT, "tools", "tests", "pattern_sync_test.cpp")
	cmd = [os.path.join(MINGW, "g++.exe"), "-std=c++17", "-O2", "-D_USE_MATH_DEFINES", "-I", SDK + "/include", "-I", SDK + "/dep/include",
	       src, "-L", SDK, "-lRack", "-o", exe]
	r = subprocess.run(cmd, env=env, capture_output=True, text=True)
	if r.returncode:
		print(r.stderr)
		return 2
	# PS_PACKAGE=<file.vcvplugin> runs another build (the one before a fix, say)
	packages = [os.environ["PS_PACKAGE"]] if os.environ.get("PS_PACKAGE") else sorted(glob.glob(os.path.join(ROOT, "dist", "Bidoo-*-win-x64.vcvplugin")), key=os.path.getmtime)
	if not packages:
		print("no dist/Bidoo-*-win-x64.vcvplugin: run make dist first")
		return 2
	user = os.path.join(OUT, "user")
	shutil.rmtree(user, ignore_errors=True)
	os.makedirs(os.path.join(user, "plugins-win-x64"))
	shutil.copy(packages[-1], os.path.join(user, "plugins-win-x64"))
	p = subprocess.run([exe, user, os.path.join(ROOT, "presets")] + sys.argv[1:], env=env, capture_output=True, text=True, timeout=3600)
	print(p.stdout)
	if p.returncode not in (0, 1):
		print("CRASH (exit code %d)" % p.returncode)
		return 3
	return p.returncode

if __name__ == "__main__":
	sys.exit(main())
