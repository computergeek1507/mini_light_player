#!/usr/bin/env python3
"""End to end test of the web interface and playback.

    python3 tests/web_test.py build/mini_light_player

Starts the player on an empty show folder, sets a show up entirely over HTTP,
and checks the DDP packets that come out. Needs nothing but Python. A command
prefix works too, e.g. "wine build/mini_light_player.exe".
"""
import datetime, http.client, http.server, json, math, os, shlex, signal, socket, struct
import subprocess, sys, tempfile, threading, time, urllib.parse, wave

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


def send(method, path, body, headers, expect=200):
    """A request with exactly these headers, as xLights sends it."""
    conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=20)
    conn.request(method, path, body, headers)
    res = conn.getresponse()
    data = res.read()
    conn.close()
    assert res.status == expect, f"{method} {path}: {res.status} {data[:300]!r}, expected {expect}"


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


def fpp_connect(folder, ddp):
    """What xLights sends, in the order it does, see FPP.cpp in xLights."""

    # Found by a broadcast ping, answered to the MultiSync port.
    if not WINDOWS:
        ears = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        ears.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        ears.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
        ears.bind(("", 32320))
        ears.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                        socket.inet_aton("239.70.80.80") + socket.inet_aton("0.0.0.0"))
        ears.settimeout(0.5)
        ping = bytearray(207)
        ping[0:5] = b"FPPD\x04"
        ping[5], ping[7], ping[8], ping[9] = 200, 2, 1, 0xC0
        mouth = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        answer = None
        for _ in range(10):
            mouth.sendto(ping, ("239.70.80.80", 32320))
            try:
                while answer is None:
                    data = ears.recv(1500)
                    answer = data if data[8] == 0 else None
                break
            except socket.timeout:
                pass
        assert answer, "no answer to the discovery ping"
        assert answer[:5] == b"FPPD\x04" and answer[9] == 1 and answer[11] == 9 and answer[14] == 2, answer[:20]
        assert answer[15:19] != b"\0\0\0\0" and answer[19:].split(b"\0")[0].decode() == socket.gethostname()
        assert struct.unpack(">H", answer[366:368])[0] == PORT and len(answer) == 368
        ears.close()

    assert b"Falcon Player" in call("GET", "/config.php", header=False)
    info = call("GET", "/api/system/info")
    assert info["Mode"] == "player" and info["majorVersion"] == 9 and len(info["uuid"]) == 36, info
    system = call("GET", "/api/fppd/multiSyncSystems")["systems"][0]
    assert system["address"] == "127.0.0.1" and system["typeId"] == 1 and system["port"] == PORT, system
    for name in ("co-pixelStrings", "channelOutputsJSON", "co-other"):
        assert call("GET", "/api/channel/output/" + name) == {"channelOutputs": []}
    assert call("GET", "/api/proxies") == [] and call("GET", "/api/cape") == {}

    # The controllers. The second DDP one starts at 101 and counts from zero.
    entry = {"active": 1, "description": "A", "id": 1, "startChannel": 1, "channelCount": 100,
             "address": "127.0.0.1", "type": 4, "priority": 0}
    outputs = {"channelOutputs": [{"type": "universes", "enabled": 1, "startChannel": 1, "channelCount": -1, "universes": [
        entry,
        {**entry, "startChannel": 101, "type": 5},
        {**entry, "id": 7, "startChannel": 1001, "channelCount": 170, "universeCount": 3, "type": 1},
        {**entry, "startChannel": 5001, "active": 0},
        {**entry, "startChannel": 6001, "type": 8},
        {**entry, "startChannel": 8388600, "type": 4},
    ]}]}
    json_header = {"Content-Type": "application/json", "User-Agent": "xLights"}
    send("POST", "/api/channel/output/universeOutputs", json.dumps(outputs).encode(), json_header)
    assert call("GET", "/api/channel/output/universeOutputs") == outputs
    info = call("GET", "/api/system/info")
    assert info["channelRanges"] == "0-199,1000-1509", info
    assert call("GET", "/api/settings")["fppOutputs"]
    send("GET", "/api/system/fppd/restart?quick=1", None, {})
    send("PUT", "/api/settings/restartFlag", b"0", {"Content-Type": "text/plain"})

    # Files go up in pieces. Shrunk from the 16 MB xLights uses.
    def patch(folder, name, data, piece, repeat=False):
        for offset in range(0, len(data), piece):
            for _ in range(2 if repeat and offset + piece < len(data) else 1):
                send("PATCH", "/api/file/" + folder, data[offset:offset + piece], {
                    "Content-Type": "application/offset+octet-stream", "X-Requested-With": "FPPConnect",
                    "Upload-Offset": str(offset), "Upload-Length": str(len(data)), "Upload-Name": name})

    # Sparse, as recommended there: only the channels of the ranges above.
    frames, ranges = 80, [(0, 200), (1000, 510)]
    head = 32 + 6 * len(ranges)
    sparse = b"PSEQ" + struct.pack("<HBBHIIBBBBBBQ", head, 2, 2, head, 710, frames, 25, 0, 0, 0, len(ranges), 0, 4242424242424242)
    sparse += b"".join(struct.pack("<I", start)[:3] + struct.pack("<I", length)[:3] for start, length in ranges)
    sparse += (b"\x11" * 100 + b"\x22" * 100 + b"\x33" * 510) * frames
    call("GET", "/api/sequence/Sparse%20One.fseq/meta", expect=404)
    call("GET", "/api/media/Song.wav/meta", expect=404)
    song = tone(os.path.join(tempfile.gettempdir(), "mini_player_tone.wav"), 2)
    patch("sequences", "Sparse One.fseq", sparse, 10000, repeat=True)
    patch("music", "Song.wav", song, 50000)
    send("PATCH", "/api/file/sequences", b"x", {"Upload-Offset": "5", "Upload-Length": "9", "Upload-Name": "gap.fseq"}, 409)
    send("PATCH", "/api/file/videos", b"x", {"Upload-Offset": "0", "Upload-Length": "1", "Upload-Name": "clip.avi"}, 415)
    send("PATCH", "/api/file/music", b"x", {"Upload-Offset": "0", "Upload-Length": "1", "Upload-Name": "../../up.mp3"}, 400)
    assert os.path.getsize(os.path.join(folder, "sequences", "Sparse One.fseq")) == len(sparse)

    # What makes xLights skip an upload the next time.
    meta = call("GET", "/api/sequence/Sparse%20One.fseq/meta")
    assert meta["ID"] == "4242424242424242" and meta["NumFrames"] == frames and meta["StepTime"] == 25, meta
    assert meta["Version"] == "2.2" and meta["CompressionType"] == 0, meta
    assert meta["Ranges"] == [{"Start": s, "Length": n} for s, n in ranges], meta
    assert call("GET", "/api/media/Song.wav/meta")["format"]["size"] == str(len(song))

    # It reads a playlist, adds what is missing, and sends the whole back.
    call("GET", "/api/playlist/Xmas%20%26%20Co", expect=404)
    playlist = {"name": "Xmas & Co", "random": 0, "playlistInfo": {"total_items": 3}, "mainPlaylist": [
        {"type": "both", "enabled": 1, "playOnce": 0, "sequenceName": "Sparse One.fseq", "mediaName": "Song.wav", "videoOut": "--Default--", "duration": 2.0},
        {"type": "sequence", "enabled": 1, "playOnce": 0, "sequenceName": "Sparse One.fseq", "duration": 2.0},
        {"type": "pause", "enabled": 1, "duration": 5}]}
    send("POST", "/api/playlist/Xmas%20%26%20Co", json.dumps(playlist).encode(), json_header)
    assert call("GET", "/api/playlists") == ["Xmas & Co"]
    back = call("GET", "/api/playlist/Xmas%20%26%20Co")["mainPlaylist"]
    assert [(e["type"], e.get("mediaName")) for e in back] == [("both", "Song.wav"), ("sequence", None)], back
    assert call("GET", "/api/show")["playlists"][0]["items"] == [
        {"seq": "sequences/Sparse One.fseq", "media": "music/Song.wav"}, {"seq": "sequences/Sparse One.fseq", "media": ""}]

    # And the result plays, each controller getting its own channels.
    packets = set()
    call("POST", "/api/play", {"playlist": "Xmas & Co", "index": 1})
    end = time.time() + 1
    while time.time() < end:
        try:
            packet = ddp.sock.recv(2000)
            packets.add((struct.unpack(">I", packet[4:8])[0], len(packet) - 10, packet[10], packet[-1]))
        except BlockingIOError:
            time.sleep(0.01)
    assert packets == {(0, 100, 0x11, 0x11), (0, 100, 0x22, 0x22)}, packets
    call("POST", "/api/stop", {})

    # The last setup to arrive wins.
    upload("xlights_networks.xml", NETWORKS)
    s = call("GET", "/api/settings")
    assert not s["fppOutputs"] and call("GET", "/api/system/info")["channelRanges"] == f"0-{CHANNELS - 1}"



def serial_ports(ddp):
    """DMX, Open DMX and Renard on virtual ports."""
    import pty, tty
    ports = {}
    for name in ("COM3", "COM4", "COM5"):
        master, slave = pty.openpty()
        tty.setraw(slave)
        os.set_blocking(master, False)
        ports[name] = (master, os.ttyname(slave), slave)

    networks = """<Networks><Controller Name="S" ActiveState="Active">
        <network NetworkType="DDP" ComPort="127.0.0.1" MaxChannels="300"/>
        <network NetworkType="DMX" ComPort="COM3" BaudRate="250000" MaxChannels="20"/>
        <network NetworkType="OpenDMX" ComPort="COM4" BaudRate="250000" MaxChannels="30"/>
        <network NetworkType="Renard" ComPort="COM5" BaudRate="57600" MaxChannels="40"/>
        </Controller></Networks>"""
    upload("xlights_networks.xml", networks.encode())
    call("PUT", "/api/settings", {"serialPorts": {name: port[1] for name, port in ports.items()}})
    listed = call("GET", "/api/settings")["serialOutputs"]
    assert [(o["port"], o["type"]) for o in listed] == [("COM3", "DMX"), ("COM4", "OpenDMX"), ("COM5", "Renard")], listed
    assert listed[0]["device"] == ports["COM3"][1]

    global CHANNELS
    keep, CHANNELS = CHANNELS, 390
    body = fseq(1, value=0x7E)
    CHANNELS = keep
    upload("Serial.fseq", body)
    call("POST", "/api/play", {"sequence": "sequences/Serial.fseq"})
    got = {name: b"" for name in ports}
    end = time.time() + 1.6
    while time.time() < end:
        for name, port in ports.items():
            try:
                got[name] += os.read(port[0], 65536)
            except BlockingIOError:
                pass
        time.sleep(0.005)

    pro = lambda value: b"\x7e\x06\x01\x02\0" + bytes([value]) * 20 + bytes(492) + b"\xe7"
    assert got["COM3"].startswith(pro(0x7E)) and got["COM3"].endswith(pro(0)), got["COM3"][:40]
    assert len(got["COM3"]) % 518 == 0 and len(got["COM3"]) > 20 * 518
    lit = b"\0" + b"\x7e" * 30
    assert got["COM4"].startswith(lit * 5) and got["COM4"].endswith(bytes(31)), got["COM4"][:40]
    # 0x7E starts a Renard packet, so it cannot be a brightness.
    assert got["COM5"].startswith((b"\x7e\x80" + b"\x7c" * 40) * 5), got["COM5"][:50]
    assert got["COM5"].endswith(b"\x7e\x80" + bytes(40))

    for master, _, slave in ports.values():
        os.close(master)
        os.close(slave)


def colorlight(ddp):
    """Panels on a Colorlight card, with the loopback port standing in for the cable."""
    settings = lambda: call("GET", "/api/settings")["colorlight"]
    assert settings()["interface"] == "" and settings()["error"] == ""
    for wrong in ({"width": 0}, {"height": 5000}, {"order": "RGG"}, {"startChannel": 0},
                  {"startChannel": 8192 * 1024}, {"width": 4096, "height": 4096}):
        call("PUT", "/api/settings", {"colorlight": wrong}, expect=400)
    call("PUT", "/api/settings", {"colorlight": {"interface": "nothere0"}})
    assert settings()["error"], "a missing port should be reported"
    call("PUT", "/api/settings", {"colorlight": {"interface": ""}})

    try:
        wire = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3))
    except PermissionError:
        print("colorlight output not tested, that needs root")
        return
    wire.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 24)
    wire.bind(("lo", 0))
    wire.setblocking(False)

    # Wider than one packet, and more rows than a byte counts.
    width, height, start = 600, 260, 5
    call("PUT", "/api/settings", {"colorlight": {"interface": "lo", "width": width, "height": height,
                                                 "startChannel": start, "order": "GRB", "brightness": 50}})
    assert settings()["error"] == "" and settings()["width"] == width
    upload("xlights_networks.xml", NETWORKS)
    assert status()["channels"] == start - 1 + width * height * 3, status()

    count, frames = start - 1 + width * height * 3, 20
    # Every channel different from its neighbours, so a shift would show.
    body = bytes(i * 7 % 251 for i in range(count))
    head = b"PSEQ" + struct.pack("<HBBHIIBBBBBBQ", 32, 0, 2, 32, count, frames, 50, 0, 0, 0, 0, 0, 1)
    upload("Panels.fseq", head.ljust(32, b"\0") + body * frames)
    call("POST", "/api/play", {"sequence": "sequences/Panels.fseq"})

    packets = []
    end = time.time() + 2
    while time.time() < end:
        try:
            data, where = wire.recvfrom(2000)
        except BlockingIOError:
            time.sleep(0.001)
            continue
        if where[2] != 4 and data[:12] == bytes.fromhex("112233445566222233445566"):  # 4: the outgoing copy
            packets.append(data[12:])
    wire.close()

    shown = [i for i, p in enumerate(packets) if p[:2] == b"\x01\x01"]
    assert 15 <= len(shown) <= frames + 3, len(shown)
    first = packets[:shown[0] + 1]
    assert len(first) == 1 + height * 2 + 1, len(first)
    assert first[0][:6] == b"\x0a\xff\xff\xff\xff\xff" and len(first[0]) == 2 + 63
    screen = {}
    for p in first[1:-1]:
        row, offset, pixels = struct.unpack(">HHH", p[1:7])
        assert p[0] == 0x55 and p[7:9] == b"\x08\x88" and len(p) == 9 + pixels * 3 and pixels <= 497
        for i in range(pixels):
            screen[row, offset + i] = p[9 + i * 3:12 + i * 3]
    assert len(screen) == width * height
    level = [math.floor(255 * (v / 255 * 50 / 100) + 0.5) for v in range(256)]
    for (row, x), bgr in screen.items():
        at = start - 1 + (row * width + x) * 3
        green, red, blue = body[at:at + 3]
        assert tuple(bgr) == (level[blue], level[green], level[red]), (row, x)
    # Dark at the end.
    last = packets[shown[-2] + 1:shown[-1]]
    assert not any(any(p[9:]) for p in last if p[0] == 0x55), "the panels stay lit"
    call("PUT", "/api/settings", {"colorlight": {"interface": ""}})


def xlights_and_serial(folder):
    ddp = Ddp()
    fpp_connect(folder, ddp)
    if not WINDOWS:
        serial_ports(ddp)
        if sys.platform == "linux":
            colorlight(ddp)
    ddp.sock.close()


def web_interface(folder):
    ddp = Ddp()

    assert b"<title>Mini Light Player" in call("GET", "/")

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

    # The sound of a video will do, and counts as audio.
    upload("Video.MP4", b"not really one")
    assert [f["kind"] for f in call("GET", "/api/files") if f["name"] == "Video.MP4"] == ["audio"]
    call("DELETE", "/api/files?path=music/Video.MP4")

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

    # The clock is only moved when it is wrong, which here it is not.
    clock = lambda zone, **more: {"time": int(time.time() * 1000), "timeZone": zone, **more}
    if WINDOWS:
        assert not status()["canSetClock"]
        call("POST", "/api/clock", clock("Asia/Tokyo"), expect=404)
    elif os.path.exists("/usr/share/zoneinfo/Asia/Tokyo"):
        for bad in ("Mars/Base", "../../../etc/passwd", "/etc/localtime", ""):
            call("POST", "/api/clock", clock(bad), expect=400)
        call("POST", "/api/clock", clock("Asia/Tokyo", time=5), expect=400)
        shown = call("POST", "/api/clock", clock("Asia/Tokyo"))["time"]
        tokyo = datetime.datetime.now(datetime.timezone(datetime.timedelta(hours=9))).replace(tzinfo=None)
        assert abs(datetime.datetime.fromisoformat(shown) - tokyo) < datetime.timedelta(seconds=5), shown
        assert call("GET", "/api/settings")["timeZone"] == "Asia/Tokyo"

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


class FakeRemoteFalcon:
    """The Plugins API of Remote Falcon, as far as the player uses it."""

    def __init__(self):
        self.mode, self.waiting, self.calls, self.fail = "JUKEBOX", [], [], 0
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def answer(self):
                body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
                path = self.path.removeprefix("/plugins")
                outer.calls.append((time.time(), self.command, path, json.loads(body) if body else None))
                status, reply = 200, {"message": "Success"}
                if outer.fail:
                    outer.fail -= 1
                    status, reply = 503, {}
                elif self.headers.get("remotetoken") != "secret-token":
                    status, reply = 404, None
                elif path == "/remotePreferences":
                    reply = {"viewerControlMode": outer.mode}
                elif path.startswith(("/nextPlaylistInQueue", "/highestVotedPlaylist")):
                    voting = path.startswith("/highest")
                    assert voting == (outer.mode == "VOTING")
                    name, index = outer.waiting.pop(0) if outer.waiting else (None, -1)
                    reply = {"winningPlaylist" if voting else "nextPlaylist": name, "playlistIndex": index}
                data = json.dumps(reply).encode() if reply is not None else b"Show not found"
                self.send_response(status)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                try:
                    self.wfile.write(data)
                except OSError:
                    pass  # the player changed its settings meanwhile

            do_GET = do_POST = answer

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_port}/plugins"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def bodies(self, path):
        return [body for _, _, called, body in self.calls if called.startswith(path)]


def remote_falcon(folder):
    ddp = Ddp()
    falcon = FakeRemoteFalcon()
    remote = lambda **part: call("PUT", "/api/settings", {"remoteFalcon": part})
    text = lambda: status()["remoteFalcon"]["text"]

    upload("xlights_networks.xml", NETWORKS)
    for name, seconds in (("One", 6), ("Two", 6), ("Three", 2), ("Four", 2)):
        upload(name + ".fseq", fseq(seconds))
    item = lambda name: {"seq": f"sequences/{name}.fseq", "media": ""}
    call("POST", "/api/playlists", {"original": "", "name": "Show", "items": [item("One"), item("Two")]})
    call("POST", "/api/playlists", {"original": "", "name": "Viewers", "items": [item("Three"), item("Four")]})

    # Nothing is sent without a token, and the token never comes back out.
    call("PUT", "/api/settings", {"remoteFalcon": {"url": "ftp://x"}}, expect=400)
    remote(enabled=True, url=falcon.url, playlist="Viewers")
    time.sleep(0.5)
    assert not falcon.calls and "token" in text()
    call("POST", "/api/remotefalcon/sync", {}, expect=409)
    remote(token="wrong")
    wait(lambda s: "does not know" in s["remoteFalcon"]["text"], "the bad token to be noticed")
    remote(token=" secret-token\n")
    wait(lambda s: s["remoteFalcon"]["ok"], "the connection")
    assert "request" in text()
    settings = call("GET", "/api/settings")
    assert settings["remoteFalcon"]["hasToken"] and "secret-token" not in json.dumps(settings)
    if not WINDOWS:
        assert os.stat(os.path.join(folder, "player_settings.json")).st_mode & 0o077 == 0

    call("POST", "/api/remotefalcon/sync", {})
    assert falcon.bodies("/syncPlaylists") == [{"playlists": [
        {"playlistName": "Three", "playlistDuration": 2, "playlistIndex": 1, "playlistType": "SEQUENCE"},
        {"playlistName": "Four", "playlistDuration": 2, "playlistIndex": 2, "playlistType": "SEQUENCE"}]}]

    # Trying out a single sequence must not eat a viewer's request.
    wait(lambda s: s["remoteFalcon"]["ok"], "the connection")
    falcon.waiting = [("Four", 2)]
    call("POST", "/api/play", {"sequence": "sequences/Three.fseq"})
    wait(lambda s: not s["playing"], "the single sequence")
    assert falcon.waiting and not falcon.bodies("/nextPlaylistInQueue")

    # A request plays after the current sequence, then the show goes on.
    now = datetime.datetime.now()
    hour = datetime.timedelta(hours=1)
    remote(controlWithShow=True)
    call("PUT", "/api/schedules", [schedule("Show", now - hour, now + hour)])
    wait(lambda s: s["playing"] and s["sequence"] == "One.fseq", "the show")
    wait(lambda s: s["playing"] and s["sequence"] == "Four.fseq", "the request")
    assert status()["viewer"]
    wait(lambda s: s["playing"] and s["sequence"] == "Two.fseq", "the show to go on")
    assert not status()["viewer"]
    playing = [body["playlist"] for body in falcon.bodies("/updateWhatsPlaying")]
    assert playing[-2:] == ["One", "Four"] or playing[-3:] == ["One", "Four", "Two"], playing
    assert falcon.bodies("/updateNextScheduledSequence")[:1] == [{"sequence": "Two"}] or \
        {"sequence": "Two"} in falcon.bodies("/updateNextScheduledSequence")
    assert falcon.bodies("/updateViewerControl")[-1] == {"viewerControlEnabled": "Y"}
    beat = falcon.bodies("/fppHeartbeat")[-1]
    assert beat["pluginVersion"].startswith("mini_light_player"), beat

    # An outage does not touch the show, and it recovers.
    falcon.fail = 4
    remote(controlWithShow=False)
    wait(lambda s: "problem" in s["remoteFalcon"]["text"], "the outage")
    assert status()["playing"]
    wait(lambda s: s["remoteFalcon"]["ok"], "the recovery", 40)

    # Voting, and right away. The name counts, not an outdated position.
    falcon.mode = "VOTING"
    remote(interrupt=True)
    wait(lambda s: "vote" in s["remoteFalcon"]["text"], "voting mode")
    wait(lambda s: s["playing"] and not s["viewer"] and s["durationMs"] - s["elapsedMs"] > 5000, "a fresh sequence")
    falcon.waiting = [("Three", 2), ("Gone", 7)]
    wait(lambda s: s["playing"] and s["sequence"] == "Three.fseq", "the vote", 4)
    wait(lambda s: s["playing"] and not s["viewer"], "the show to go on")
    wait(lambda s: not falcon.waiting, "the unknown sequence to be skipped")
    assert status()["playing"]

    # Stop wins over anything queued.
    falcon.waiting = [("Three", 1)]
    call("POST", "/api/stop", {})
    # A question already on its way may still take that one.
    time.sleep(1)
    falcon.waiting = [("Three", 1)]
    time.sleep(3)
    assert not status()["playing"] and falcon.waiting
    assert falcon.bodies("/updateWhatsPlaying")[-1] == {"playlist": ""}

    # A new address must not be sent the old token.
    remote(url=falcon.url + "/other")
    assert not call("GET", "/api/settings")["remoteFalcon"]["hasToken"]
    remote(enabled=False)
    assert "remoteFalcon" not in status()
    falcon.server.shutdown()
    ddp.sock.close()


FAKE_NMCLI = r"""#!/usr/bin/env python3
# Stands in for NetworkManager, with as much of it as the player uses.
import json, os, sys
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "network.json")
state = json.load(open(path))
args = sys.argv[1:]
state["calls"].append(args)
line = " ".join(args)
auto = {"ipv4.method": "auto", "ipv4.addresses": "", "ipv4.gateway": "", "ipv4.dns": ""}
if "RUNNING" in args:
    print("running")
elif "permissions" in args:
    print("org.freedesktop.NetworkManager.network-control:yes\norg.freedesktop.NetworkManager.settings.modify.system:yes")
elif "status" in args:
    print("eth0:ethernet:connected:uuid-eth:Wired\nwlan0:wifi:connected:uuid-wifi:My\\: Net\nlo:loopback:unmanaged::")
elif "modify" in args:
    uuid = args[args.index("uuid") + 1]
    rest = args[args.index("uuid") + 2:]
    change = dict(zip(rest[::2], rest[1::2]))
    state["memory"].setdefault(uuid, dict(auto)).update(change)
    if "--temporary" not in args:
        state["disk"].setdefault(uuid, dict(auto)).update(change)
elif "up" in args:
    if state["memory"].get(args[args.index("uuid") + 1], auto)["ipv4.method"] == "auto" and "eth0" in args:
        print("Error: Connection activation failed: IP configuration could not be reserved")
        json.dump(state, open(path, "w"))
        sys.exit(4)
elif "device show" in line:
    print({"IP4.ADDRESS": "192.168.1.23/24", "IP4.GATEWAY": "192.168.1.1", "IP4.DNS": "192.168.1.1 | 9.9.9.9"}[args[1]])
elif "connection show uuid" in line:
    print(state["memory"].get(args[-1], auto)[args[1]])
json.dump(state, open(path, "w"))
"""


def network(folder):
    if WINDOWS:
        assert not call("GET", "/api/network")["available"]
        return
    state = lambda: json.load(open(os.path.join(os.path.dirname(folder), "bin", "network.json")))
    progress = lambda s: s.get("network", {}).get("state")
    fixed = {"interface": "eth0", "dhcp": False, "address": "10.0.0.5", "prefix": 24, "gateway": "", "dns": ["10.0.0.1"]}

    listed = call("GET", "/api/network")
    assert listed["available"] and listed["allowed"], listed
    assert [i["name"] for i in listed["interfaces"]] == ["eth0", "wlan0"], listed
    wifi = listed["interfaces"][1]
    assert wifi["connection"] == "My: Net" and wifi["address"] == "192.168.1.23", wifi
    assert wifi["dns"] == ["192.168.1.1", "9.9.9.9"] and wifi["dhcp"], wifi

    for bad in ({"address": "10.0.0.255"}, {"address": "10.0.0"}, {"prefix": 31}, {"gateway": "10.0.1.1"},
                {"gateway": "10.0.0.5"}, {"dns": ["dns"]}, {"interface": "lo"}, {"address": "10.0.0.5 --help"}):
        call("PUT", "/api/network", {**fixed, **bad}, expect=409)
    call("POST", "/api/network/keep", {}, expect=409)
    assert not state()["memory"]

    # A trial is not on disk until it is kept.
    call("PUT", "/api/network", fixed)
    call("PUT", "/api/network", fixed, expect=409)
    wait(lambda s: progress(s) == "trial", "the trial")
    assert status()["network"]["secondsLeft"] > 100
    assert state()["memory"]["uuid-eth"]["ipv4.addresses"] == "10.0.0.5/24" and not state()["disk"]
    call("POST", "/api/network/keep", {})
    wait(lambda s: progress(s) is None, "the settings to be kept")
    kept = {"ipv4.method": "manual", "ipv4.addresses": "10.0.0.5/24", "ipv4.gateway": "", "ipv4.dns": "10.0.0.1"}
    assert state()["disk"] == {"uuid-eth": kept}, state()["disk"]

    # Undone by hand.
    call("PUT", "/api/network", {**fixed, "address": "10.0.0.6"})
    wait(lambda s: progress(s) == "trial", "the trial")
    call("POST", "/api/network/undo", {})
    wait(lambda s: progress(s) is None, "the change to be undone")
    assert state()["memory"]["uuid-eth"] == kept

    # Undone by itself: this network has no DHCP server.
    call("PUT", "/api/network", {"interface": "eth0", "dhcp": True})
    wait(lambda s: progress(s) == "idle", "the failure")
    assert "No address was handed out" in status()["network"]["message"]
    assert state()["memory"]["uuid-eth"] == kept and state()["calls"][-1][2:4] == ["connection", "up"]
    call("POST", "/api/network/undo", {})
    assert "network" not in status()


class FakeMaster:
    """An FPP with MultiSync on, playing sequences of 25 ms frames."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def send(self, action, name, frame=0, seconds=0.0, kind=0, end=b"\0"):
        data = struct.pack("<BBIf", action, kind, frame, seconds) + name.encode() + end
        self.sock.sendto(b"FPPD\x01" + struct.pack("<H", len(data)) + data, ("127.0.0.1", 32320))

    def play(self, name, ddp, first, seconds, delays=(0,)):
        """Syncs every 10 frames, and returns how far off each frame here was, in ms."""
        zero = time.perf_counter() - first * 0.025
        frame, late, off = first, 0, []
        ddp.drain()
        while (now := time.perf_counter() - zero) < first * 0.025 + seconds:
            if now >= frame * 0.025 + delays[late % len(delays)]:
                self.send(2, name, frame, frame * 0.025)
                frame, late = frame + 10, late + 1
            now = time.perf_counter() - zero
            for value in ddp.drain():
                # Frames hold their number modulo 255, plus one.
                error = (now / 0.025 - (value - 1)) % 255
                off.append((error - 255 if error > 127 else error) * 25)
            time.sleep(0.001)
        return off


def fpp_remote(folder):
    ddp, master = Ddp(), FakeMaster()
    upload("xlights_networks.xml", NETWORKS)
    upload("Long.fseq", fseq(20, media="Song.wav"))
    upload("Song.wav", tone(os.path.join(os.path.dirname(folder), "song.wav"), 20))
    upload("Short.fseq", fseq(1))

    # A player does not listen.
    master.send(0, "Long.fseq")
    time.sleep(0.5)
    assert not status()["playing"]

    call("PUT", "/api/settings", {"follow": True})
    assert status()["mode"] == "remote" and not status()["playing"]
    assert call("GET", "/api/system/info")["Mode"] == "remote"
    assert call("GET", "/api/system/status")["mode_name"] == "remote"
    call("POST", "/api/play", {"sequence": "sequences/Short.fseq"}, expect=409)

    # Nor does its own schedule run.
    now, hour = datetime.datetime.now(), datetime.timedelta(hours=1)
    call("POST", "/api/playlists", {"original": "", "name": "Show", "items": [{"seq": "sequences/Short.fseq", "media": ""}]})
    call("PUT", "/api/schedules", [schedule("Show", now - hour, now + hour)])
    time.sleep(1)
    assert not status()["playing"]

    close = lambda off, limit: sorted(abs(e) for e in off)[len(off) * 9 // 10] < limit
    slack = float(os.environ.get("TEST_SLACK", "1"))

    # From the start, without the music.
    master.send(3, "Long.fseq")
    master.send(0, "Long.fseq")
    off = master.play("Long.fseq", ddp, 0, 3)
    assert len(off) > 100 and close(off, 40 * slack), off
    now = status()
    assert now["playing"] and now["master"] == "127.0.0.1" and not now["media"], now
    call("POST", "/api/stop", {}, expect=409)

    # The other player jumps, some packets come late, others not at all.
    off = master.play("Long.fseq", ddp, 400, 4, delays=(0.012, 0, 0.03, 0.004))
    assert close(off[20:], 40 * slack), off
    ddp.drain()
    time.sleep(1)
    assert len(ddp.drain()) > 30, "stopped with the packets"

    # Stopping something else is not for us, stopping this is, also twice.
    master.send(1, "Short.fseq")
    time.sleep(0.3)
    assert status()["playing"]
    master.send(1, "Long.fseq")
    master.send(1, "Long.fseq")
    wait(lambda s: not s["playing"], "the stop")
    assert ddp.drain()[-1] == 0, "no blackout"

    # Of two with one name, the newest plays. The list tells them apart.
    os.makedirs(os.path.join(folder, "2025"))
    twin = os.path.join(folder, "2025", "Short.fseq")
    with open(twin, "wb") as f:
        f.write(fseq(2, value=77))
    for age, length in ((-1000, 1000), (1000, 2000)):
        os.utime(twin, (time.time() + age,) * 2)
        listed = [f["path"] for f in call("GET", "/api/files") if f["name"] == "Short.fseq"]
        assert sorted(listed) == ["2025/Short.fseq", "sequences/Short.fseq"], listed
        master.send(0, "Short.fseq")
        wait(lambda s: s["playing"], "one of them")
        assert status()["durationMs"] == length, status()
        master.send(1, "Short.fseq")
        wait(lambda s: not s["playing"], "the stop")
    os.remove(twin)

    # Switched on during a sequence. The name need not be terminated.
    master.send(2, "Long.fseq", 200, 5.0, end=b"")
    off = master.play("Long.fseq", ddp, 200, 2)
    assert close(off[5:], 40 * slack), off

    # The next one follows without a stop, ends by itself, and stays ended.
    master.send(0, "Short.fseq")
    wait(lambda s: s.get("sequence") == "Short.fseq", "the next sequence")
    wait(lambda s: not s["playing"], "the end")
    master.send(2, "Short.fseq", 38, 0.95)
    time.sleep(0.3)
    assert not status()["playing"]
    # Played again.
    master.send(0, "Short.fseq")
    wait(lambda s: s["playing"], "the repeat")

    # Not here, then sent here while it plays.
    master.send(0, "Other.fseq")
    wait(lambda s: "Other.fseq, which is not on this player" in s["message"], "the message")
    assert not status()["playing"]
    upload("Other.fseq", fseq(20))
    end = time.time() + 8
    while not status()["playing"]:
        assert time.time() < end, status()
        master.send(2, "Other.fseq", 40, 1.0)
        time.sleep(0.25)
    assert not status()["message"], status()

    # Nonsense, media and names that lead elsewhere.
    for junk in (b"FPPD\x01", b"FPPD\x01\0\0", b"FPPD\x01\x0a\0" + bytes(10), b"FPPD\x01\x0b\0" + bytes(11), b"x" * 1400):
        master.sock.sendto(junk, ("127.0.0.1", 32320))
    master.send(1, "Other.wav", kind=1)
    master.send(2, "Other.fseq", 1 << 31, float("nan"))
    master.send(2, "Other.fseq", 0, float("inf"))
    master.send(2, "Other.fseq", 0, -5.0)
    time.sleep(0.3)
    assert status()["playing"] and status()["sequence"] == "Other.fseq", status()
    master.send(0, "../../etc/passwd")
    wait(lambda s: "passwd, which is not on this player" in s["message"], "the refusal")

    # Back to a player: stops, and runs its own schedule again.
    master.send(0, "Long.fseq")
    wait(lambda s: s["playing"], "the sequence")
    call("PUT", "/api/settings", {"follow": False})
    wait(lambda s: s["playing"], "the schedule")
    master.send(0, "Long.fseq")
    time.sleep(0.3)
    now = status()
    assert now["mode"] == "schedule" and now.get("sequence") != "Long.fseq", now


def main():
    for scenario in (web_interface, xlights_and_serial, remote_falcon, network, fpp_remote):
        run(scenario)
        print(scenario.__name__, "ok")
    port_taken()
    print("port_taken ok")


def player_command():
    command = shlex.split(sys.argv[1]) if len(sys.argv) == 2 else sys.argv[1:]
    if os.path.exists(command[-1]):
        command[-1] = os.path.abspath(command[-1])
    return command


def port_taken():
    """Without a port given, it moves on from one that is in use."""
    blocker = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        blocker.bind(("0.0.0.0", 8080))
        blocker.listen()
    except OSError:
        pass  # taken already, just as good
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as top, open(os.path.join(top, "out.txt"), "w+") as log:
        output = lambda: open(log.name, errors="replace").read()
        failed = subprocess.run(player_command() + [top, "--web=8080"], cwd=top, capture_output=True, timeout=60)
        assert failed.returncode == 1 and b"cannot open port 8080" in failed.stdout, failed
        player = subprocess.Popen(player_command() + [top, "--web"], cwd=top, stdout=log, stderr=log)
        try:
            end = time.time() + 30
            while "Web interface on port" not in output():
                assert player.poll() is None and time.time() < end, output()
                time.sleep(0.1)
            port = int(output().split("Web interface on port ")[1].split(",")[0])
            assert 8080 < port < 8090, port
            conn = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
            conn.request("GET", "/api/status")
            assert conn.getresponse().status == 200
        finally:
            player.kill()
            player.wait()
            blocker.close()


def run(scenario):
    command = player_command()
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as top:
        folder = os.path.join(top, "show")
        os.mkdir(folder)
        log = open(os.path.join(top, "out.txt"), "w+")
        env = dict(os.environ)
        if not WINDOWS:
            # For every scenario, so no test can touch the network of this machine.
            tools = os.path.join(top, "bin")
            os.mkdir(tools)
            with open(os.path.join(tools, "nmcli"), "w") as f:
                f.write(FAKE_NMCLI)
            os.chmod(os.path.join(tools, "nmcli"), 0o755)
            with open(os.path.join(tools, "network.json"), "w") as f:
                json.dump({"memory": {}, "disk": {}, "calls": []}, f)
            env["PATH"] = tools + os.pathsep + env.get("PATH", "")
        player = subprocess.Popen(command + [folder, f"--web={PORT}"], cwd=top, stdout=log, stderr=log, env=env)
        try:
            for _ in range(300):
                try:
                    status()
                    break
                except OSError:
                    assert player.poll() is None, "the player exited"
                    time.sleep(0.1)
            scenario(folder)
            if not WINDOWS:
                began = time.time()
                player.send_signal(signal.SIGTERM)
                assert player.wait(10) == 0, "unclean exit"
                assert time.time() - began < 5, "slow to stop"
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
