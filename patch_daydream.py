#!/usr/bin/env python3
"""
patch_daydream.py - turn Google Daydream apps into Meta Quest 3 builds. One tool for every app; it recognises which one it got.

  Mekorama VR            its own tailored patch (card import, 6DoF controller, hand tracking)
  any other app          experimental: replaces Google's libgvr.so with the OpenXR bridge and makes the app immersive

  python patch_daydream.py --original Mekorama_VR.apk --project "C:\\...\\xrtest" --install
  python patch_daydream.py --original Wonderglade.zip --project "C:\\...\\xrtest" --install

Run it with no arguments for a window:  python patch_daydream.py

Requirements: Python 3.8+,  pip install cryptography pyelftools dnfile
Keep the "signing" folder next to this script: it holds the key that lets updates install over earlier builds.
"""
import argparse
import base64
import datetime
import hashlib
import io
import tempfile
import os
import re
import struct
import subprocess
import sys
import zipfile
import zlib

try:
    from cryptography import x509
    from cryptography.x509.oid import NameOID
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import rsa
    from cryptography.hazmat.primitives.serialization import pkcs7
except ImportError:
    sys.exit("The 'cryptography' package is missing.  Install it with:   pip install cryptography")

KNOWN_ORIGINAL_SHA256 = "bc0b5b5356598dd5c2462cbf40b0c50606e49b1a571a79f59ccfef5f32cdabc8"
PACKAGE = "com.martinmagni.mekorama.vr"
ABI_DIR = "lib/armeabi-v7a/"
SHIM_LIBS = ["libqvr.so", "libqlesv2.so", "libopenxr_loader.so", "libc++_shared.so"]
NEEDED_REDIRECTS = {b"libgvr.so": b"libqvr.so", b"libGLESv2.so": b"libqlesv2.so"}
NONE = 0xFFFFFFFF


def say(msg):
    print(msg)
    sys.stdout.flush()


def die(msg):
    sys.exit("\nERROR: " + msg)


# ======================================================================================= dex
class Dex:
    def __init__(self, data):
        self.d = bytearray(data)
        if self.d[:4] != b"dex\n":
            die("classes.dex is not a dex file")
        u = self.u32
        self.sid_size, self.sid_off = u(56), u(60)
        self.tid_off = u(68)
        self.mid_size, self.mid_off = u(88), u(92)
        self.cd_size, self.cd_off = u(96), u(100)

    def u32(self, o):
        return struct.unpack_from("<I", self.d, o)[0]

    def uleb(self, o):
        r = s = 0
        while True:
            b = self.d[o]
            o += 1
            r |= (b & 0x7F) << s
            s += 7
            if not b & 0x80:
                return r, o

    def string(self, i):
        o = self.u32(self.sid_off + 4 * i)
        _, o = self.uleb(o)
        e = self.d.index(b"\0", o)
        return bytes(self.d[o:e]).decode("utf8", "replace")

    def type_name(self, i):
        return self.string(self.u32(self.tid_off + 4 * i))

    def find_code(self, cls, method):
        """file offset of the first instruction of cls.method (all overloads returned)"""
        found = []
        for i in range(self.cd_size):
            ci, _a, _s, _i, _src, _ann, cdata, _sv = struct.unpack_from("<8I", self.d, self.cd_off + 32 * i)
            if not cdata or self.type_name(ci) != cls:
                continue
            o = cdata
            sf, o = self.uleb(o)
            inf, o = self.uleb(o)
            dm, o = self.uleb(o)
            vm, o = self.uleb(o)
            for _ in range(sf + inf):
                _, o = self.uleb(o)
                _, o = self.uleb(o)
            idx = 0
            for n in range(dm + vm):
                if n == dm:
                    idx = 0
                diff, o = self.uleb(o)
                idx += diff
                _acc, o = self.uleb(o)
                code, o = self.uleb(o)
                _c, _p, name = struct.unpack_from("<HHI", self.d, self.mid_off + 8 * idx)
                if code and self.string(name) == method:
                    found.append(code + 16)
        return found

    def patch(self, cls, method, expect, new):
        """replace bytes at the start of cls.method; 'expect' is a hex string with optional '..' wildcards"""
        offs = self.find_code(cls, method)
        if len(offs) != 1:
            die("could not find %s.%s in classes.dex (found %d). Is this the original Mekorama_VR.apk?"
                % (cls, method, len(offs)))
        o = offs[0]
        new_b = bytes.fromhex(new)
        cur = bytes(self.d[o:o + len(new_b)]).hex()
        # wildcard-aware compare, byte by byte
        exp_bytes = [expect[i:i + 2] for i in range(0, len(expect), 2)]
        cur_bytes = [cur[i:i + 2] for i in range(0, len(cur), 2)]
        ok = len(exp_bytes) == len(cur_bytes) and all(e == ".." or e == c for e, c in zip(exp_bytes, cur_bytes))
        if not ok:
            die("unexpected code at %s.%s (found %s, expected %s). Is this the original Mekorama_VR.apk?"
                % (cls, method, cur, expect))
        self.d[o:o + len(new_b)] = new_b

    def finish(self):
        self.d[12:32] = hashlib.sha1(bytes(self.d[32:])).digest()
        self.d[8:12] = struct.pack("<I", zlib.adler32(bytes(self.d[12:])) & 0xFFFFFFFF)
        return bytes(self.d)


# (class, method, expected bytes at start, replacement bytes)
DEX_PATCHES = [
    # DaydreamUtils.isDaydreamPhone(): "sget-boolean v0, <override>"  ->  "const/4 v0,1 ; return v0"
    ("Lcom/google/vr/ndk/base/DaydreamUtils;", "isDaydreamPhone", "6300....", "12100f00"),
    # GvrLayout$PresentationHelper.isValidExternalDisplay(Display): always false (avoids a null crash on Quest)
    ("Lcom/google/vr/ndk/base/GvrLayout$PresentationHelper;", "isValidExternalDisplay", "6e10253e0300", "12000f000000"),
    # repackager's first-run popup ("Close and don't show again" dialog / toast): return immediately.
    # (the modal dialog grabs the VR input focus, so on a fresh install the controller can't be used until a restart)
    ("L\u5104;", "\u4e09", "1202", "0e00"),
    # six copies of the anti-tamper signature check: "const v2,hash" -> "return-void ; nop ; nop"
    ("Landroid/support/v4/app/BaseFragmentActivityDonut;", "NCTVYQKDWDJISUYKJIJZPWNLWLUHE", "14023715ed74", "0e0000000000"),
    ("Lcom/google/android/gms/common/api/GoogleApiActivity;", "KGTJKHODCJUUH", "14023715ed74", "0e0000000000"),
    ("Lcom/martinmagni/mekorama/Mekorama;", "EKKCPOCSRGIQGXEJ", "14023715ed74", "0e0000000000"),
    ("Lcom/martinmagni/mekorama/Transition;", "MAWQDBKUDZSPRPTALMUAPGZAQU", "14023715ed74", "0e0000000000"),
    ("Lcom/martinmagni/mekorama/TransitionTo2D;", "BITCKEVFLBLPJGEGSZ", "14023715ed74", "0e0000000000"),
    ("Lcom/martinmagni/mekorama/TransitionToVR;", "IIPCZTTRLXCZTETMBCELPHYWY", "14023715ed74", "0e0000000000"),
    # card import inside VR: the game then calls vr_enter(), which needs Google VR Services and would crash on Quest
    ("Lcom/martinmagni/mekorama/Mekorama;", "vr_enter", "1a00445e", "0e000000"),
]


def patch_dex(data):
    dex = Dex(data)
    for cls, meth, exp, new in DEX_PATCHES:
        dex.patch(cls, meth, exp, new)
    return dex.finish()


# ======================================================================================= ELF
def retarget_needed(data):
    """rewrite DT_NEEDED names of a 32-bit ELF (same-length replacements); returns (bytes, [changes])"""
    d = bytearray(data)
    if d[:4] != b"\x7fELF" or d[4] != 1:
        die("libmekorama.so is not a 32-bit ELF")
    shoff = struct.unpack_from("<I", d, 32)[0]
    shentsize, shnum, _shstr = struct.unpack_from("<HHH", d, 46)
    secs = [struct.unpack_from("<10I", d, shoff + i * shentsize) for i in range(shnum)]
    changes = []
    for s in secs:
        sh_type, off, size, link = s[1], s[4], s[5], s[6]
        if sh_type != 6:  # SHT_DYNAMIC
            continue
        stro = secs[link][4]
        for k in range(0, size, 8):
            tag, val = struct.unpack_from("<iI", d, off + k)
            if tag == 0:
                break
            if tag != 1:  # DT_NEEDED
                continue
            p = stro + val
            e = d.index(b"\0", p)
            name = bytes(d[p:e])
            if name in NEEDED_REDIRECTS:
                new = NEEDED_REDIRECTS[name]
                if len(new) != len(name):
                    die("internal error: replacement name has a different length")
                d[p:e] = new
                changes.append((name.decode(), new.decode()))
    return bytes(d), changes


# (file offset = address, original bytes, new bytes) in libmekorama.so: the VR import page gets the 2D mode's two scan buttons,
# and both work without leaving VR (leaving VR needs Google VR Services, which the Quest doesn't have, and crashed).
LIB_PATCHES = [
    (0x6D79A, "1b78", "0023"),                  # draw_menu: draw the 2D page (camera + image buttons) instead of "Exit VR"
    (0x77EE6, "1b78", "0023"),                  # step: a tap on those buttons takes the 2D import path while staying in VR
    (0x77F04, "411e48424841", "012802d00020"),  # image picker (button 2): call it; camera (button 1): only wait, libqvr scans
    (0x7DE8E, "cf4b", "0023"),                  # controller: no extra 1-unit forward push on top of its position (6DoF)
]


def patch_game_code(data):
    d = bytearray(data)
    for off, old, new in LIB_PATCHES:
        n = len(old) // 2
        if bytes(d[off:off + n]).hex() != old:
            die("unexpected code in libmekorama.so at %#x. Is this the original Mekorama_VR.apk?" % off)
        d[off:off + n] = bytes.fromhex(new)
    return bytes(d)


def check_arm32(name, data):
    if data[:4] != b"\x7fELF" or data[4] != 1 or struct.unpack_from("<H", data, 18)[0] != 40:
        die("%s is not a 32-bit ARM library (armeabi-v7a). Build the Android Studio project with "
            "abiFilters = armeabi-v7a." % name)


# ======================================================================================= binary manifest
class AXML:
    def __init__(self, data):
        t, _h, _s = struct.unpack_from("<HHI", data, 0)
        if t != 3:
            die("AndroidManifest.xml is not binary XML")
        o = 8
        _t, _h, sz = struct.unpack_from("<HHI", data, o)
        sc, stc, fl, so, _sto = struct.unpack_from("<IIIII", data, o + 8)
        if fl & 0x100 or stc:
            die("unsupported string pool format in manifest")
        self.flags = fl
        offs = struct.unpack_from("<%dI" % sc, data, o + 28)
        base = o + so
        self.strings = []
        for off in offs:
            p = base + off
            ln = struct.unpack_from("<H", data, p)[0]
            p += 2
            if ln & 0x8000:
                ln = ((ln & 0x7FFF) << 16) | struct.unpack_from("<H", data, p)[0]
                p += 2
            self.strings.append(data[p:p + ln * 2].decode("utf-16le"))
        o += sz
        self.resmap = []
        t, _h, sz = struct.unpack_from("<HHI", data, o)
        if t == 0x180:
            self.resmap = list(struct.unpack_from("<%dI" % ((sz - 8) // 4), data, o + 8))
            o += sz
        self.nodes = []
        while o < len(data):
            t, _h, sz = struct.unpack_from("<HHI", data, o)
            ln, cm = struct.unpack_from("<II", data, o + 8)
            body = data[o + 16:o + sz]
            n = {"type": t, "line": ln, "comment": cm}
            if t == 0x102:
                ns, name, _as, _asz, ac, idx, cls, sty = struct.unpack_from("<IIHHHHHH", body, 0)
                n.update(ns=ns, name=name, idIndex=idx, classIndex=cls, styleIndex=sty, attrs=[])
                for i in range(ac):
                    ans, an, raw, _vs, _r0, dt, dat = struct.unpack_from("<IIIHBBI", body, 20 + 20 * i)
                    n["attrs"].append(dict(ns=ans, name=an, raw=raw, dt=dt, data=dat))
            elif t == 0x103:
                ns, name = struct.unpack_from("<II", body, 0)
                n.update(ns=ns, name=name)
            elif t in (0x100, 0x101):
                pfx, uri = struct.unpack_from("<II", body, 0)
                n.update(prefix=pfx, uri=uri)
            else:
                n["raw"] = body
            self.nodes.append(n)
            o += sz

    def build(self):
        blobs, offs, pos = [], [], 0
        for s in self.strings:
            b = s.encode("utf-16le")
            ln = len(s)
            hdr = struct.pack("<H", ln) if ln < 0x8000 else struct.pack("<HH", 0x8000 | (ln >> 16), ln & 0xFFFF)
            rec = hdr + b + b"\0\0"
            offs.append(pos)
            blobs.append(rec)
            pos += len(rec)
        pool = b"".join(blobs)
        while len(pool) % 4:
            pool += b"\0"
        so = 28 + 4 * len(self.strings)
        sp = struct.pack("<HHIIIIII", 1, 28, so + len(pool), len(self.strings), 0, self.flags & ~0x100, so, 0)
        sp += struct.pack("<%dI" % len(offs), *offs) + pool
        rm = b""
        if self.resmap:
            rm = struct.pack("<HHI", 0x180, 8, 8 + 4 * len(self.resmap)) + struct.pack("<%dI" % len(self.resmap), *self.resmap)
        out = b""
        for n in self.nodes:
            t = n["type"]
            if t == 0x102:
                a = b"".join(struct.pack("<IIIHBBI", x["ns"], x["name"], x["raw"], 8, 0, x["dt"], x["data"]) for x in n["attrs"])
                body = struct.pack("<IIHHHHHH", n["ns"], n["name"], 0x14, 0x14, len(n["attrs"]), n["idIndex"], n["classIndex"], n["styleIndex"]) + a
            elif t == 0x103:
                body = struct.pack("<II", n["ns"], n["name"])
            elif t in (0x100, 0x101):
                body = struct.pack("<II", n["prefix"], n["uri"])
            else:
                body = n["raw"]
            out += struct.pack("<HHIII", t, 16, 16 + len(body), n["line"], n["comment"]) + body
        return struct.pack("<HHI", 3, 8, 8 + len(sp) + len(rm) + len(out)) + sp + rm + out


CAMERA_PERMISSIONS = ("android.permission.CAMERA", "horizonos.permission.HEADSET_CAMERA")


def patch_manifest(data):
    a = AXML(data)
    at = len(a.resmap)

    def remap(i):
        return i if i == NONE or i < at else i + 1

    a.strings.insert(at, "version")      # attribute name (android:version, resource id 0x01010519)
    a.resmap.append(0x01010519)
    for n in a.nodes:
        for k in ("ns", "name", "prefix", "uri"):
            if k in n:
                n[k] = remap(n[k])
        for x in n.get("attrs", []):
            x["ns"], x["name"], x["raw"] = remap(x["ns"]), remap(x["name"]), remap(x["raw"])
            if x["dt"] == 3:
                x["data"] = remap(x["data"])

    def S(s):
        if s not in a.strings:
            a.strings.append(s)
        return a.strings.index(s)

    def find(name):
        return a.strings.index(name)

    andns = next((n["attrs"][0]["ns"] for n in a.nodes if n["type"] == 0x102 and n["attrs"] and n["attrs"][0]["ns"] != NONE), None)
    if andns is None:
        die("manifest has no android: attributes")

    def attr_str(name, val):
        v = S(val)
        return dict(ns=andns, name=find(name), raw=v, dt=3, data=v)

    def elem(tag, attrs):
        base = dict(line=0, comment=NONE)
        return [dict(base, type=0x102, ns=NONE, name=S(tag), idIndex=0, classIndex=0, styleIndex=0, attrs=attrs),
                dict(base, type=0x103, ns=NONE, name=S(tag))]

    def tag(n):
        return a.strings[n["name"]]

    def last_end(t):
        idx = None
        for i, n in enumerate(a.nodes):
            if n["type"] == 0x103 and tag(n) == t:
                idx = i
        if idx is None:
            die("manifest has no <%s> element" % t)
        return idx

    ins = []
    perms = []
    for p in ("org.khronos.openxr.permission.OPENXR", "org.khronos.openxr.permission.OPENXR_SYSTEM",
              "android.permission.REORDER_TASKS", "com.oculus.permission.HAND_TRACKING") + CAMERA_PERMISSIONS:
        perms += elem("uses-permission", [attr_str("name", p)])
    ins.append((last_end("uses-permission") + 1, perms))
    ins.append((last_end("uses-feature") + 1, elem("uses-feature", [
        attr_str("name", "android.hardware.vr.headtracking"),
        dict(ns=andns, name=find("required"), raw=NONE, dt=0x12, data=0),
        dict(ns=andns, name=find("version"), raw=NONE, dt=0x10, data=1)])))
    ins.append((last_end("uses-feature") + 1, elem("uses-feature", [       # needed for the headset cameras
        attr_str("name", "com.oculus.feature.PASSTHROUGH"),
        dict(ns=andns, name=find("required"), raw=NONE, dt=0x12, data=0)])))
    ins.append((last_end("uses-feature") + 1, elem("uses-feature", [       # hand tracking (controllers still work)
        attr_str("name", "oculus.software.handtracking"),
        dict(ns=andns, name=find("required"), raw=NONE, dt=0x12, data=0)])))
    app_i = next(i for i, n in enumerate(a.nodes) if n["type"] == 0x102 and tag(n) == "application")
    ins.append((app_i + 1, elem("meta-data", [attr_str("name", "com.oculus.supportedDevices"), attr_str("value", "all")])))
    best, cur = None, None                    # (score, position) of the intent-filter that launches the app
    for i, n in enumerate(a.nodes):
        if n["type"] == 0x102 and tag(n) == "intent-filter":
            cur = {"main": False, "daydream": False, "end": i + 1}
        elif cur is not None and n["type"] == 0x102 and tag(n) in ("action", "category") and n["attrs"]:
            value = a.strings[n["attrs"][0]["raw"]]
            cur["main"] |= value == "android.intent.action.MAIN"
            cur["daydream"] |= value == "com.google.intent.category.DAYDREAM"
        elif cur is not None and n["type"] == 0x103 and tag(n) == "intent-filter":
            score = 2 * cur["main"] + cur["daydream"]
            if cur["main"] and (best is None or score > best[0]):
                best = (score, i)             # insert just before </intent-filter>
            cur = None
    if best is None:
        die("launcher intent-filter not found in manifest")
    cat_end = best[1] - 1
    ins.append((cat_end + 1, elem("category", [attr_str("name", "com.oculus.intent.category.VR")])))
    for pos, nodes in sorted(ins, key=lambda t: -t[0]):
        a.nodes[pos:pos] = nodes
    return a.build()


# ======================================================================================= signing (v1 / JAR)
def load_or_create_key(key_dir):
    os.makedirs(key_dir, exist_ok=True)
    kp, cp = os.path.join(key_dir, "signing_key.pem"), os.path.join(key_dir, "signing_cert.pem")
    if os.path.exists(kp) and os.path.exists(cp):
        key = serialization.load_pem_private_key(open(kp, "rb").read(), password=None)
        cert = x509.load_pem_x509_certificate(open(cp, "rb").read())
        return key, cert, False
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "MekoramaQuestLocalKey")])
    now = datetime.datetime(2024, 1, 1)
    cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
            .serial_number(x509.random_serial_number()).not_valid_before(now)
            .not_valid_after(now + datetime.timedelta(days=36500)).sign(key, hashes.SHA256()))
    open(kp, "wb").write(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
    open(cp, "wb").write(cert.public_bytes(serialization.Encoding.PEM))
    return key, cert, True


def _wrap(line):
    b = line.encode()
    out, first = [], True
    while len(b) > (72 if first else 71):
        n = 72 if first else 71
        out.append(b[:n])
        b = b[n:]
        first = False
    out.append(b)
    return b"\r\n ".join(out) + b"\r\n"


def write_signed_apk(out_path, entries, key, cert):
    """entries: list of (name, data, compress_type, external_attr)"""
    mf = b"Manifest-Version: 1.0\r\nCreated-By: 1.0 (Android)\r\n\r\n"
    sfe = b""
    for n, data, _c, _e in entries:
        dg = base64.b64encode(hashlib.sha256(data).digest()).decode()
        sec = _wrap("Name: " + n) + _wrap("SHA-256-Digest: " + dg) + b"\r\n"
        mf += sec
        sfe += _wrap("Name: " + n) + _wrap("SHA-256-Digest: " + base64.b64encode(hashlib.sha256(sec).digest()).decode()) + b"\r\n"
    sf = (b"Signature-Version: 1.0\r\nCreated-By: 1.0 (Android)\r\nSHA-256-Digest-Manifest: "
          + base64.b64encode(hashlib.sha256(mf).digest()) + b"\r\n\r\n" + sfe)
    rsa_blob = (pkcs7.PKCS7SignatureBuilder().set_data(sf).add_signer(cert, key, hashes.SHA256())
                .sign(serialization.Encoding.DER, [pkcs7.PKCS7Options.DetachedSignature, pkcs7.PKCS7Options.NoCapabilities]))
    with zipfile.ZipFile(out_path, "w") as z:
        for n, data in (("META-INF/MANIFEST.MF", mf), ("META-INF/CERT.SF", sf), ("META-INF/CERT.RSA", rsa_blob)):
            zi = zipfile.ZipInfo(n, date_time=(2020, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, data)
        for n, data, ct, ea in entries:
            zi = zipfile.ZipInfo(n, date_time=(2020, 1, 1, 0, 0, 0))
            zi.compress_type = ct
            zi.external_attr = ea
            z.writestr(zi, data)


# ======================================================================================= main
def load_shims(build):
    """returns {libname: bytes} from an APK, or a folder containing the .so files"""
    libs = {}
    if os.path.isdir(build):
        for name in SHIM_LIBS:
            for cand in (os.path.join(build, name), os.path.join(build, "lib", "armeabi-v7a", name),
                         os.path.join(build, "armeabi-v7a", name)):
                if os.path.exists(cand):
                    libs[name] = open(cand, "rb").read()
                    break
    else:
        with zipfile.ZipFile(build) as z:
            for name in SHIM_LIBS:
                p = ABI_DIR + name
                if p in z.namelist():
                    libs[name] = z.read(p)
    missing = [n for n in SHIM_LIBS if n not in libs]
    if missing:
        die("missing from --build: %s\n  (build the Android Studio project with abiFilters = armeabi-v7a; the debug APK "
            "must contain lib/armeabi-v7a/%s)" % (", ".join(missing), ", lib/armeabi-v7a/".join(SHIM_LIBS)))
    for n, d in libs.items():
        check_arm32(n, d)
    return libs


def run_mekorama(args, build):
    args.out = args.out or "Mekorama_VR_vr.apk"
    say("[1/6] reading the original APK: " + args.original)
    raw = open(args.original, "rb").read()
    sha = hashlib.sha256(raw).hexdigest()
    if sha != KNOWN_ORIGINAL_SHA256:
        say("      note: this APK differs from the one the tool was written for (sha256 %s...)." % sha[:16])
        say("      The patch checks will stop with a clear message if the code doesn't match.")
    zin = zipfile.ZipFile(args.original)
    names = set(zin.namelist())
    for need in ("classes.dex", "AndroidManifest.xml", ABI_DIR + "libmekorama.so", ABI_DIR + "libgvr.so"):
        if need not in names:
            die("%s is missing from the original APK" % need)
    if ABI_DIR + "libqvr.so" in names:
        die("this APK is already patched. Use the ORIGINAL Mekorama_VR.apk as --original.")

    say("[2/6] loading the shim libraries from: " + build)
    libs = load_shims(build)
    for n in SHIM_LIBS:
        say("      %-22s %8d bytes" % (n, len(libs[n])))

    say("[3/6] patching classes.dex (%d code patches)" % len(DEX_PATCHES))
    dex = patch_dex(zin.read("classes.dex"))

    say("[4/6] redirecting the game's native libraries")
    mek, changes = retarget_needed(zin.read(ABI_DIR + "libmekorama.so"))
    if len(changes) != len(NEEDED_REDIRECTS):
        die("did not find both library references in libmekorama.so (found %d)" % len(changes))
    for a, b in changes:
        say("      %s  ->  %s" % (a, b))
    mek = patch_game_code(mek)
    say("      card import: camera and image picker buttons, both inside VR")

    say("[5/6] editing the binary manifest (immersive launch, OpenXR permissions)")
    manifest = patch_manifest(zin.read("AndroidManifest.xml"))

    say("[6/6] building and signing " + args.out)
    entries = []
    replaced = {"classes.dex": dex, "AndroidManifest.xml": manifest, ABI_DIR + "libmekorama.so": mek}
    for info in zin.infolist():
        if info.filename.startswith("META-INF/") or info.is_dir():
            continue
        data = replaced.get(info.filename, None)
        if data is None:
            data = zin.read(info.filename)
        entries.append((info.filename, data, info.compress_type, info.external_attr))
    for n in SHIM_LIBS:
        entries.append((ABI_DIR + n, libs[n], zipfile.ZIP_DEFLATED, 0o644 << 16))
    key, cert, created = load_or_create_key(args.key_dir)
    if created:
        say("      created a new signing key in %s (keep it: it lets you update the game without uninstalling)" % args.key_dir)
    write_signed_apk(args.out, entries, key, cert)
    with zipfile.ZipFile(args.out) as z:
        if z.testzip() is not None:
            die("output zip is corrupt")
    say("\nDone: %s  (%.1f MB)" % (args.out, os.path.getsize(args.out) / 1e6))

    if args.install:
        say("\nInstalling with adb ...")
        r = subprocess.run(["adb", "install", "-r", args.out], capture_output=True, text=True)
        say((r.stdout + r.stderr).strip())
        if "UPDATE_INCOMPATIBLE" in (r.stdout + r.stderr):
            say("\nThe installed copy was signed with a different key. Uninstall it ONCE (this deletes its save data):")
            say("    adb uninstall %s" % PACKAGE)
            say("then run this command again. Later updates will install over the top without uninstalling.")
        elif r.returncode == 0:
            for p in CAMERA_PERMISSIONS:
                g = subprocess.run(["adb", "shell", "pm", "grant", PACKAGE, p], capture_output=True, text=True)
                msg = (g.stdout + g.stderr).strip()
                say("      camera permission %s: %s" % (p, "granted" if g.returncode == 0 and not msg else msg))
    else:
        say("\nInstall it with:   adb install -r %s" % args.out)
        say("(first time only, if adb reports INSTALL_FAILED_UPDATE_INCOMPATIBLE:  adb uninstall %s )" % PACKAGE)


# ======================================================================================= other Daydream apps
# (class, method, boolean to return). Classes or methods an app doesn't have are skipped.
BOOL_PATCHES = [
    ("Lcom/google/vr/ndk/base/DaydreamUtils;", "isDaydreamPhone", True),
    # Unity gives up on VR ("unsupported device") unless these say yes; the phone feature itself isn't used on Quest
    ("Lcom/google/vr/ndk/base/GvrLayout;", "setAsyncReprojectionEnabled", True),
    ("Lcom/google/vr/ndk/base/GvrLayout;", "enableAsyncReprojectionProtected", True),
    ("Lcom/google/vr/ndk/base/DaydreamApi;", "isDaydreamReadyPlatform", True),
    ("Lcom/google/vr/ndk/base/GvrLayoutImpl$PresentationHelper;", "isValidExternalDisplay", False),
    ("Lcom/google/vr/ndk/base/GvrLayout$PresentationHelper;", "isValidExternalDisplay", False),
]


def patch_bools(data):
    dex = Dex(data)
    done = 0
    for cls, meth, value in BOOL_PATCHES:
        for start in dex.find_code(cls, meth):
            regs = struct.unpack_from("<H", dex.d, start - 16)[0]
            units = struct.unpack_from("<I", dex.d, start - 4)[0]
            if regs < 1 or units < 2:
                continue
            # const/4 v0, value ; return v0 ; then nops over the rest, so no instruction is left half overwritten
            code = bytes([0x12, 0x10 if value else 0x00, 0x0F, 0x00]) + b"\x00\x00" * (units - 2)
            dex.d[start:start + units * 2] = code
            say("      %s.%s -> %s" % (cls.split("/")[-1][:-1], meth, str(value).lower()))
            done += 1
    return dex.finish() if done else data


def set_soname(data, old, new):
    """rewrite DT_SONAME in place (new name must not be longer)"""
    from elftools.elf.elffile import ELFFile
    e = ELFFile(io.BytesIO(data))
    dyn = e.get_section_by_name(".dynamic")
    strtab = e.get_section_by_name(".dynstr")
    for t in dyn.iter_tags():
        if t.entry.d_tag == "DT_SONAME":
            off = strtab["sh_offset"] + t.entry.d_val
            if data[off:off + len(old) + 1] != old.encode() + b"\0" or len(new) > len(old):
                die("unexpected library name in %s" % old)
            return data[:off] + new.encode() + b"\0" * (len(old) - len(new)) + data[off + len(old):]
    die("%s has no library name entry" % old)


def package_name(manifest):
    x = AXML(manifest)
    for n in x.nodes:
        if n["type"] == 0x102 and x.strings[n["name"]] == "manifest":
            for a in n["attrs"]:
                if x.strings[a["name"]] == "package":
                    return x.strings[a["raw"]]
    die("could not read the package name")


def adb(*args):
    r = subprocess.run(["adb"] + list(args), capture_output=True, text=True)
    out = (r.stdout + r.stderr).strip()
    if out:
        say(out[-600:])
    return r.returncode, out


def pack_obb(entries, obb_path):
    """Unity split builds: move the OBB's assets into the APK. Returns False if this OBB isn't of that kind."""
    with zipfile.ZipFile(obb_path) as z:
        files = [i for i in z.infolist() if not i.is_dir()]
        if not files or not all(i.filename.startswith("assets/") for i in files):
            say("this obb isn't a Unity asset obb; it will be copied to the headset instead")
            return False
        at = {e[0]: k for k, e in enumerate(entries)}
        setting = at.get("assets/bin/Data/settings.xml")
        if setting is None:
            say("no Unity settings in the apk; the obb will be copied to the headset instead")
            return False
        name, data, ct, ea = entries[setting]
        new, n = re.subn(rb'(name="useObb">)True(<)', rb"\1False\2", data)
        if not n:
            say("the apk doesn't say it uses an obb; copying the obb instead")
            return False
        entries[setting] = (name, new, ct, ea)
        say("packing the obb into the apk (%d files) ..." % len(files))
        for i in files:
            if i.filename not in at:
                entries.append((i.filename, z.read(i), i.compress_type, i.external_attr))
    return True


def patch_arm_model(dll):
    """Unity apps using Google's GvrArmModel: make the guessed controller position come from the bridge (which hands it over
    in the accelerometer slot). Returns the patched DLL, or None if this app doesn't fit."""
    try:
        import dnfile
    except ImportError:
        die("6DoF needs one more Python package:  python -m pip install dnfile")
    pe = dnfile.dnPE(data=dll)
    methods = {}
    for t in pe.net.mdtables.TypeDef:
        for m in t.MethodList:
            methods[(str(t.TypeName), str(m.row.Name))] = (m.row_index, m.row.Rva)
    getter = methods.get(("GvrArmModel", "get_ControllerPositionFromHead"))
    accel = methods.get(("GvrControllerInput", "get_Accel"))
    if not getter or not accel:
        return None

    def body(rva):
        o = pe.get_offset_from_rva(rva)
        if dll[o] & 3 == 2:                                   # tiny method header
            return o, 1 + (dll[o] >> 2), dll[o + 1:o + 1 + (dll[o] >> 2)]
        size = int.from_bytes(dll[o + 4:o + 8], "little")
        return o, 12 + size, dll[o + 12:o + 12 + size]

    token = (0x06000000 | accel[0]).to_bytes(4, "little")
    if any(rva and (b"\x28" + token) in body(rva)[2] for _i, rva in methods.values()):
        say("      the app reads the accelerometer itself; leaving its controller position alone")
        return None
    offset, room, _code = body(getter[1])
    new = bytes([(6 << 2) | 2, 0x28]) + token + bytes([0x2A])    # call GvrControllerInput.get_Accel(); ret
    if room < len(new):
        return None
    return dll[:offset] + new + dll[offset + len(new):]


def run_general(args, build, apk_path, obb_path):
    """any other app that uses Google's libgvr.so: the bridge replaces libgvr.so"""
    with zipfile.ZipFile(build) as z:
        want = "libgvrxr.so"
        if ABI_DIR + want not in z.namelist():
            die("the debug APK has no libgvrxr.so: add the CMake lines from CMakeLists_addition.txt and rebuild")
        stand_in = z.read(ABI_DIR + want)
        extra = {n: z.read(ABI_DIR + n) for n in ("libopenxr_loader.so", "libc++_shared.so") if ABI_DIR + n in z.namelist()}
        if "libopenxr_loader.so" not in extra:
            die("the debug APK has no libopenxr_loader.so")
    zin = zipfile.ZipFile(apk_path)
    names = set(zin.namelist())
    if ABI_DIR + "libgvr.so" not in names:
        die("this app has no 32-bit ARM libgvr.so; this step doesn't cover it")
    if ABI_DIR + "libgv0.so" in names:
        die("this apk is already patched; use the original")
    pkg = package_name(zin.read("AndroidManifest.xml"))
    say("app: %s%s" % (pkg, "  (+ obb)" if obb_path else ""))

    replaced = {}
    say("patching Daydream phone / display checks")
    for n in names:
        if n.startswith("classes") and n.endswith(".dex"):
            replaced[n] = patch_bools(zin.read(n))
    say("inserting the OpenXR bridge as libgvr.so")
    replaced[ABI_DIR + "libgvr.so"] = set_soname(stand_in, want, "libgvr.so")
    dll_name = "assets/bin/Data/Managed/Assembly-CSharp.dll"
    if dll_name in names and not args.no_6dof:
        patched = patch_arm_model(zin.read(dll_name))
        if patched:
            replaced[dll_name] = patched
            extra["lib6dofflag.so"] = b"tells the bridge to send the controller position"
            say("      6DoF controller: enabled")
        else:
            say("      6DoF controller: not available for this app")
    say("making the app immersive (manifest)")
    replaced["AndroidManifest.xml"] = patch_manifest(zin.read("AndroidManifest.xml"))
    real = set_soname(zin.read(ABI_DIR + "libgvr.so"), "libgvr.so", "libgv0.so")

    entries = []
    for info in zin.infolist():
        if info.filename.startswith("META-INF/") and info.filename.upper().endswith((".SF", ".RSA", ".DSA", ".EC", "MANIFEST.MF")):
            continue
        if info.is_dir():
            continue
        data = replaced.get(info.filename)
        if data is None:
            data = zin.read(info.filename)
        entries.append((info.filename, data, info.compress_type, info.external_attr))
    entries.append((ABI_DIR + "libgv0.so", real, zipfile.ZIP_DEFLATED, 0o644 << 16))
    for n, data in extra.items():
        if ABI_DIR + n not in names:
            entries.append((ABI_DIR + n, data, zipfile.ZIP_DEFLATED, 0o644 << 16))
    packed = False
    if obb_path and not args.keep_obb:
        packed = pack_obb(entries, obb_path)
    key, cert, _ = load_or_create_key(args.key_dir)
    out = args.out or pkg + "_vr.apk"
    write_signed_apk(out, entries, key, cert)
    say("wrote %s (%.1f MB)" % (out, os.path.getsize(out) / 1e6))

    if args.install:
        code, msg = adb("install", "-r", out)
        if code != 0 or "Failure" in msg:
            die("install failed. If it says UPDATE_INCOMPATIBLE, run: adb uninstall %s   then run this again" % pkg)
        if obb_path:
            dest = "/sdcard/Android/obb/" + pkg
            adb("shell", "mkdir", "-p", dest)
            source = obb_path
            if packed:                       # some games only check that the file exists: an empty zip is enough
                source = os.path.join(tempfile.mkdtemp(), os.path.basename(obb_path))
                with zipfile.ZipFile(source, "w") as z:
                    z.writestr("packed-into-apk.txt", "the data is inside the apk")
            say("copying the obb%s (%.0f MB) ..." % (" placeholder" if packed else "", os.path.getsize(source) / 1e6))
            code, _m = adb("push", source, dest + "/" + os.path.basename(obb_path))
            if code != 0:
                die("copying the obb failed")
        adb("shell", "pm", "grant", pkg, "android.permission.READ_EXTERNAL_STORAGE")
        say("\nStart it and collect the log:\n  adb logcat -c\n  adb shell monkey -p %s -c android.intent.category.LAUNCHER 1\n"
               "  (wait about 30 seconds)\n  adb logcat -d > log.txt" % pkg)


# ======================================================================================= window
SETTINGS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "patch_daydream_settings.json")


def gui():
    import json
    import queue
    import threading
    import tkinter as tk
    from tkinter import filedialog, scrolledtext

    try:
        with open(SETTINGS) as f:
            saved = json.load(f)
    except (OSError, ValueError):
        saved = {}
    root = tk.Tk()
    root.title("Daydream to Quest patcher")
    root.columnconfigure(1, weight=1)
    source, build, obb = tk.StringVar(), tk.StringVar(value=saved.get("build", "")), tk.StringVar()
    lock = tk.BooleanVar(value=bool(saved.get("locked")))
    install = tk.BooleanVar(value=False)
    entries = []

    def row(r, label, var, types):
        tk.Label(root, text=label, anchor="w").grid(row=r, column=0, sticky="w", padx=6, pady=4)
        e = tk.Entry(root, textvariable=var, width=70)
        e.grid(row=r, column=1, sticky="ew", pady=4)

        def browse():
            p = filedialog.askopenfilename(filetypes=types + [("All files", "*.*")])
            if p:
                var.set(os.path.normpath(p))

        b = tk.Button(root, text="Browse...", command=browse)
        b.grid(row=r, column=2, padx=6)
        entries.append((e, b))
        return e, b

    row(0, "Source APK", source, [("APK or zip", "*.apk *.zip")])
    build_entry, build_button = row(1, "xrtest output APK (app-debug.apk)", build, [("APK", "*.apk")])
    row(2, "OBB file (optional)", obb, [("OBB", "*.obb")])

    def save():
        with open(SETTINGS, "w") as f:
            json.dump({"locked": lock.get(), "build": build.get() if lock.get() else ""}, f)

    def apply_lock():
        build_entry.config(state="readonly" if lock.get() else "normal")
        build_button.config(state="disabled" if lock.get() else "normal")
        save()

    tk.Checkbutton(root, text="Lock", variable=lock, command=apply_lock).grid(row=1, column=3, padx=6)
    tk.Checkbutton(root, text="Install on the headset after patching", variable=install).grid(row=3, column=1, sticky="w")
    log = scrolledtext.ScrolledText(root, height=18, state="disabled")
    log.grid(row=5, column=0, columnspan=4, sticky="nsew", padx=6, pady=6)
    root.rowconfigure(5, weight=1)
    lines = queue.Queue()

    def show(text):
        log.config(state="normal")
        log.insert("end", text)
        log.see("end")
        log.config(state="disabled")

    def poll():
        while not lines.empty():
            item = lines.get()
            if item is None:
                button.config(state="normal")
            else:
                show(item)
        root.after(100, poll)

    def start():
        src = source.get().strip()
        if not os.path.isfile(src) or not os.path.isfile(build.get().strip()):
            show("Choose the source APK and the xrtest output APK first.\n")
            return
        out = os.path.join(os.path.dirname(os.path.abspath(src)), os.path.splitext(os.path.basename(src))[0] + "_vr.apk")
        cmd = [sys.executable.replace("pythonw.exe", "python.exe"), "-u", os.path.abspath(__file__),
               "--original", src, "--build", build.get().strip(), "--out", out]
        if obb.get().strip():
            cmd += ["--obb", obb.get().strip()]
        if install.get():
            cmd.append("--install")
        if lock.get():
            save()
        button.config(state="disabled")

        def work():
            flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", creationflags=flags)
            for line in p.stdout:
                lines.put(line)
            p.wait()
            lines.put("\nFinished: %s\n" % out if p.returncode == 0 else "\nFAILED (see above)\n")
            lines.put(None)

        threading.Thread(target=work, daemon=True).start()

    button = tk.Button(root, text="Patch", width=20, command=start)
    button.grid(row=4, column=1, sticky="w", pady=4)
    apply_lock()
    poll()
    root.mainloop()


def main():
    if len(sys.argv) == 1:
        gui()
        return
    ap = argparse.ArgumentParser(description="Patch a Google Daydream app for Meta Quest 3.")
    ap.add_argument("--original", default="Mekorama_VR.apk", help="the ORIGINAL .apk, or a .zip holding the apk and its .obb")
    ap.add_argument("--obb", help="the app's .obb file, if --original is a plain apk")
    ap.add_argument("--build", help="Android Studio debug APK (for Mekorama also: a folder with the 4 .so files)")
    ap.add_argument("--project", help="Android Studio project folder (uses app/build/outputs/apk/debug/app-debug.apk)")
    ap.add_argument("--out", help="output apk")
    ap.add_argument("--key-dir", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "signing"),
                    help="where the signing key is kept (created on first run)")
    ap.add_argument("--no-6dof", action="store_true", help="keep the app's own guessed controller position")
    ap.add_argument("--keep-obb", action="store_true", help="copy the obb separately instead of packing it into the apk")
    ap.add_argument("--install", action="store_true", help="install on the headset (and copy the obb)")
    args = ap.parse_args()

    build = args.build
    if not build and args.project:
        build = os.path.join(args.project, "app", "build", "outputs", "apk", "debug", "app-debug.apk")
    if not build:
        die("give --build <app-debug.apk> or --project <your xrtest folder>")
    for label, p in (("--original", args.original), ("--build", build)):
        if not os.path.exists(p):
            die("%s not found: %s" % (label, p))

    apk_path, obb_path = args.original, args.obb
    zf = zipfile.ZipFile(args.original)
    if "AndroidManifest.xml" not in zf.namelist():                # a zip bundle: apk + obb
        tmp = tempfile.mkdtemp()
        apks = [n for n in zf.namelist() if n.lower().endswith(".apk")]
        obbs = [n for n in zf.namelist() if n.lower().endswith(".obb")]
        if len(apks) != 1:
            die("expected exactly one apk inside the zip")
        apk_path = zf.extract(apks[0], tmp)
        if obbs:
            obb_path = zf.extract(obbs[0], tmp)
    with zipfile.ZipFile(apk_path) as z:
        pkg = package_name(z.read("AndroidManifest.xml"))
    if pkg == PACKAGE:
        args.original = apk_path
        run_mekorama(args, build)
    else:
        try:
            import elftools  # noqa: F401
        except ImportError:
            die("this app needs one more Python package:  python -m pip install pyelftools")
        run_general(args, build, apk_path, obb_path)


if __name__ == "__main__":
    main()
