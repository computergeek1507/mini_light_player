#!/usr/bin/env python3
"""End to end test of the web interface and playback.

    python3 tests/web_test.py build/mini_light_player

Starts the player on an empty show folder, sets a show up entirely over HTTP,
and checks the DDP packets that come out. Needs nothing but Python. A command
prefix works too, e.g. "wine build/mini_light_player.exe".
"""
import datetime, http.client, json, math, os, shlex, signal, socket, struct
import subprocess, sys, tempfile, time, urllib.parse, wave

CHANNELS = 300
WINDOWS = os.name == "nt" or sys.argv[-1].endswith(".exe")
PORT = int(os.environ.get("TEST_PORT", "18080"))


def fseq(seconds, media="", value=None, step=25):
    """An uncompressed FSEQ 2.0 file. Every channel of a frame holds one value."""
    frames = seconds * 1000 // step
    extra = b""
    if media:
        data = media.encode() + b"\0"
        extra = struct.pack("<H", len(data) + 4) + b"mf" + data
    offset = (32 + len(extra) + 3) // 4 * 4
    head = b"PSEQ" + struct.pack("<HBBHIIBBBBBBQ", offset, 0, 2, 32, CHANNELS, frames, step, 0, 0, 0, 0, 0, 1)
    body = b"".join(bytes([value or i % 255 + 1]) * CHANNELS for i in range(frames))
    return (head + extra).ljust(offset, b"\0") + body


def tone(path, seconds):
    with wave.open(path, "wb") as out:
        out.setnchannels(1); out.setsampwidth(2); out.setframerate(44100)
        out.writeframes(b"".join(struct.pack("<h", int(8000 * math.sin(i / 16))) for i in range(44100 * seconds)))
    with open(path, "rb") as f:
        return f.read()


NETWORKS = f"""<?xml version="1.0"?><Networks><Controller Name="Test" ActiveState="Active">
<network NetworkType="DDP" ComPort="127.0.0.1" MaxChannels="{CHANNELS}"/></Controller></Networks>""".encode()


def call(method, path, body=None, header=True, expect=200):
    conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=20)
    if body is not None and not isinstance(body, bytes):
        body = json.dumps(body).encode()
    conn.request(method, path, body, {"X-Mini-Player": "1"} if header else {})
    res = conn.getresponse()
    data = res.read()
    conn.close()
    assert res.status == expect, f"{method} {path}: {res.status} {data[:300]!r}, expected {expect}"
    return json.loads(data) if data[:1] in (b"{", b"[") else data


def upload(name, data, expect=200):
    return call("PUT", "/api/files?name=" + urllib.parse.quote(name), data, expect=expect)


def status():
    return call("GET", "/api/status")


def wait(check, what, limit=15):
    end = time.time() + limit
    while time.time() < end:
        if check(status()):
            return
        time.sleep(0.05)
    raise AssertionError(f"timed out waiting for {what}: {status()}")


class Ddp:
    """Stands in for a controller."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
        self.sock.bind(("127.0.0.1", 4048))
        self.sock.setblocking(False)

    def drain(self):
        values = []
        while True:
            try:
                packet = self.sock.recv(2000)
            except BlockingIOError:
                return values
            assert len(packet) == 10 + CHANNELS, len(packet)
            assert len(set(packet[10:])) == 1, "mixed frames in one packet"
            values.append(packet[10])


def schedule(name, start, end, **more):
    clock = lambda t: t.strftime("%H:%M:%S.000")
    return {"playList": name, "enabled": True, "startDate": "2020-01-01", "endDate": "2099-12-31",
            "startTime": clock(start), "endTime": clock(end),
            "days": ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"], **more}


def run(folder):
    ddp = Ddp()

    assert b"<title>Mini Light Player" in call("GET", "/")
    assert status()["outputs"] == 0

    # Commands from other web pages, and paths out of the show folder.
    call("POST", "/api/stop", {}, header=False, expect=403)
    for bad in ("../evil.mp3", "..\\evil.mp3", ".hidden.mp3", "a\nb.mp3", ""):
        upload(bad, b"x", expect=400)
    call("DELETE", "/api/files?path=" + urllib.parse.quote("../secret.mp3"), expect=404)
    call("DELETE", "/api/files?path=xlights_networks.xml", expect=404)
    upload("notes.txt", b"x", expect=415)
    upload("junk.fseq", b"not a sequence", expect=400)
    upload("xlights_networks.xml", b"<Networks/>", expect=400)
    call("POST", "/api/play", b"{nonsense", expect=400)

    song = tone(os.path.join(tempfile.gettempdir(), "mini_player_tone.wav"), 3)
    upload("Song.wav", song)
    # The path xLights on Windows records.
    upload("Carol & Bell's Noël.fseq", fseq(3, r"C:\Users\me\Show\Song.wav"))
    upload("Fade.fseq", fseq(1, value=77))

    call("POST", "/api/play", {"sequence": "sequences/Fade.fseq"}, expect=409)
    upload("xlights_networks.xml", NETWORKS)
    assert status()["outputs"] == 1

    files = {f["name"]: f for f in call("GET", "/api/files")}
    carol = files["Carol & Bell's Noël.fseq"]
    assert carol["media"] == "Song.wav" and carol["durationMs"] == 3000, carol
    assert set(files) == {"Song.wav", "Fade.fseq", carol["name"]}
    assert not os.listdir(os.path.join(folder, ".uploads"))

    items = [{"seq": "sequences/Fade.fseq", "media": ""}, {"seq": carol["path"], "media": ""}]
    call("POST", "/api/playlists", {"original": "", "name": "Main", "items": items})
    call("POST", "/api/playlists", {"original": "", "name": "Main", "items": []}, expect=409)
    call("POST", "/api/playlists", {"original": "", "name": "Other", "items": items[:1]})

    # A manual playlist runs through once and goes dark.
    ddp.drain()
    call("POST", "/api/play", {"playlist": "Main"})
    s = status()
    assert s["playing"] and s["sequence"] == "Fade.fseq" and s["mode"] == "manual", s
    wait(lambda s: s["playing"] and s["index"] == 1, "the second sequence")
    s = status()
    if s["message"]:
        # Expected on a build server. The lights must run regardless.
        assert "without sound" in s["message"], s
        print("no sound card here, music timing not tested")
    else:
        assert s["media"] == "Song.wav", s
    wait(lambda s: s["mode"] == "idle", "the end of the playlist")
    values = ddp.drain()
    first = values.count(77)
    # The other sequence has one frame of 77 in it as well.
    assert 36 <= first <= 42, first
    second = values[values.index(0) + 1:-1]
    assert values[-1] == 0 and len(set(second)) >= 100, (values[-1], len(set(second)))
    assert second == sorted(second), "frames out of order"

    # Repeat, skip, stop.
    call("POST", "/api/play", {"playlist": "Main", "index": 1, "repeat": True})
    call("POST", "/api/skip", {})
    wait(lambda s: s["playing"] and s["index"] == 0, "the repeat")
    assert not call("POST", "/api/stop", {})["playing"]
    time.sleep(0.5)
    assert status()["mode"] == "idle"

    # Schedules. Windows are placed around now, wrapping midnight if they must.
    now = datetime.datetime.now()
    hour = datetime.timedelta(hours=1)
    good = schedule("Main", now - hour, now + hour)
    for bad in ({"playList": "Nope"}, {"startTime": "25:00"}, {"days": ["Someday"]},
                {"endDate": "2019-01-01"}, {"startDate": "soon"}, {"endTime": good["startTime"]}):
        call("PUT", "/api/schedules", [{**good, **bad}], expect=400)

    call("PUT", "/api/schedules", [{**good, "enabled": False}])
    time.sleep(0.5)
    assert not status()["playing"]

    call("PUT", "/api/schedules", [good])
    wait(lambda s: s["playing"] and s["mode"] == "schedule", "the schedule")
    call("POST", "/api/playlists/delete", {"name": "Main"}, expect=409)

    # Stop has to hold against a schedule that says play.
    call("POST", "/api/stop", {})
    time.sleep(0.6)
    s = status()
    assert not s["playing"] and s["held"] and s["active"]["playList"] == "Main", s

    # Trying a sequence out must not wake the held show.
    call("POST", "/api/play", {"sequence": "sequences/Fade.fseq"})
    wait(lambda s: not s["playing"], "the single sequence")
    time.sleep(0.6)
    assert not status()["playing"]

    # Renaming follows through to the schedule and the hold ends on request.
    call("POST", "/api/resume", {})
    wait(lambda s: s["playing"], "the resumed schedule")
    call("POST", "/api/playlists", {"original": "Main", "name": "Christmas Eve", "items": items})
    assert call("GET", "/api/show")["schedules"][0]["playList"] == "Christmas Eve"
    wait(lambda s: s["playing"] and s["index"] == 1, "the show going on after a rename")

    # A playing file and the controller setup can be replaced mid-show, except
    # that Windows wants the file to have finished.
    upload(carol["name"], fseq(3), expect=400 if WINDOWS else 200)
    upload("xlights_networks.xml", NETWORKS)
    assert len(call("GET", "/api/files")) == 3

    call("PUT", "/api/schedules", [schedule("Other", now + 2 * hour, now + 3 * hour)])
    wait(lambda s: s["mode"] == "idle", "the show ending after its last song")
    assert status()["next"]["playList"] == "Other"
    upload(carol["name"], fseq(3))

    call("PUT", "/api/settings", {"volume": 40, "multisync": True})
    s = call("GET", "/api/settings")
    assert s["volume"] == 40 and s["multisync"] and s["audioDevice"] == "", s

    # Edits made to the file by hand still arrive.
    path = os.path.join(folder, "mini_light_player.json")
    with open(path, encoding="utf-8") as f:
        doc = json.load(f)
    doc["playlists"].append({"name": "By hand", "items": []})
    with open(path, "w", encoding="utf-8") as f:
        json.dump(doc, f)
    end = time.time() + 5
    while len(call("GET", "/api/show")["playlists"]) != 3:
        assert time.time() < end, "hand edit was not picked up"
        time.sleep(0.1)

    # A file broken by hand is set aside rather than overwritten.
    with open(path, "w") as f:
        f.write("{ oops")
    time.sleep(1)
    call("POST", "/api/playlists/delete", {"name": "By hand"})
    assert os.path.exists(path + ".bad")

    call("DELETE", "/api/files?path=" + urllib.parse.quote(files["Song.wav"]["path"]))
    assert len(call("GET", "/api/files")) == 2

    # A controller that goes away and comes back must not end the show.
    call("POST", "/api/play", {"playlist": "Other", "repeat": True})
    ddp.sock.close()
    time.sleep(1)
    assert status()["mode"] == "manual"
    ddp = Ddp()
    time.sleep(0.5)
    assert ddp.drain(), "nothing sent after the controller came back"
    ddp.sock.close()


def main():
    command = shlex.split(sys.argv[1]) if len(sys.argv) == 2 else sys.argv[1:]
    if os.path.exists(command[-1]):
        command[-1] = os.path.abspath(command[-1])
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as top:
        folder = os.path.join(top, "show")
        os.mkdir(folder)
        log = open(os.path.join(top, "out.txt"), "w+")
        player = subprocess.Popen(command + [folder, f"--web={PORT}"], cwd=top, stdout=log, stderr=log)
        try:
            for _ in range(300):
                try:
                    status()
                    break
                except OSError:
                    assert player.poll() is None, "the player exited"
                    time.sleep(0.1)
            run(folder)
            if not WINDOWS:
                began = time.time()
                player.send_signal(signal.SIGTERM)
                assert player.wait(10) == 0, "unclean exit"
                assert time.time() - began < 5, "slow to stop"
            print("ok")
        except BaseException:
            log.seek(0)
            print("".join(log.readlines()[-60:]))
            raise
        finally:
            if player.poll() is None:
                player.kill()
            player.wait()
            log.close()


if __name__ == "__main__":
    main()
