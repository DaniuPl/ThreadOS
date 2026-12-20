#!/usr/bin/env python3
"""ThreadOS test: PortableMC, the Minecraft launcher, signs in, downloads
a version of the game and starts it.

PortableMC's release with ThreadOS's patches (Makefile: `make
portablemc`) is put on the disk this test boots from with Python's and
the JDK's files, as `sudo pkg install portablemc` lays them out. The
game's services are the test's own: one HTTPS server on this machine
plays Microsoft's sign-in, Xbox Live, Minecraft's services and
Mojang's downloads, with certificates from an authority of the test's
own. On ThreadOS a sitecustomize.py of the test's sends the launcher's
connections to those hosts to it (10.0.2.2) and trusts its authority;
the names in the requests, and the certificates checked against them,
stay the real ones. Then, typed into ThreadOS's shell:

  portablemc show about: /usr/bin/portablemc starts Python on the
  launcher, which names its release

  portablemc login: the launcher asks Microsoft for a code for its
  application, and shows it with the page to type it on; it waits,
  asking every second, while nobody has - and once the test has
  typed in the code it was shown (as a person does on their phone),
  it signs in to Xbox Live with Microsoft's token, to XSTS with Xbox
  Live's, to Minecraft's services with both, and keeps the session

  portablemc start tos-test -l: the session is still good, so it is
  not asked for again. The launcher fetches the version from Mojang's
  manifest, downloads the game's jar, its library, its asset index,
  its assets and its log configuration - each checked against the
  SHA-1 the version gives - and not the libraries for Linux, macOS or
  Windows; it takes /usr/bin/java, of the version the game asks for,
  without asking Mojang for a Java of theirs; and the game (the test's
  scripts/tests/java/LauncherGame.java, compiled by the host's javac)
  says it was given the player, the token and the rest, finds its
  library on the class path and its asset through the index

  once Minecraft's services no longer take the token: the launcher
  refreshes the session with Microsoft's refresh token, and the game
  gets the new one; nothing is downloaded again

  with the server gone, as with no network: an offline player starts
  the game all the same

Run on its own or through scripts/run_tests.py.
"""

import base64
import hashlib
import http.server
import json
import os
import re
import secrets
import shutil
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import uuid
import zipfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDKS = [os.path.join(BUILD, s) for s in
        ("python-sdk", "java-sdk", "portablemc-sdk")]
HOST_JDK = os.environ.get("BOOT_JDK", "/usr/lib/jvm/java-25-openjdk-amd64")
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "java",
                   "LauncherGame.java")
PROMPT = "thread64>"
PMC = "/usr/bin/portablemc"
DONE = "[%s] done, exit code" % PMC
# What every run is told: plain output, the files under /w/mc
OPTS = "--output human --main-dir /w/mc"
EMAIL = "steve@threados.test"

# PortableMC's application at Microsoft (cli/__init__.py)
APP_ID = "708e91b5-99f8-4a1d-80ec-e746cbb24771"
PLAYER = "ThreadSteve"
UUID = "4f7c1e2a9b3d4c5e8f60718293a4b5c6"
XUID = "2535428504476914"
UHS = "1874402366483902741"
VERSION = "tos-test"
INDEX = "tos"
HELLO = "hello from an asset"

LOGIN = "login.microsoftonline.com"
XBL = "user.auth.xboxlive.com"
XSTS = "xsts.auth.xboxlive.com"
MCS = "api.minecraftservices.com"
META = "piston-meta.mojang.com"
DATA = "piston-data.mojang.com"
LIBS = "libraries.minecraft.net"
RES = "resources.download.minecraft.net"
HOSTS = (LOGIN, XBL, XSTS, MCS, META, DATA, LIBS, RES)

# What the launcher asks for Mojang's Java runtimes at
JVM_META = "/v1/products/java-runtime/"

SITECUSTOMIZE = '''\
# t_portablemc's: the launcher's hosts are the test's server, on the
# machine running QEMU, with certificates from the test's authority
import os
import socket

os.environ["SSL_CERT_FILE"] = "/w/ca.pem"
_HOSTS = %r
_PORT = %d
_getaddrinfo = socket.getaddrinfo


def getaddrinfo(host, port, *args, **kwargs):
    if host in _HOSTS:
        return _getaddrinfo("10.0.2.2", _PORT, *args, **kwargs)
    return _getaddrinfo(host, port, *args, **kwargs)


socket.getaddrinfo = getaddrinfo
'''


def sha1(data):
    return hashlib.sha1(data).hexdigest()


def jwt(claims):
    def part(obj):
        raw = json.dumps(obj).encode()
        return base64.urlsafe_b64encode(raw).rstrip(b"=").decode()
    return "%s.%s.%s" % (part({"alg": "HS256"}), part(claims),
                         secrets.token_hex(16))


class Services:
    """Microsoft, Xbox Live, Minecraft's services and Mojang's downloads,
    as far as a launcher sees them - and what was asked of each"""

    def __init__(self, files):
        self.lock = threading.Lock()
        self.log = []                 # (host, method, path)
        self.unknown = []
        self.user_code = "".join(secrets.choice("BCDFGHJKLMNPQRSTVWXZ")
                                 for _ in range(8))
        self.device_code = secrets.token_urlsafe(24)
        self.code_asks = []           # the device code requests' forms
        self.approved = False
        self.pending = 0              # polls answered "not yet"
        self.ms_tokens = {}           # Microsoft access token -> its refresh token
        self.refresh_tokens = set()
        self.refreshes = []           # refresh requests' forms
        self.xbl_tokens = set()
        self.xsts_tokens = set()
        self.mc_tokens = []           # in the order they were given
        self.revoked = set()
        self.bad = []                 # requests that were not what they should be
        self.files = files            # (host, path) -> bytes

    def approve(self, code):
        """The person types the code on microsoft.com/link"""
        with self.lock:
            self.approved = code == self.user_code
            return self.approved

    def revoke(self, token):
        with self.lock:
            self.revoked.add(token)

    def count(self, host, prefix=""):
        with self.lock:
            return sum(1 for h, _, p in self.log
                       if h == host and p.startswith(prefix))

    def _ms_tokens(self):
        at, rt = "EwA" + secrets.token_urlsafe(30), "M.C" + secrets.token_urlsafe(30)
        self.ms_tokens[at] = rt
        self.refresh_tokens.add(rt)
        return {"token_type": "Bearer", "scope": "XboxLive.signin",
                "expires_in": 3600, "access_token": at, "refresh_token": rt}

    def answer(self, host, method, path, headers, body):
        """(status, content type, body) for a request"""
        with self.lock:
            self.log.append((host, method, path))
            return self._answer(host, method, path, headers, body)

    def _answer(self, host, method, path, headers, body):
        form = {}
        if headers.get("Content-Type", "").startswith(
                "application/x-www-form-urlencoded"):
            form = dict(urllib.parse.parse_qsl(body.decode()))
        doc = None
        if headers.get("Content-Type", "").startswith("application/json"):
            doc = json.loads(body or b"null")

        def ok(obj):
            return 200, "application/json", json.dumps(obj).encode()

        def err(status, obj):
            return status, "application/json", json.dumps(obj).encode()

        if (host, method, path) == (LOGIN, "POST",
                                    "/consumers/oauth2/v2.0/devicecode"):
            self.code_asks.append(form)
            return ok({"user_code": self.user_code,
                       "device_code": self.device_code,
                       "verification_uri": "https://www.microsoft.com/link",
                       "expires_in": 900, "interval": 1,
                       "message": "To sign in, use a web browser to open "
                                  "the page https://www.microsoft.com/link "
                                  "and enter the code %s to authenticate."
                                  % self.user_code})
        if (host, method, path) == (LOGIN, "POST",
                                    "/consumers/oauth2/v2.0/token"):
            if form.get("client_id") != APP_ID:
                self.bad.append(("token", form))
                return err(400, {"error": "unauthorized_client"})
            grant = form.get("grant_type")
            if grant == "urn:ietf:params:oauth:grant-type:device_code":
                if form.get("device_code") != self.device_code:
                    self.bad.append(("token", form))
                    return err(400, {"error": "invalid_grant"})
                if not self.approved:
                    self.pending += 1
                    return err(400, {"error": "authorization_pending",
                                     "error_description": "AADSTS70016: "
                                     "OAuth 2.0 device flow error. "
                                     "Authorization is pending."})
                return ok(self._ms_tokens())
            if grant == "refresh_token":
                self.refreshes.append(form)
                if form.get("refresh_token") not in self.refresh_tokens:
                    return err(400, {"error": "invalid_grant"})
                self.refresh_tokens.discard(form["refresh_token"])
                return ok(self._ms_tokens())
            self.bad.append(("token", form))
            return err(400, {"error": "unsupported_grant_type"})
        if (host, method, path) == (XBL, "POST", "/user/authenticate"):
            props = (doc or {}).get("Properties", {})
            ticket = props.get("RpsTicket", "")
            if not (ticket.startswith("d=") and ticket[2:] in self.ms_tokens
                    and doc.get("RelyingParty") == "http://auth.xboxlive.com"):
                self.bad.append(("xbl", doc))
                return 401, "text/plain", b""
            tok = secrets.token_urlsafe(40)
            self.xbl_tokens.add(tok)
            return ok({"Token": tok,
                       "DisplayClaims": {"xui": [{"uhs": UHS}]}})
        if (host, method, path) == (XSTS, "POST", "/xsts/authorize"):
            props = (doc or {}).get("Properties", {})
            tokens = props.get("UserTokens", [])
            if not (len(tokens) == 1 and tokens[0] in self.xbl_tokens and
                    doc.get("RelyingParty") ==
                    "rp://api.minecraftservices.com/"):
                self.bad.append(("xsts", doc))
                return 401, "text/plain", b""
            tok = secrets.token_urlsafe(40)
            self.xsts_tokens.add(tok)
            return ok({"Token": tok,
                       "DisplayClaims": {"xui": [{"uhs": UHS}]}})
        if (host, method, path) == (MCS, "POST",
                                    "/authentication/login_with_xbox"):
            m = re.fullmatch(r"XBL3\.0 x=([^;]*);(.*)",
                             (doc or {}).get("identityToken", ""))
            if not (m and m.group(1) == UHS and
                    m.group(2) in self.xsts_tokens):
                self.bad.append(("login_with_xbox", doc))
                return 401, "text/plain", b""
            tok = jwt({"xuid": XUID, "agg": "Adult", "sub": UUID,
                       "n": len(self.mc_tokens) + 1})
            self.mc_tokens.append(tok)
            return ok({"username": UUID, "roles": [], "access_token": tok,
                       "token_type": "Bearer", "expires_in": 86400})
        if (host, method, path) == (MCS, "GET", "/minecraft/profile"):
            auth = headers.get("Authorization", "")
            tok = auth[len("Bearer "):] if auth.startswith("Bearer ") else ""
            if tok not in self.mc_tokens or tok in self.revoked:
                return 401, "text/plain", b""
            return ok({"id": UUID, "name": PLAYER, "skins": [], "capes": []})
        if method == "GET" and (host, path) in self.files:
            return 200, "application/octet-stream", self.files[host, path]
        self.unknown.append((host, method, path))
        return 404, "text/plain", b"not found"


class Handler(http.server.BaseHTTPRequestHandler):
    # keep-alive: the launcher's downloads keep a connection per host
    protocol_version = "HTTP/1.1"

    def _serve(self):
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n) if n else b""
        host = (self.headers.get("Host") or "").split(":")[0]
        path = self.path.split("?")[0]
        status, kind, data = self.server.services.answer(
            host, self.command, path, self.headers, body)
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    do_GET = do_POST = _serve

    def log_message(self, *args):
        pass


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def finish_request(self, request, client_address):
        # The TLS handshake in the connection's own thread: a client
        # that stalls in it holds up no other
        try:
            request = self.tls.wrap_socket(request, server_side=True)
        except (OSError, ssl.SSLError):
            return
        super().finish_request(request, client_address)


def make_certs(work):
    """The test's certificate authority, and the server's certificate
    for every host it plays - made by OpenSSL"""
    def run(*args):
        subprocess.run(["openssl"] + list(args), check=True,
                       capture_output=True)
    ca_key, ca = os.path.join(work, "ca.key"), os.path.join(work, "ca.pem")
    key, csr = os.path.join(work, "srv.key"), os.path.join(work, "srv.csr")
    crt, ext = os.path.join(work, "srv.pem"), os.path.join(work, "srv.ext")
    run("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-nodes", "-keyout", ca_key, "-out", ca, "-days", "7300",
        "-subj", "/CN=ThreadOS test authority",
        "-addext", "basicConstraints=critical,CA:TRUE",
        "-addext", "keyUsage=critical,keyCertSign,cRLSign")
    run("req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-nodes", "-keyout", key, "-out", csr, "-subj", "/CN=" + HOSTS[0])
    with open(ext, "w") as f:
        # What Python's default context holds a server's certificate to
        # (VERIFY_X509_STRICT): the key it was signed with named, and
        # what the key is for
        f.write("subjectAltName=" + ",".join("DNS:" + h for h in HOSTS) +
                "\nbasicConstraints=CA:FALSE\n"
                "authorityKeyIdentifier=keyid,issuer\n"
                "subjectKeyIdentifier=hash\n"
                "keyUsage=critical,digitalSignature\n"
                "extendedKeyUsage=serverAuth\n")
    run("x509", "-req", "-in", csr, "-CA", ca, "-CAkey", ca_key,
        "-CAcreateserial", "-out", crt, "-days", "7300", "-extfile", ext)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(crt, key)
    return ca, ctx


def compile_game(work):
    """LauncherGame.java, compiled by the host's javac: the game's jar,
    with LauncherGame, and its library's, with LauncherGreeting"""
    env = {k: v for k, v in os.environ.items()
           if k not in ("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH")}
    out = os.path.join(work, "classes")
    os.mkdir(out)
    res = subprocess.run([os.path.join(HOST_JDK, "bin", "javac"),
                          "--release", "25", "-d", out, SRC],
                         env=env, capture_output=True, text=True)
    if res.returncode:
        print(res.stdout + res.stderr)
        return None, None

    def jar(*classes):
        path = os.path.join(work, "x.jar")
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("META-INF/MANIFEST.MF", "Manifest-Version: 1.0\r\n\r\n")
            for c in classes:
                z.write(os.path.join(out, c + ".class"), c + ".class")
        with open(path, "rb") as f:
            data = f.read()
        os.remove(path)
        return data
    return jar("LauncherGame"), jar("LauncherGreeting")


def library(files, name, data, os_name=None):
    """A library as a version lists it, its file served where it says"""
    group, artifact, ver = name.split(":")[:3]
    classifier = name.split(":")[3] if name.count(":") == 3 else None
    base = "%s-%s%s.jar" % (artifact, ver, "-" + classifier if classifier else "")
    path = "%s/%s/%s/%s" % (group.replace(".", "/"), artifact, ver, base)
    files[LIBS, "/" + path] = data
    lib = {"name": name,
           "downloads": {"artifact": {
               "path": path, "sha1": sha1(data), "size": len(data),
               "url": "https://%s/%s" % (LIBS, path)}}}
    if os_name:
        lib["rules"] = [{"action": "allow", "os": {"name": os_name}}]
    return lib


def make_version(client, greeting):
    """Mojang's manifest, the version tos-test - laid out as 26.1.2's
    is, with its arguments - and every file it names: (host, path) ->
    bytes"""
    files = {}
    client_url = "/v1/objects/%s/client.jar" % sha1(client)
    files[DATA, client_url] = client
    log = (b'<?xml version="1.0" encoding="UTF-8"?>\n'
           b'<Configuration status="WARN"><Appenders/><Loggers>'
           b'<Root level="info"/></Loggers></Configuration>\n')
    log_url = "/v1/objects/%s/client-1.21.2.xml" % sha1(log)
    files[DATA, log_url] = log
    assets = {"threados/hello.txt": HELLO.encode() + b"\n",
              "threados/sounds.json": b'{"ambient": []}\n',
              "icons/icon_16x16.png": bytes(range(256)) * 3}
    objects = {}
    for name, data in assets.items():
        h = sha1(data)
        objects[name] = {"hash": h, "size": len(data)}
        files[RES, "/%s/%s" % (h[:2], h)] = data
    index = json.dumps({"objects": objects}).encode()
    index_url = "/v1/packages/%s/%s.json" % (sha1(index), INDEX)
    files[META, index_url] = index
    # The natives for other systems, as each of 26.1.2's libraries has:
    # their rules keep them off ThreadOS, which is none of those - and
    # if one were downloaded the test would see it asked for
    libs = [library(files, "org.threados:greeting:1.0", greeting)]
    for classifier, os_name in (("natives-linux", "linux"),
                                ("natives-macos", "osx"),
                                ("natives-windows", "windows")):
        libs.append(library(files, "org.threados:greeting:1.0:" + classifier,
                            b"PK\x05\x06" + bytes(18), os_name))
    version = {
        "id": VERSION, "type": "release", "mainClass": "LauncherGame",
        "minimumLauncherVersion": 21, "complianceLevel": 1,
        "javaVersion": {"component": "java-runtime-epsilon",
                        "majorVersion": 25},
        "assets": INDEX,
        "assetIndex": {"id": INDEX, "sha1": sha1(index), "size": len(index),
                       "totalSize": sum(len(d) for d in assets.values()),
                       "url": "https://%s%s" % (META, index_url)},
        "downloads": {"client": {"sha1": sha1(client), "size": len(client),
                                 "url": "https://%s%s" % (DATA, client_url)}},
        "libraries": libs,
        "logging": {"client": {
            "argument": "-Dlog4j.configurationFile=${path}",
            "file": {"id": "client-1.21.2.xml", "sha1": sha1(log),
                     "size": len(log),
                     "url": "https://%s%s" % (DATA, log_url)},
            "type": "log4j2-xml"}},
        "arguments": {
            "game": ["--username", "${auth_player_name}",
                     "--version", "${version_name}",
                     "--gameDir", "${game_directory}",
                     "--assetsDir", "${assets_root}",
                     "--assetIndex", "${assets_index_name}",
                     "--uuid", "${auth_uuid}",
                     "--accessToken", "${auth_access_token}",
                     "--clientId", "${clientid}",
                     "--xuid", "${auth_xuid}",
                     "--versionType", "${version_type}",
                     {"rules": [{"action": "allow",
                                 "features": {"is_demo_user": True}}],
                      "value": "--demo"},
                     {"rules": [{"action": "allow",
                                 "features": {"has_custom_resolution": True}}],
                      "value": ["--width", "${resolution_width}",
                                "--height", "${resolution_height}"]}],
            "jvm": [{"rules": [{"action": "allow", "os": {"name": "osx"}}],
                     "value": ["-XstartOnFirstThread"]},
                    {"rules": [{"action": "allow",
                                "os": {"name": "windows"}}],
                     "value": "-XX:HeapDumpPath=MojangTricksIntelDriversFor"
                              "Performance_javaw.exe_minecraft.exe.heapdump"},
                    {"rules": [{"action": "allow", "os": {"arch": "x86"}}],
                     "value": ["-Xss1M"]},
                    "--sun-misc-unsafe-memory-access=allow",
                    "--enable-native-access=ALL-UNNAMED",
                    "-Djava.library.path=${natives_directory}",
                    "-Djna.tmpdir=${natives_directory}",
                    "-Dorg.lwjgl.system.SharedLibraryExtractPath="
                    "${natives_directory}",
                    "-Dminecraft.launcher.brand=${launcher_name}",
                    "-Dminecraft.launcher.version=${launcher_version}",
                    "-cp", "${classpath}"]},
    }
    vdata = json.dumps(version, indent=2).encode()
    vurl = "/v1/packages/%s/%s.json" % (sha1(vdata), VERSION)
    files[META, vurl] = vdata
    manifest = {"latest": {"release": VERSION, "snapshot": VERSION},
                "versions": [{"id": VERSION, "type": "release",
                              "url": "https://%s%s" % (META, vurl),
                              "time": "2026-12-01T10:00:00+00:00",
                              "releaseTime": "2026-12-01T10:00:00+00:00",
                              "sha1": sha1(vdata), "complianceLevel": 1}]}
    files[META, "/mc/game/version_manifest_v2.json"] = \
        json.dumps(manifest).encode()
    # Mojang's Java runtimes, of which there is none for ThreadOS: the
    # launcher is not to ask for the list at all
    files[META, JVM_META + "2ec0cc96c44e5a76b9c8b7c39df7210883d12871/all.json"] = \
        json.dumps({"linux": {}, "windows-x64": {}, "mac-os": {}}).encode()
    return files, len(log)


def make_disk(work, ca, port):
    tree = os.path.join(work, "tree")
    os.mkdir(tree)
    # cp -a keeps the symbolic links python3 -> python3.15 and java
    for sdk in SDKS:
        subprocess.run(["cp", "-a", os.path.join(sdk, "usr"), tree],
                       check=True)
    site = os.path.join(tree, "usr", "lib", "python3.15", "site-packages")
    with open(os.path.join(site, "sitecustomize.py"), "w") as f:
        f.write(SITECUSTOMIZE % (HOSTS, port))
    for d in ("tmp", "w"):
        os.mkdir(os.path.join(tree, d))
        os.chmod(os.path.join(tree, d), 0o1777)
    shutil.copy(ca, os.path.join(tree, "w", "ca.pem"))
    size = int(subprocess.run(["du", "-sm", tree], check=True,
                              capture_output=True, text=True).stdout.split()[0])
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "%dM" % (size + 256), img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", tree, img], check=True)
    shutil.rmtree(tree)
    return img


def code_of(out):
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(PMC), out)
    return int(m.group(1)) if m else None


def game_says(out, what):
    """What the game said after 'game: <what>', or None"""
    m = re.search(r"game: %s ([^\r\n]*)" % re.escape(what), out)
    return m.group(1).strip() if m else None


def pmc(q, args, timeout=900):
    out = q.command("run %s %s %s" % (PMC, OPTS, args), DONE,
                    timeout=timeout, line=True)
    return out.replace("\r", "\n")


def check_game(out, name, player, token, xuid, log_size):
    """The game's own account of how it was started: as 'player' (name
    and UUID), given 'token' and 'xuid'"""
    check("%s: the game starts and ends (%s)" % (name, code_of(out)),
          "game: done" in out and code_of(out) == 0)
    if "game: done" not in out:
        print("\n".join(out.split("\n")[-40:]))
    check("%s: as the player %s (%s)" % (name, player.split()[0],
                                         game_says(out, "player")),
          game_says(out, "player") == player)
    got = game_says(out, "access token")
    check("%s: %s (%s)"
          % (name, "with the token Minecraft's services gave for it"
             if token else "with no token, as a player offline",
             "the same" if got == token and token else repr(got)),
          got == token)
    check("%s: with the xuid, and the version's name and type (%s)"
          % (name, game_says(out, "xuid")),
          game_says(out, "xuid") == "%s, version %s (release)"
          % (xuid, VERSION))
    check("%s: the launcher names itself to the game (%s)"
          % (name, game_says(out, "launcher")),
          game_says(out, "launcher") == "portablemc 4.4.1")
    check("%s: on Java 25, with the launcher's -Xmx2G (%s)"
          % (name, game_says(out, "on Java")),
          game_says(out, "on Java") == "25, heap up to 2048 MiB")
    check("%s: its library is on the class path (%s)"
          % (name, game_says(out, "the library says")),
          game_says(out, "the library says") == "hello from a library")
    check("%s: its asset is where the index says (%s)"
          % (name, game_says(out, "the asset threados/hello.txt says")),
          game_says(out, "the asset threados/hello.txt says") == HELLO)
    check("%s: and its log configuration (%s)"
          % (name, game_says(out, "log configuration")),
          game_says(out, "log configuration") == "%d bytes" % log_size)


def main():
    print("--- PortableMC, the Minecraft launcher ---")
    for sdk in SDKS:
        if not os.path.exists(os.path.join(sdk, "done.stamp")):
            print("SKIPPED: no %s - make python java portablemc" % sdk)
            return summary()

    work = tempfile.mkdtemp()
    srv = None
    try:
        client, greeting = compile_game(work)
        check("LauncherGame.java compiles with the host's javac",
              client is not None)
        if client is None:
            return summary()
        files, log_size = make_version(client, greeting)
        services = Services(files)
        ca, tls = make_certs(work)
        srv = Server(("127.0.0.1", 0), Handler)
        srv.tls, srv.services = tls, services
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        img = make_disk(work, ca, srv.server_address[1])

        q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
                 cpu_model="max", cpus=4, ram_mib=4096,
                 serial=os.path.join(work, "s.log"))
        try:
            q.wait_serial(PROMPT, timeout=120)

            out = pmc(q, "show about", timeout=300)
            check("portablemc starts Python on the launcher, which names "
                  "its release", "Version: 4.4.1" in out and
                  code_of(out) == 0)
            if code_of(out) != 0:
                print(out[-2000:])

            # --- signing in with a code ---
            q.shells_up()
            start = len(q.serial())
            q.type_line("run %s %s login %s" % (PMC, OPTS, EMAIL))
            out = q.wait_after(start, "enter the code ", timeout=300,
                               line=True).replace("\r", "\n")
            m = re.search(r"open (\S+)\s+and enter the code ([A-Z0-9]+)",
                          out)
            shown = m.group(2) if m else None
            check("the launcher shows the code Microsoft gave it, and "
                  "the page to type it on (%s)"
                  % (m and " ".join(m.group(0).split())),
                  m is not None and m.group(1) ==
                  "https://www.microsoft.com/link" and
                  shown == services.user_code)
            if m is None:
                print(out[-2000:])
            asks = services.code_asks
            check("it asked for the code for PortableMC's application, "
                  "to sign in to Xbox Live (%s)" % asks,
                  len(asks) == 1 and asks[0].get("client_id") == APP_ID and
                  set(asks[0].get("scope", "").split()) ==
                  {"XboxLive.signin", "offline_access"})
            # A few polls answered "not yet" before anyone signs in
            for _ in range(60):
                if services.pending >= 3:
                    break
                time.sleep(1)
            check("it waits, asking again, while nobody has signed in "
                  "(%d times so far)" % services.pending,
                  services.pending >= 3 and not services.xbl_tokens)
            services.approve(shown)
            out = q.wait_after(start, DONE, timeout=300,
                               line=True).replace("\r", "\n")
            check("once the code was typed, it signs in: Xbox Live with "
                  "Microsoft's token, XSTS with Xbox Live's, Minecraft's "
                  "services with both (%d, %d, %d tokens; %s)"
                  % (len(services.xbl_tokens), len(services.xsts_tokens),
                     len(services.mc_tokens), services.bad or "nothing amiss"),
                  len(services.xbl_tokens) == 1 and
                  len(services.xsts_tokens) == 1 and
                  len(services.mc_tokens) == 1 and not services.bad)
            check("and keeps the session for %s (exit code %s)"
                  % (EMAIL, code_of(out)),
                  "Session logged for " + EMAIL in out and
                  code_of(out) == 0)
            if code_of(out) != 0:
                print(out[-2500:])

            # --- the game, downloaded and started ---
            out = pmc(q, "start %s -l %s" % (VERSION, EMAIL))
            check("the session is still good: it is not asked for again",
                  "Session validated for " + EMAIL in out and
                  len(services.mc_tokens) == 1 and
                  len(services.code_asks) == 1)
            check("the version comes from Mojang's manifest",
                  "Loaded version %s (fetched)" % VERSION in out and
                  services.count(META, "/mc/game/") >= 1)
            got = {(h, p) for h, m_, p in services.log}
            want = set(files) - {k for k in files if k[1].startswith(JVM_META)
                                 or "-natives-" in k[1]}
            check("the game's jar, its library, its asset index, its 3 "
                  "assets and its log configuration are downloaded "
                  "(%d of %d)" % (len(want & got), len(want)),
                  want <= got)
            natives = [p for h, p in got if "-natives-" in p]
            check("not the libraries for Linux, macOS or Windows (%s)"
                  % (natives or "none"), not natives)
            m = re.search(r"Loaded builtin java (\S*)", out)
            check("it takes ThreadOS's java, telling its version (%s)"
                  % (m and m.group(0)),
                  m is not None and m.group(1).startswith("25."))
            jvm_meta = services.count(META, JVM_META)
            check("without asking Mojang for a Java of theirs (%d times)"
                  % jvm_meta, jvm_meta == 0)
            # (no token at all when the sign-in failed: then none can match)
            first = services.mc_tokens[0] if services.mc_tokens else "(none)"
            check_game(out, "signed in", "%s %s" % (PLAYER, UUID),
                       first, XUID, log_size)
            fetched = len(services.log)

            # --- a session Minecraft's services no longer take ---
            services.revoke(first)
            out = pmc(q, "start %s -l %s" % (VERSION, EMAIL))
            ref = services.refreshes
            check("a session no longer good is refreshed with Microsoft's "
                  "refresh token, for Xbox Live (%d refreshes)" % len(ref),
                  "Session refreshed for " + EMAIL in out and
                  len(ref) == 1 and
                  set(ref[0].get("scope", "").split()) ==
                  {"XboxLive.signin", "offline_access"} and
                  len(services.mc_tokens) == 2 and not services.bad)
            again = [(h, p) for h, _, p in services.log[fetched:]
                     if h in (DATA, LIBS, RES) or "/v1/packages/" in p]
            check("nothing is downloaded again (%s)" % (again or "nothing"),
                  not again)
            check_game(out, "refreshed", "%s %s" % (PLAYER, UUID),
                       services.mc_tokens[-1] if len(services.mc_tokens) > 1
                       else "(none)", XUID, log_size)

            # --- no network ---
            srv.shutdown()
            srv.server_close()
            srv = None
            out = pmc(q, "start %s -u Alex" % VERSION)
            # PortableMC's UUID for an offline player: one of version 5, from
            # the name, in a namespace of its own (auth.py)
            alex = uuid.uuid5(uuid.UUID("8df5a464-38de-11ec-aa66-3fd636ee2ed7"),
                              "Alex").hex
            check_game(out, "offline", "Alex " + alex, "", "", log_size)
            check("nothing unexpected was asked of the services (%s)"
                  % (services.unknown or "nothing"), not services.unknown)
        finally:
            q.close()
    finally:
        if srv:
            srv.shutdown()
            srv.server_close()
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
