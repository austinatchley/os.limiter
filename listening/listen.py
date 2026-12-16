#!/usr/bin/env python3
"""Open the blind listening test in the browser, with every set of renders already listed.

  listening/listen.py                 # sets in tmp/, bench_out/ and ~/os.limiter-shootout*
  listening/listen.py path/to/run     # sets in that folder only

A set is a folder that holds renders/<version>/<song>.wav, with the same song names in every version.
An optional note.txt next to renders/ is shown above the test. Answers are saved next to renders/, in
listening_results.json. Standard library only. Serves this computer only (127.0.0.1).
"""
import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
import time
import urllib.parse
import urllib.request
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
AUDIO = {".wav": "audio/wav", ".flac": "audio/flac", ".aif": "audio/aiff", ".aiff": "audio/aiff"}
RESULTS = "listening_results.json"
MAX_DEPTH = 5
MAX_BODY = 4 << 20


def default_roots():
    return [ROOT / "tmp", ROOT / "bench_out", *sorted(Path.home().glob("os.limiter-shootout*"))]


def read_set(renders):
    """{variants, names} of a renders folder, or None if it has nothing to compare."""
    versions = {}
    for d in sorted(p for p in renders.iterdir() if p.is_dir()):
        files = {f.name for f in d.iterdir() if f.is_file() and f.suffix.lower() in AUDIO}
        if files:
            versions[d.name] = files
    if len(versions) < 2:
        return None
    names = sorted(set.intersection(*versions.values()))
    return {"variants": list(versions), "names": names} if names else None


def find_sets(roots):
    """{id: set}, newest first. The id is the set folder's path, so it survives a restart."""
    found = {}
    for root in roots:
        root = Path(root).expanduser().resolve()
        if root.name == "renders":
            root = root.parent
        for d, dirs, _ in os.walk(root):
            d = Path(d)
            if "renders" in dirs:
                s = read_set(d / "renders")
                if s:
                    s["dir"] = d
                    s["mtime"] = max((d / "renders" / v / n).stat().st_mtime for v in s["variants"] for n in s["names"])
                    s["title"] = d.name if d == root else f"{root.name}/{d.relative_to(root)}"
                    found[str(d)] = s
                dirs.remove("renders")
            if len(d.relative_to(root).parts) >= MAX_DEPTH:
                dirs.clear()
            dirs[:] = [x for x in dirs if not x.startswith(".")]
    return dict(sorted(found.items(), key=lambda kv: -kv[1]["mtime"]))


def load_results(folder):
    try:
        return json.loads((folder / RESULTS).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def save_results(folder, data):
    """Replace the saved answers. Answers about other renders (a different key) are kept under a dated name."""
    path = folder / RESULTS
    old = load_results(folder)
    if path.exists() and (old is None or old.get("key") != data.get("key")):
        stamp = time.strftime("%Y%m%d-%H%M%S", time.localtime(path.stat().st_mtime))
        path.replace(folder / f"listening_results-{stamp}.json")
    tmp = folder / (RESULTS + ".tmp")
    tmp.write_text(json.dumps(data, indent=1), encoding="utf-8")
    tmp.replace(path)


def make_handler(roots):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def send(self, code, body=b"", ctype="text/plain; charset=utf-8"):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def send_json(self, data):
            self.send(200, json.dumps(data).encode(), "application/json")

        def local(self):
            """Refuse other web sites: their pages can reach 127.0.0.1 through this browser too."""
            port = self.server.server_address[1]
            hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}
            origin = self.headers.get("Origin")
            return self.headers.get("Host") in hosts and (origin is None or origin in {"http://" + h for h in hosts})

        def route(self):
            u = urllib.parse.urlsplit(self.path)
            return u.path, {k: v[0] for k, v in urllib.parse.parse_qs(u.query).items()}

        def do_GET(self):
            if not self.local():
                return self.send(403)
            path, q = self.route()
            if path == "/":
                return self.send(200, (HERE / "blind_test.html").read_bytes(), "text/html; charset=utf-8")
            if path == "/api/ping":
                return self.send_json({"app": "os.limiter listening", "roots": [str(r) for r in roots]})
            sets = find_sets(roots)
            if path == "/api/sets":
                return self.send_json([{"id": i, "title": s["title"], "variants": len(s["variants"]), "trials": len(s["names"]),
                                        "answered": (s["dir"] / RESULTS).exists()} for i, s in sets.items()])
            s = sets.get(q.get("set"))
            if s is None:
                return self.send(404)
            if path == "/api/set":
                note = s["dir"] / "note.txt"
                stat = [[(s["dir"] / "renders" / v / n).stat() for n in s["names"]] for v in s["variants"]]
                return self.send_json({"variants": s["variants"], "names": s["names"], "title": s["title"],
                                       "files": [[[f.st_size, int(f.st_mtime * 1000)] for f in r] for r in stat],
                                       "note": note.read_text(encoding="utf-8") if note.exists() else "",
                                       "results": load_results(s["dir"])})
            if path == "/audio" and q.get("v") in s["variants"] and q.get("n") in s["names"]:
                f = s["dir"] / "renders" / q["v"] / q["n"]
                return self.send(200, f.read_bytes(), AUDIO[f.suffix.lower()])
            return self.send(404)

        def do_POST(self):
            path, q = self.route()
            if not self.local() or self.headers.get("Content-Type") != "application/json":
                return self.send(403)
            n = int(self.headers.get("Content-Length") or 0)
            s = find_sets(roots).get(q.get("set")) if path == "/api/results" else None
            if s is None or not 0 < n <= MAX_BODY:
                return self.send(400)
            try:
                data = json.loads(self.rfile.read(n))
            except ValueError:
                return self.send(400)
            if not isinstance(data, dict):
                return self.send(400)
            save_results(s["dir"], data)
            return self.send_json({"ok": True})

    return Handler


def running(port):
    """Roots served by a listening test that already runs on this port, or None."""
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/ping", timeout=1) as r:
            d = json.load(r)
            return d["roots"] if d.get("app") == "os.limiter listening" else None
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return None


def open_browser(url):
    explorer = shutil.which("explorer.exe") or "/mnt/c/Windows/explorer.exe"
    if "microsoft" in platform.release().lower() and os.path.exists(explorer):   # WSL: the Windows browser
        subprocess.run([explorer, url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:
        webbrowser.open(url)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder", nargs="*", help="folders to look for sets in")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--no-browser", action="store_true")
    a = ap.parse_args()
    roots = [Path(f).expanduser().resolve() for f in a.folder] or default_roots()
    if a.folder and not find_sets(roots):
        sys.exit("No sets there. A set is a folder with renders/<version>/<song>.wav, the same songs in each version.")
    for port in range(a.port, a.port + 10):
        url = f"http://localhost:{port}/"
        if running(port) == [str(r) for r in roots]:
            print(f"Already running: {url}")
            if not a.no_browser:
                open_browser(url)
            return
        try:
            srv = ThreadingHTTPServer(("127.0.0.1", port), make_handler(roots))
            break
        except OSError:
            continue
    else:
        sys.exit(f"Ports {a.port} to {a.port + 9} are all in use. Try --port.")
    print(f"Listening test: {url}  (Ctrl+C stops it)", flush=True)
    if not a.no_browser:
        open_browser(url)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
