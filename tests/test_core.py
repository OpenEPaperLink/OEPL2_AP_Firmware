#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
# Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
"""The core (tests/host: a Linux process, sanitizers on) against the coordinator's own link and protocol code, with
simulated tags on a UDP radio. Every test has its own AP process, so they can run in parallel.
Needs: gcc, pip install cryptography pyserial, and a checkout of OEPL2_Coordinator (OEPL2_COORDINATOR=<path>, default:
next to this repository). Run: python3 tests/test_core.py"""
import os, queue, socket, struct, subprocess, sys, tempfile, threading, time, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
CORE = os.path.join(HERE, "..", "core")
COORD = os.environ.get("OEPL2_COORDINATOR", os.path.join(HERE, "..", "..", "OEPL2_Coordinator"))
sys.path.insert(0, os.path.join(COORD, "coordinator"))
import aplink  # noqa: E402
import proto  # noqa: E402

_dir = tempfile.TemporaryDirectory()


def build(name, *flags, extra=()):
    ap = os.path.join(_dir.name, name)
    subprocess.run(["gcc", "-g", "-O1", "-Wall", "-Wextra", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", *flags,
                    "-I" + CORE, "-I" + os.path.join(HERE, "host"), os.path.join(HERE, "host", "hal_host.c"), os.path.join(HERE, "host", "rtos.c"),
                    *(os.path.join(CORE, f + ".c") for f in ("engine", "link", "ota", "oepl1", "crypto", "claimcrypto", "aes", "scan")),
                    *extra, "-lpthread", "-o", ap], check=True)
    return ap




_ports = iter(range(20000 + os.getpid() % 4000 * 10, 20000 + os.getpid() % 4000 * 10 + 10))  # per process: tests run in parallel


def port(kind):
    for p in _ports:
        with socket.socket(socket.AF_INET, kind) as s:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            try:
                s.bind(("127.0.0.1", p))
            except OSError:
                continue
            return p
    raise OSError("no free port")


class Tag:
    """A simulated tag: one UDP socket on the AP's radio port."""
    def __init__(self, radio, mac, kt=None, ap=None):
        self.mac, self.kt, self.ap = proto.mac_bytes(mac), kt, ap
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(("127.0.0.1", 0)); self.s.connect(("127.0.0.1", radio))
        self.ctr, self.seq = 1000, 0
        self.ka = proto.ap_key(kt, ap) if kt else None

    def raw(self, frame):
        self.s.send(struct.pack("bB", -50, 200) + frame)

    def bcast(self, typ, body):
        self.seq += 1
        self.raw(proto.header(self.seq, self.mac) + bytes([typ]) + body)

    def sealed(self, typ, body, ctr=None):
        self.seq += 1
        if ctr is None:
            self.ctr += 1; ctr = self.ctr
        self.raw(proto.seal(self.ka, 2, self.seq, self.mac, self.ap, typ, ctr, body))
        return ctr

    def rx(self, timeout=4.0, types=None):
        """The next frame to this tag, or None."""
        end = time.monotonic() + timeout
        while (left := end - time.monotonic()) > 0:
            self.s.settimeout(left)
            try:
                f = self.s.recv(300)[2:]
            except socket.timeout:
                return None
            if f[5:13] != self.mac or f[1] != 0xCC:
                continue
            f = bytes([f[0] & ~0x20]) + f[1:] if f[3:5] == b"\x32\x4f" and f[21] < 0x40 else f
            if types and f[21] not in types:
                continue
            return f
        return None

    def rx_open(self, typ, timeout=4.0):
        f = self.rx(timeout, [typ])
        if f is None:
            return None
        from cryptography.hazmat.primitives.ciphers.aead import AESCCM
        ctr = struct.unpack("<I", f[22:26])[0]
        return AESCCM(self.ka, tag_length=8).decrypt(proto.nonce(f[13:21], ctr, 2), f[26:], f[:26])


class Base(unittest.TestCase):
    build = ("hostap",)

    @classmethod
    def setUpClass(cls):
        cls.AP = build(*cls.build)

    PSK = bytes(range(16))

    def start(self, psk=None, uptime=0):
        self.tcp, self.udp = port(socket.SOCK_STREAM), port(socket.SOCK_DGRAM)
        self.cfg = getattr(self, "cfg", None) or tempfile.mktemp(dir=_dir.name)
        if psk:
            with open(self.cfg, "wb") as f:
                f.write(b"x".ljust(33, b"\0") + b"\1" + psk)
        self.log = open(self.cfg + ".log", "ab")
        self.p = subprocess.Popen([self.AP, str(self.tcp), str(self.udp), self.cfg, str(uptime)], stderr=self.log,
                                  env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})
        self.target = "socket://127.0.0.1:%d" % self.tcp
        for _ in range(200):
            try:
                socket.create_connection(("127.0.0.1", self.tcp), 1).close()
                return
            except OSError:
                time.sleep(0.02)
        self.fail("AP did not start")

    def stop(self):
        rc = self.p.poll()
        self.p.kill(); self.p.wait(); self.log.close()
        self.assertIsNone(rc, "the AP stopped by itself: " + open(self.cfg + ".log").read()[-3000:])

    def tearDown(self):
        if getattr(self, "link", None):
            self.link.stop()
        self.stop()

    def connect(self, psk=None, wait=True):
        self.ev, self.ready, self.nsess = queue.Queue(), queue.Queue(), 0

        def sess(mac):
            self.nsess += 1
            return self.nsess
        self.link = aplink.APLink(self.target, psk or self.PSK, bytes(8), sess, self.ready.put,
                                  lambda l, t, p: self.ev.put((t, p)), lambda l: None, channel=25, txpower=8)
        self.link.start()
        if wait:
            self.ready.get(timeout=8)
            self.mac = self.link.mac
        return self.link

    def event(self, t, timeout=3):
        end = time.monotonic() + timeout
        while (left := end - time.monotonic()) > 0:
            try:
                k, p = self.ev.get(timeout=left)
            except queue.Empty:
                break
            if k == t:
                return p
        self.fail("no event %02x" % t)

    def none(self, t, timeout=0.4):
        end = time.monotonic() + timeout
        while (left := end - time.monotonic()) > 0:
            try:
                k, p = self.ev.get(timeout=left)
            except queue.Empty:
                return
            self.assertNotEqual(k, t, p)

    def tag(self, mac="0000021c0a0b0c11", give=True, last=0):
        t = Tag(self.udp, mac, os.urandom(16), self.mac)
        if give:
            self.link.send(aplink.M_TAG_SET, t.mac + t.ka + struct.pack("<I", last))
            self.link.send(aplink.M_TX_POWER, b"\x08"); self.event(aplink.E_TXPOWER)  # the AP has handled it
        return t


class Claim(Base):
    def test_claim(self):
        self.start()
        i = aplink.config_get(self.target)
        self.assertEqual((i["has_psk"], i["claimable"], i["chip"]), (False, True, "EFR32MG24"))
        lost = aplink.claim(self.target, "one")
        got = aplink.claim(self.target, "shed")
        self.assertNotEqual(lost["psk"], got["psk"])
        self.stop(); self.start()  # a restart forgets a claim no session confirmed
        self.assertTrue(aplink.config_get(self.target)["claimable"])
        got = aplink.claim(self.target, "shed")
        self.connect(got["psk"])
        self.link.stop()
        self.assertFalse(aplink.config_get(self.target)["claimable"])
        with self.assertRaisesRegex(ValueError, "already has a link key"):
            aplink.claim(self.target)
        self.stop(); self.start()  # stored, with the name
        self.assertIn(b"shed", open(self.cfg, "rb").read())
        self.connect(got["psk"])

    def test_old_claim_does_not_commit(self):
        """HELLO under claim 1, then claim 2, then SESSION under claim 1's keys: neither key may be stored."""
        self.start()
        a = aplink.claim(self.target)
        l = aplink.APLink(self.target, a["psk"], bytes(8), lambda m: 1, None, None, None)
        l.stream = aplink.open_stream(self.target); d = aplink.Deslip()
        l._handshake(d)
        l.stream.write(aplink.slip(aplink.L_CLAIM, bytes([9]) + bytes(31)))
        l.new_session()
        time.sleep(0.5); l.stream.close()
        self.assertFalse(aplink.config_get(self.target)["has_psk"])

    def test_window_and_refusals(self):
        self.start(uptime=601)
        self.assertFalse(aplink.config_get(self.target)["claimable"])
        with self.assertRaisesRegex(ValueError, "window"):
            aplink.claim(self.target)
        self.stop(); self.start()
        for pub in (bytes(32), b"\1" + bytes(31)):  # small order: refused
            r = aplink._request(self.target, aplink.L_CLAIM, pub, aplink.L_CLAIM_OK, 3)
            self.assertEqual((len(r), r[8]), (9, 3))
        with self.assertRaises(TimeoutError):  # CONFIG_SET is for USB
            aplink._request(self.target, aplink.L_CONFIG_SET, bytes([3, 16]) + self.PSK, aplink.L_CONFIG_OK, 0.7)
        self.assertFalse(aplink.config_get(self.target)["has_psk"])

    def test_wrong_psk(self):
        self.start(self.PSK)
        self.connect(bytes(16), wait=False)
        with self.assertRaises(queue.Empty):
            self.ready.get(timeout=2)


class Tags(Base):
    def setUp(self):
        self.start(self.PSK); self.connect()

    def test_ready(self):
        l = self.link
        self.assertTrue(l.marker.startswith("OEPL2-AP/mg24/uart-host/"))
        self.assertGreaterEqual(l.max_tags, 16); self.assertGreaterEqual(l.chunks, 8)
        self.assertEqual(self.event(aplink.E_TXPOWER), b"\x08")
        l.send(aplink.M_TX_POWER, struct.pack("b", 100)); self.assertEqual(self.event(aplink.E_TXPOWER), b"\x14")
        l.send(aplink.M_STATS); self.assertIn("link_bad", aplink.parse_stats(self.event(aplink.E_STATS)))
        with self.assertRaisesRegex(RuntimeError, "no update storage"):
            l.upload_firmware(bytes(100))

    def test_checkin(self):
        t = self.tag()
        ctr = t.sealed(0x57, b"\0" + bytes([2, 2, 30, 0]))  # interval 30 = the AP's default: nothing new, plain ACK
        f = t.rx(types=[0x06])
        s0 = proto._aes_block(t.ka, b"\x01" + proto.nonce(t.mac, ctr, 2) + b"\0\0")
        self.assertEqual(f[22:30], s0[8:16])
        ev = self.event(aplink.E_CHECKIN)
        self.assertEqual((ev[:8], struct.unpack("<I", ev[8:12])[0], ev[16:]), (t.mac, ctr, b"\0\2\2\x1e\0"))
        t.sealed(0x57, b"\0", ctr=ctr)  # replayed
        self.assertEqual(self.event(aplink.E_AUTHFAIL)[13], 2); self.assertIsNone(t.rx(0.2))
        self.link.send(aplink.M_CMD_SET, t.mac + struct.pack("<HHBB", 7, 60, 0, 3) + b"\x09ab"); time.sleep(0.1)
        ctr = t.sealed(0x57, b"\0")
        b = t.rx_open(0x52)
        self.assertEqual((struct.unpack("<IHH", b[:8]), b[10:]), ((ctr, 60, 7), b"\x09ab"))
        t.sealed(0x57, b"\0" + bytes([0x14, 2, 7, 0, 2, 2, 60, 0]))  # carried out: the command is gone
        self.assertIsNotNone(t.rx(types=[0x06]))

    def test_key_on_demand(self):
        t = self.tag(give=False)
        t.sealed(0x57, b"\0"); self.assertEqual(self.event(aplink.E_AUTHFAIL)[13], 1)
        self.link.send(aplink.M_TAG_SET, t.mac + t.ka + bytes(4)); time.sleep(0.1)
        t.sealed(0x57, b"\0"); self.assertIsNotNone(t.rx_open(0x52))

    def test_discover_join_rf(self):
        t = self.tag(); time.sleep(0.1)
        t.bcast(3, b"abcd\0"); self.assertEqual(t.rx_open(0x42)[:5], b"abcd\x19")
        self.assertEqual(self.event(aplink.E_DISCOVER)[10], 1)
        n = Tag(self.udp, "0000021c0a0b0c22")
        n.bcast(1, bytes(12)); self.assertEqual(n.rx(types=[2])[22:24], b"\x19\x03"); self.event(aplink.E_JOIN)
        self.link.send(aplink.M_JOIN_OPEN, b"\0"); time.sleep(0.1)
        n.bcast(1, bytes(12)); self.assertIsNone(n.rx(0.3)); self.none(aplink.E_JOIN)
        self.link.send(aplink.M_RF_ENABLE, b"\0"); time.sleep(0.1)
        t.bcast(3, b"abcd\0"); self.assertIsNone(t.rx(0.3))
        self.link.send(aplink.M_RF_ENABLE, b"\1"); time.sleep(0.1)
        t.bcast(3, b"efgh\0"); self.assertIsNotNone(t.rx_open(0x42))

    def test_identify(self):
        t = self.tag(); parts = [os.urandom(80), os.urandom(33)]; time.sleep(0.1)
        for i, p in enumerate(parts):
            t.sealed(0x55, bytes([i, 2]) + p)
        self.assertEqual(t.rx_open(0x56)[4], 3)
        ev = self.event(aplink.E_ASSOC); self.assertEqual((ev[:8], ev[10:]), (t.mac, b"".join(parts)))

    def test_identify_resend_after_done(self):
        """The tag missed the ASSOC_ACK and sends its parts again: no second, incomplete set (the identify loop), but an
        ACK with every part."""
        t = self.tag(); parts = [os.urandom(80), os.urandom(20)]; time.sleep(0.1)
        t.sealed(0x55, bytes([1, 2]) + parts[1])          # part 0 was lost: part 1 alone
        self.assertEqual(t.rx_open(0x56)[4], 2)
        for i, p in enumerate(parts):                      # round 2: an old tag sends both again
            t.sealed(0x55, bytes([i, 2]) + p)
        self.event(aplink.E_ASSOC)
        acks = [t.rx_open(0x56)[4], t.rx_open(0x56)[4]]  # one at the completion, one for the resent last part
        self.assertEqual(acks, [3, 3])                    # the last one the tag sees must say: all of it
        self.none(aplink.E_ASSOC)

    def test_identify_slots_full(self):
        """All identify slots held by unfinished identifies: the next tag gets ASSOC_ACK mask 0 (not silence), and a
        slot frees when one of them completes."""
        busy = [self.tag("0000021c0a0b0d%02x" % i) for i in range(4)]  # the host build has 4 slots (AP_ASSOC_SLOTS)
        late = self.tag("0000021c0a0b0dff"); time.sleep(0.1)
        parts = [os.urandom(80), os.urandom(10)]
        for t in busy:
            t.sealed(0x55, bytes([0, 2]) + parts[0])
        for i, p in enumerate(parts):
            late.sealed(0x55, bytes([i, 2]) + p)
        self.assertEqual(late.rx_open(0x56)[4], 0)
        self.none(aplink.E_ASSOC)
        busy[0].sealed(0x55, bytes([1, 2]) + parts[1])     # completes: its slot is free again
        self.assertEqual(busy[0].rx_open(0x56)[4], 3); self.event(aplink.E_ASSOC)
        for i, p in enumerate(parts):
            late.sealed(0x55, bytes([i, 2]) + p)
        self.assertEqual(late.rx_open(0x56)[4], 3)
        ev = self.event(aplink.E_ASSOC); self.assertEqual((ev[:8], ev[10:]), (late.mac, b"".join(parts)))

    def fetch(self, t, iid, img, flags, shift, psize):
        """Fetch an image as a tag does. The coordinator side answers EV_BLOCK_NEED from img."""
        self.link.send(aplink.M_IMG_INFO, struct.pack("<IIBB", iid, len(img), 0, flags))
        out = b""
        for block in range(-(-len(img) >> shift)):
            blen = min(1 << shift, len(img) - (block << shift)); n = -(-blen // psize); have = {}; mac = None
            for attempt in range(6):
                mask = sum(1 << i for i in range(n) if i not in have)
                ctr = t.sealed(0x53, struct.pack("<IHBBBBBQ", iid, block, shift, psize, 64, 0, 0, mask))
                end = time.monotonic() + 1.0
                while len(have) < n and time.monotonic() < end:
                    while not self.ev.empty():
                        k, p = self.ev.get()
                        if k == aplink.E_BLOCK_NEED:
                            i, first, cnt = struct.unpack("<IHB", p)
                            for c in range(first, first + cnt):
                                self.link.send(aplink.M_IMG_PUT, struct.pack("<IIBBI", iid, len(img), 0, flags, c * 1024) +
                                               img[c * 1024:c * 1024 + 1024])
                    f = t.rx(0.02, [0x05 if flags & 1 else 0x54])
                    if f is None:
                        continue
                    if flags & 1:
                        self.assertEqual(struct.unpack("<IH", f[22:28]), (iid, block)); mac = f[29:37]; have[f[28]] = f[37:]
                    else:
                        from cryptography.hazmat.primitives.ciphers.aead import AESCCM
                        b = AESCCM(t.ka, tag_length=8).decrypt(proto.nonce(f[13:21], struct.unpack("<I", f[22:26])[0], 2),
                                                               f[26:], f[:26])
                        have[b[6]] = b[7:]
                if len(have) == n:
                    break
            data = b"".join(have[i] for i in sorted(have))
            self.assertEqual(len(data), blen, "block %d" % block)
            if flags & 1:
                self.assertEqual(mac, proto.block_mac(t.ka, iid, block, data))
            out += data
        return out

    def test_image_encrypted(self):
        t = self.tag(); img = os.urandom(5000); time.sleep(0.1)
        self.assertEqual(self.fetch(t, 77, img, 0, 10, 80), img)

    def test_image_auth_only_4k(self):
        t = self.tag(); img = os.urandom(70001); time.sleep(0.1)  # larger than the 48 KB cache
        self.assertEqual(self.fetch(t, 78, img, 1, 12, 88), img)
        self.link.send(aplink.M_STATS); s = aplink.parse_stats(self.event(aplink.E_STATS))
        self.assertGreater(s["chunk_evict"], 10); self.assertEqual(s["link_bad"], 0)

    def test_oepl1(self):
        l1 = Tag(self.udp, "0000021c0a0b0c33")
        ping = b"\x21\xC8\x01" + struct.pack("<HHH", 0x4447, 0xFFFF, 0x4447) + l1.mac + bytes([0xED])
        l1.raw(ping); self.event(aplink.E_OEPL1); self.assertIsNone(l1.rx(0.2))  # mode 0: listen only
        self.link.send(0x31, struct.pack("<BH", 1, 5)); time.sleep(0.1)
        l1.raw(ping)
        f = l1.rx(); self.assertEqual((f[3:5], f[21:23]), (struct.pack("<H", 0x4447), b"\xEE\x19"))


class SmallTags(Tags):
    """The same with the EFR32MG21's limits: 8 KB image cache, 16 tags, one OEPL1 buffer."""
    build = ("hostap-small", "-DSMALL", "-DAP_MAX_CHUNKS=8", "-DAP_MAX_TAGS=16")

    def test_more_tags_than_fit(self):
        tags = [self.tag("0000021c0a0b%04x" % (0x100 + i)) for i in range(24)]; time.sleep(0.2)
        self.event(aplink.E_TAG_EVICTED)
        t = tags[0]  # dropped: the AP asks for its key again, and serves it
        t.sealed(0x57, b"\0"); self.assertEqual(self.event(aplink.E_AUTHFAIL)[13], 1)
        self.link.send(aplink.M_TAG_SET, t.mac + t.ka + bytes(4)); time.sleep(0.1)
        t.sealed(0x57, b"\0"); self.assertIsNotNone(t.rx_open(0x52))

    def test_tags_that_live_here_survive_visitors(self):
        # 12 tags check in here; then 20 other tags' keys arrive (scans from tags that live on other APs, key on
        # demand). The table holds 16: the visitors push out each other, not the 12
        home = [self.tag("0000021c0a0c%04x" % (0x100 + i)) for i in range(12)]
        for t in home:
            t.sealed(0x57, b"\0"); self.assertIsNotNone(t.rx(types=[0x06, 0x52]))
        for i in range(20):
            self.link.send(aplink.M_TAG_SET, bytes.fromhex("0000021c0a0d%04x" % (0x100 + i)) + bytes(16) + bytes(4))
        time.sleep(0.3)
        for t in home:
            t.sealed(0x57, b"\0")
            self.assertIsNotNone(t.rx(types=[0x06, 0x52]), "%s lost its key to a visitor" % t.mac.hex())


class Scan(Base):
    """M_SCAN. In the host build channel 20 is loud half of the time, and frames arrive whatever the channel."""
    setUp = Tags.setUp

    def scan(self, chans, per, slice_, gap):
        self.link.send(0x35, struct.pack("<IHBH", sum(1 << c for c in chans), per, slice_, gap))

    def result(self, timeout=8):
        p = self.event(0xB4, timeout); self.assertEqual(len(p), 40)
        ch, fl, listen, n, busy, avg, mx = struct.unpack("<BBHHHbb", p[:10])
        return dict(ch=ch, own=fl & 1, last=fl >> 1 & 1, stopped=fl >> 2 & 1, listen=listen, n=n, busy=busy, avg=avg, max=mx,
                    hist=list(p[10:18]), groups=[struct.unpack("<HIb", p[18 + 7 * i:25 + 7 * i]) for i in range(3)])

    def test_channels(self):
        other = Tag(self.udp, "0000021c0a0b0cff", bytes(16), bytes(8)); stop = threading.Event()

        def air():
            while not stop.wait(0.004):
                other.raw(bytes.fromhex("61880162 1a00001234".replace(" ", "")) + bytes(20))  # Zigbee: no MAC security
                other.raw(bytes.fromhex("69980162 1a00001234".replace(" ", "")) + bytes(30))  # Thread: with
                other.sealed(0x57, b"\0")                                                    # another OEPL2 network
        th = threading.Thread(target=air, daemon=True); th.start()
        self.addCleanup(th.join, 5); self.addCleanup(stop.set)  # the last one added runs first
        self.scan((15, 20, 25), 300, 50, 5); r = [self.result() for _ in range(3)]
        stop.set(); th.join(5)  # before tearDown stops the AP
        self.assertEqual([(x["ch"], x["own"], x["last"], x["stopped"]) for x in r], [(15, 0, 0, 0), (20, 0, 0, 0), (25, 1, 1, 0)])
        for x in r:
            self.assertGreater(x["n"], 100); self.assertGreaterEqual(x["listen"], 150)
            for (n, air_us, mx), size in zip(x["groups"], (29, 39, 0)):
                self.assertGreater(n, 5, x); self.assertEqual(mx, -50)
                if size: self.assertEqual(air_us, n * (size + 8) * 32)
        self.assertEqual((r[0]["busy"], r[0]["avg"], r[0]["hist"]), (0, -97, [255] + [0] * 7))
        self.assertAlmostEqual(r[1]["busy"] / r[1]["n"], 0.5, delta=0.02); self.assertEqual(r[1]["max"], -50)
        self.assertAlmostEqual(r[1]["hist"][5], 128, delta=4)

    def test_with_a_tag(self):
        t = Tags.tag(self); t0 = time.monotonic()
        self.scan((15,), 300, 100, 5); self.assertEqual(self.result()["last"], 1)
        self.assertLess(time.monotonic() - t0, 2)  # only knowing a tag's key doesn't slow it down
        t.sealed(0x57, b"\0"); self.assertIsNotNone(t.rx(types=[0x52, 0x06]))
        t0 = time.monotonic(); missed = asked = 0
        self.scan((15, 20), 40, 100, 5)  # more than allowed with tags: becomes 20 ms, once per second
        done = []
        while len(done) < 2 and time.monotonic() - t0 < 12:
            asked += 1; got = None
            for _ in range(3):  # as a real tag: three attempts back to back
                t.sealed(0x57, b"\0"); got = got or t.rx(0.008, [0x52, 0x06])
            missed += got is None and t.rx(0.03, [0x52, 0x06]) is None
            time.sleep(0.4)
            while not self.ev.empty():
                k, p = self.ev.get()
                if k == 0xB4: done.append(p)
        self.assertEqual([p[0] for p in done], [15, 20]); self.assertGreater(time.monotonic() - t0, 3)
        self.assertGreater(asked, 5); self.assertLessEqual(missed, 1)

    def test_stop(self):
        self.scan(range(11, 27), 5000, 50, 5); time.sleep(0.3); self.scan((), 0, 0, 0)
        r = self.result(); self.assertEqual((r["ch"], r["last"], r["stopped"]), (11, 1, 1)); self.none(0xB4)
        self.scan((26,), 60, 20, 5); r = self.result(); self.assertEqual((r["ch"], r["last"], r["stopped"]), (26, 1, 0))


class SlowLink(Base):
    """A link that needs 90 ms per chunk (115200 baud), and a tag that waits 8 times per block, as real ones do."""
    build = ("hostap-slow", "-DSMALL", "-DAP_MAX_CHUNKS=8", "-DAP_MAX_TAGS=16", "-DAP_NEED_REPEAT_MS=300")
    setUp = Tags.setUp

    def test_image(self):
        t = self.tag(); img = os.urandom(11840); iid = 90; time.sleep(0.1); todo = queue.Queue(); sent = []

        def coordinator():
            while (c := todo.get()) is not None:
                time.sleep(0.09); sent.append(c)
                self.link.send(aplink.M_IMG_PUT, struct.pack("<IIBBI", iid, len(img), 0, 1, c * 1024) + img[c * 1024:c * 1024 + 1024])
        th = threading.Thread(target=coordinator, daemon=True); th.start()
        self.addCleanup(th.join, 5); self.addCleanup(todo.put, None)
        self.link.send(aplink.M_IMG_INFO, struct.pack("<IIBB", iid, len(img), 0, 1))
        out = b""
        for block in range(3):
            n = -(-min(4096, len(img) - block * 4096) // 88); have = {}; waits = 0
            while len(have) < n:
                t.sealed(0x53, struct.pack("<IHBBBBBQ", iid, block, 12, 88, 64, 0, 0, sum(1 << i for i in range(n) if i not in have)))
                end = time.monotonic() + 0.125; waits += 1; self.assertLessEqual(waits, 8, "block %d came too late" % block)
                while time.monotonic() < end and len(have) < n:
                    while not self.ev.empty():
                        k, p = self.ev.get()
                        if k == aplink.E_BLOCK_NEED:
                            i, first, cnt = struct.unpack("<IHB", p)
                            for c in range(first, first + cnt): todo.put(c)
                    f = t.rx(0.01, [0x05])
                    if f is not None and f[26:28] == struct.pack("<H", block): have[f[28]] = f[37:]; end = time.monotonic() + 0.125
            out += b"".join(have[i] for i in sorted(have))
        self.assertEqual(out, img)
        self.assertLessEqual(len(sent), 15, "12 chunks, and hardly any twice (a busy computer may delay one)")


class Efr32(Base):
    """An EFR32MG24's settings, updates and stage2 (platforms/efr32) on simulated flash, updated by the coordinator."""
    EFR = os.path.join(HERE, "..", "platforms", "efr32")
    EXEC, NEW = 0x8000, 0x78000  # in the flash file
    OLD_APP = os.urandom(20000)

    @classmethod
    def setUpClass(cls):
        cls.AP = build("hostap-efr32", "-DEFR32_FLASH", "-DAP_CHIP=24", "-Wno-int-to-pointer-cast", "-Wno-pointer-to-int-cast", "-I" + cls.EFR,
                       "-I" + os.path.join(cls.EFR, "stage2"),
                       extra=[os.path.join(cls.EFR, *p) for p in (("app", "settings.c"), ("app", "ota_efr32.c"), ("stage2", "update.c"))])

    def image(self, link="uart-host", chip=24, app=None):
        sys.path.insert(0, self.EFR)
        import image
        app = app or struct.pack("<II", 0x20001000, 0x08008401) + os.urandom(30000) + b"OEPL2-AP/mg%d/%s/030d\0" % (chip, link.encode())
        return image.update(app, chip, 0x08008000 if chip == 24 else 0x6000)

    def flash(self, a, n):
        with open(self.cfg, "rb") as f:
            f.seek(a); return f.read(n)

    def restart(self):
        """The AP restarts by itself after an update; start it again as the chip would."""
        self.link.stop(); self.assertEqual(self.p.wait(5), 42); self.log.close(); self.start()

    def setUp(self):
        self.start()
        with open(self.cfg, "r+b") as f:
            f.seek(self.EXEC); f.write(self.OLD_APP)
        self.psk = aplink.claim(self.target, "shed")["psk"]
        self.connect(self.psk)

    def test_update(self):
        img = self.image()
        self.assertIn("mg24/uart-host/030d", self.link.upload_firmware(img))
        self.assertEqual(self.flash(self.EXEC, 20000), self.OLD_APP)  # until the restart
        self.restart()
        self.assertEqual(self.flash(self.EXEC, len(img) - 64), img[64:])
        self.connect(self.psk)  # the key survived; the session confirms
        time.sleep(0.2); self.link.stop()
        for _ in range(2):
            self.stop(); self.start()
            self.assertEqual(self.flash(self.EXEC, len(img) - 64), img[64:])
        self.connect(self.psk); self.link.upload_firmware(self.image()); self.restart()  # and again

    def test_rollback(self):
        self.link.upload_firmware(self.image()); self.restart()  # on trial
        self.stop(); self.start()  # restarts before any session
        self.assertEqual(self.flash(self.EXEC, 20000), self.OLD_APP)
        self.connect(self.psk)

    def test_refused(self):
        good = self.image(); bad = bytearray(good); bad[9000] ^= 1
        for img, why in ((self.image(link="uart1-c6"), "refused"), (self.image(chip=21), "MG21"), (bytes(bad), "SHA-256"),
                         (good[:-4], "header"), (b"\xe9" + bytes(5003), "not an EFR32"), (good + bytes(500000), "does not fit"),
                         (self.image(app=bytes(4000)), "marker"),
                         (self.image(app=bytes(4000) + b"OEPL2-AP/mg24/uart-host/030d\0"), "vector table")):
            with self.assertRaisesRegex(RuntimeError, why):
                self.link.upload_firmware(img)
        self.link.stop(); self.stop(); self.start()
        self.assertEqual(self.flash(self.EXEC, 20000), self.OLD_APP)


if __name__ == "__main__":
    unittest.main(warnings="ignore")
