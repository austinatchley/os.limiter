"""listening/listen.py: finds sets of renders, serves only their audio, and keeps the answers."""
import json
import os
import sys
import threading
import urllib.error
import urllib.parse
import urllib.request
from http.server import ThreadingHTTPServer

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "listening"))
import listen  # noqa: E402


@pytest.fixture
def run(tmp_path):
    d = tmp_path / "runs" / "my-run"
    for v in ("a", "b"):
        (d / "renders" / v).mkdir(parents=True)
        (d / "renders" / v / "song.wav").write_bytes(b"RIFF" + v.encode())
    (d / "renders" / "a" / "only_in_a.wav").write_bytes(b"x")
    (d / "note.txt").write_text("Which one?")
    (tmp_path / "secret.wav").write_bytes(b"secret")
    srv = ThreadingHTTPServer(("127.0.0.1", 0), listen.make_handler([tmp_path / "runs"]))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    yield d, f"http://127.0.0.1:{srv.server_address[1]}"
    srv.shutdown()
    srv.server_close()


def get(url, **headers):
    with urllib.request.urlopen(urllib.request.Request(url, headers=headers)) as r:
        return r.read()


def post(url, data, **headers):
    h = {"Content-Type": "application/json", **headers}
    with urllib.request.urlopen(urllib.request.Request(url, json.dumps(data).encode(), h)) as r:
        return r.read()


def code(f, *a, **k):
    with pytest.raises(urllib.error.HTTPError) as e:
        f(*a, **k)
    return e.value.code


def test_lists_and_serves_a_set(run):
    d, base = run
    (s,) = json.loads(get(base + "/api/sets"))
    assert (s["title"], s["variants"], s["trials"], s["answered"]) == ("runs/my-run", 2, 1, False)
    q = "?" + urllib.parse.urlencode({"set": s["id"]})
    one = json.loads(get(base + "/api/set" + q))
    assert (one["variants"], one["names"], one["note"], one["results"]) == (["a", "b"], ["song.wav"], "Which one?", None)
    assert get(base + "/audio" + q + "&v=b&n=song.wav") == b"RIFFb"
    assert b"<title>" in get(base + "/")


def test_serves_nothing_outside_the_sets(run):
    d, base = run
    q = "?" + urllib.parse.urlencode({"set": str(d)})
    assert code(get, base + "/audio" + q + "&v=..&n=note.txt") == 404
    assert code(get, base + "/audio" + q + "&v=a&n=" + urllib.parse.quote("../../../../secret.wav")) == 404
    assert code(get, base + "/api/set?set=/etc") == 404
    # another web site, directly or by pointing its own name at 127.0.0.1
    assert code(get, base + "/api/sets", Host="evil.example") == 403
    assert code(post, base + "/api/results" + q, {"key": 1}, Origin="http://evil.example") == 403
    assert code(post, base + "/api/results" + q, {"key": 1}, **{"Content-Type": "text/plain"}) == 403


def test_answers_are_kept(run):
    d, base = run
    q = "?" + urllib.parse.urlencode({"set": str(d)})
    for data in ({"key": "k1", "n": 1}, {"key": "k1", "n": 2}):
        post(base + "/api/results" + q, data)
    assert json.loads(get(base + "/api/set" + q))["results"] == {"key": "k1", "n": 2}
    assert len(list(d.glob("listening_results*.json"))) == 1
    post(base + "/api/results" + q, {"key": "k2"})              # other renders: the old answers stay on disk
    files = {json.loads(f.read_text())["key"] for f in d.glob("listening_results*.json")}
    assert files == {"k1", "k2"}
    assert code(post, base + "/api/results" + q, ["not", "a", "state"]) == 400
