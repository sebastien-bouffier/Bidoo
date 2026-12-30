# Plays every station of res/stations.json, and a list of public test streams (HLS, Opus, FLAC, MP4, WAV), in antN,
# up to 10 s each, 4 at a time, and prints for each stream the format antN found, then OK or why not.
#   python tools/antn_probe/antn_probe.py                    the plugin of this folder (plugin.dll from make)
#   python tools/antn_probe/antn_probe.py --plugin <folder>  another one (a folder holding plugin.json and plugin.dll,
#                                                            e.g. the installed Bidoo, for a baseline)
#   --save <file.json>      writes which streams played;  --compare <file.json>  names those that played there, not here
#   --only <text>           only the streams whose name or address holds it
# Needs C:/msys64/mingw64 (g++), the SDK in G:/Rack-SDK (or RACK_DIR) and Rack Pro 2 in C:/Program Files/VCV/Rack2Pro.
# Keeps nothing: its user folder and logs, under build/antn_probe, are deleted at the end. Not part of the plugin build.
import argparse, concurrent.futures, json, os, re, shutil, subprocess, sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SDK = os.environ.get("RACK_DIR", "G:/Rack-SDK")
RACK = "C:/Program Files/VCV/Rack2Pro"
MINGW = "C:/msys64/mingw64/bin"
OUT = os.path.join(ROOT, "build", "antn_probe")
SECONDS = 10

# public streams of the formats antN 2.7.24 refused (checked to answer on 30/12/2026)
TESTS = [
	("HLS", "Radio France FIP", "https://stream.radiofrance.fr/fip/fip.m3u8?id=radiofrance"),
	("HLS", "Radio France Inter", "https://stream.radiofrance.fr/franceinter/franceinter.m3u8?id=radiofrance"),
	("HLS", "BBC World Service", "https://a.files.bbci.co.uk/ms6/live/3441A116-B12E-4D2F-ACA8-C1984642FA4B/audio/simulcast/hls/nonuk/pc_hd_abr_v2/ak/bbc_world_service.m3u8"),
	("HLS fMP4", "Apple bipbop fMP4", "https://devstreaming-cdn.apple.com/videos/streaming/examples/img_bipbop_adv_example_fmp4/master.m3u8"),
	("HLS TS", "Apple bipbop 4x3", "https://devstreaming-cdn.apple.com/videos/streaming/examples/bipbop_4x3/bipbop_4x3_variant.m3u8"),
	("HLS TS", "Mux x36xhzz", "https://test-streams.mux.dev/x36xhzz/x36xhzz.m3u8"),
	("FLAC", "Radio Paradise FLAC", "http://stream.radioparadise.com/flac"),
	("FLAC", "Radio Paradise FLAC main", "http://stream.radioparadise.com/flacm"),
	("FLAC", "Radio Paradise Mellow FLAC", "https://stream.radioparadise.com/mellow-flacm"),
	("FLAC", "sample1.flac", "https://filesamples.com/samples/audio/flac/sample1.flac"),
	("Opus", "Opus example", "https://opus-codec.org/static/examples/ehren-paper_lights-96.opus"),
	("Opus", "sample1.opus", "https://filesamples.com/samples/audio/opus/sample1.opus"),
	("MP4", "sample1.m4a", "https://filesamples.com/samples/audio/m4a/sample1.m4a"),
	("WAV", "sample1.wav", "https://filesamples.com/samples/audio/wav/sample1.wav"),
]

def build(env):
	exe = os.path.join(OUT, "antn_probe.exe")
	src = os.path.join(ROOT, "tools", "antn_probe", "antn_probe.cpp")
	cmd = [os.path.join(MINGW, "g++.exe"), "-std=c++17", "-O1", "-D_USE_MATH_DEFINES", "-I", SDK + "/include",
	       "-I", SDK + "/dep/include", src, "-L", SDK, "-lRack", "-o", exe]
	r = subprocess.run(cmd, env=env, capture_output=True, text=True)
	if r.returncode:
		print(r.stderr)
		sys.exit(2)
	return exe

def userFolder(plugin):
	user = os.path.join(OUT, "user")
	dst = os.path.join(user, "plugins-win-x64", "Bidoo")
	os.makedirs(os.path.join(dst, "res"))
	for f in ("plugin.json", "plugin.dll"):
		shutil.copy(os.path.join(plugin, f), dst)
	shutil.copy(os.path.join(plugin, "res", "stations.json"), os.path.join(dst, "res"))
	return user

def readLog(path):
	fmt, why = "", ""
	try:
		with open(path, encoding="utf-8", errors="replace") as f:
			for line in f:
				m = re.search(r"\] antN: playing (.*?) \d+ Hz", line)
				if m and not fmt:
					fmt = m.group(1)
				m = re.search(r" warn [^\]]*\] (antN: .*)", line)
				if m and not why:
					why = m.group(1).strip()
	except OSError:
		pass
	return fmt, why

def probe(exe, user, env, i, url):
	log = os.path.join(OUT, "logs", "%d.txt" % i)
	try:
		p = subprocess.run([exe, user, log, url, str(SECONDS)], env=env, capture_output=True, text=True,
		                   timeout=SECONDS + 30)
		out = p.stdout.strip().splitlines()
		verdict = out[-1] if out else "FAIL crash (exit code %d)" % p.returncode
	except subprocess.TimeoutExpired:
		verdict = "FAIL the probe hung"
	fmt, why = readLog(log)
	return verdict, fmt, why

def main():
	ap = argparse.ArgumentParser()
	ap.add_argument("--plugin", default=ROOT)
	ap.add_argument("--save")
	ap.add_argument("--compare")
	ap.add_argument("--only", default="")
	a = ap.parse_args()
	with open(os.path.join(ROOT, "res", "stations.json"), encoding="utf-8") as f:
		stations = [("station " + s["format"], s["name"], s["url"]) for s in json.load(f)["stations"]]
	streams = [s for s in stations + [("test " + t[0], t[1], t[2]) for t in TESTS]
	           if a.only.lower() in (s[1] + s[2]).lower()]

	shutil.rmtree(OUT, ignore_errors=True)
	os.makedirs(os.path.join(OUT, "logs"))
	env = dict(os.environ)
	env["PATH"] = os.pathsep.join([RACK, MINGW, env.get("PATH", "")])
	env["TMP"] = env["TEMP"] = OUT   # g++ writes its temporary files here, not in C:/Windows
	try:
		exe = build(env)
		user = userFolder(a.plugin)
		with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:   # 4 connections at once at most
			results = list(pool.map(lambda x: probe(exe, user, env, x[0], x[1][2]), enumerate(streams)))
	finally:
		shutil.rmtree(OUT, ignore_errors=True)

	played = {}
	groups = {}
	for (kind, name, url), (verdict, fmt, why) in zip(streams, results):
		ok = verdict.startswith("OK")
		played[url] = ok
		g = groups.setdefault(kind.split(" ")[0], [0, 0])
		g[0] += ok
		g[1] += 1
		print("%-4s %-22s %-12s %-28s %s" % ("OK" if ok else "FAIL", kind, fmt or "-", name[:28],
		                                     verdict[3:] if ok else (why or verdict[5:])))
	for g, (ok, n) in groups.items():
		print("%s: %d of %d play" % (g + "s" if g == "station" else g, ok, n))
	if a.save:
		with open(a.save, "w", encoding="utf-8") as f:
			json.dump(played, f, indent=1)
	if a.compare:
		with open(a.compare, encoding="utf-8") as f:
			before = json.load(f)
		lost = [u for u, ok in before.items() if ok and u in played and not played[u]]
		print("played before, not now: %d" % len(lost))
		for u in lost:
			print("  " + u)

if __name__ == "__main__":
	main()
