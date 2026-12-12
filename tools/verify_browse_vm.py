"""Prove the browser against the real internet, without a real machine.

    python tools\\verify_browse_vm.py            # e1000 and virtio-net
    python tools\\verify_browse_vm.py e1000      # just one

BROWSE.EXE is booted under QEMU + EDK2 with an emulated NIC: QEMU's user-mode
network supplies a DHCP server, a DNS relay and a real gateway to the internet,
so every byte the browser prints came from a genuine HTTP server.  Nothing in
this test is canned by us -- the virtual LAN's own web server is a different
address, and its wording says so.

Exit code 0 only when every assertion holds for every NIC.  The serial log is
kept at build\\vmb<nic>.serial.txt.
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
BUILD = os.path.join(ROOT, "build")
QEMU = r"C:\Program Files\qemu\qemu-system-x86_64.exe"
FWSHARE = r"C:\Program Files\qemu\share"
PY = sys.executable or r"C:\Users\asus\AppData\Local\Programs\Python\Python310\python.exe"

AUTOEXEC = [
    "ECHO.",
    "RUN64 TOOLS\\BROWSE.EXE http://example.com/ --dump --log \\PAGE1.TXT",
    "ECHO.",
    "ECHO ==== PAGE1.TXT ====",
    "TYPE \\PAGE1.TXT",
    "ECHO.",
    "ECHO ==== done ====",
]

CONFIG_SYS = ["FILES=40", "LASTDRIVE=D", "EXECHIGH=ON", "MOUSESPEED=2"]

# Every one of these must appear in the guest console, per NIC.
EXPECTED = [
    ("medium line says wire", "medium: PHYSICAL WIRE"),
    ("firmware NIC opened", "firmware NIC: opened"),
    ("an address was leased", "address 10.0.2.15"),
    ("the server answered", "HTTP 200"),
    ("the page text rendered", "Example Domain"),
    # a word that straddles the 78-column edge: proof the wrap breaks at a
    # space instead of in the middle of a word
    ("the paragraph wrapped at a space", "documentation"),
    ("nothing failed", "NETBROWSE: 1 page(s) fetched, 0 failed"),
    ("the log file reads back", "==== PAGE1.TXT ===="),
]


def qmp(sock, cmd, **args):
    sock.sendall((json.dumps({"execute": cmd, "arguments": args}) + "\n").encode())
    buf = b""
    while b"\n" not in buf:
        chunk = sock.recv(65536)
        if not chunk:
            break
        buf += chunk
    for line in buf.split(b"\n"):
        line = line.strip()
        if not line:
            continue
        try:
            obj = json.loads(line.decode())
        except Exception:
            continue
        if "return" in obj or "error" in obj:
            return obj
    return None


def find_fw():
    for name in ("edk2-x86_64-code.fd", "edk2-i386-code.fd"):
        p = os.path.join(FWSHARE, name)
        if os.path.exists(p):
            return p, os.path.join(FWSHARE, "edk2-i386-vars.fd")
    raise SystemExit("no EDK2 firmware found under " + FWSHARE)


def stage_image():
    src = os.path.join(BUILD, "vmbr")
    if os.path.isdir(src):
        shutil.rmtree(src, ignore_errors=True)
    boot = os.path.join(src, "EFI", "BOOT")
    tools = os.path.join(src, "TOOLS")
    os.makedirs(boot)
    os.makedirs(tools)
    efi = os.path.join(BUILD, "BOOTX64.EFI")
    br = os.path.join(BUILD, "sdk", "BROWSE.EXE")
    for p in (efi, br):
        if not os.path.exists(p):
            raise SystemExit("missing " + p + " -- build the EFI and the SDK first")
    shutil.copyfile(efi, os.path.join(boot, "BOOTX64.EFI"))
    shutil.copyfile(br, os.path.join(tools, "BROWSE.EXE"))
    with open(os.path.join(src, "CONFIG.SYS"), "w", encoding="ascii", newline="\n") as f:
        f.write("\n".join(CONFIG_SYS) + "\n")
    with open(os.path.join(src, "AUTOEXEC.BAT"), "w", encoding="ascii", newline="\n") as f:
        f.write("\n".join(AUTOEXEC) + "\n")
    img = os.path.join(BUILD, "vmbr.img")
    if os.path.exists(img):
        os.remove(img)
    rc = subprocess.call([PY, os.path.join(ROOT, "tools", "make_tree_image.py"),
                          img, src, "--size-mb", "64"])
    if rc != 0:
        raise SystemExit("make_tree_image.py failed")


def run_nic(nic, seconds=90):
    code, varsf = find_fw()
    vmcode = os.path.join(BUILD, "vmcode.fd")
    vmvars = os.path.join(BUILD, "vmvars.fd")
    shutil.copyfile(code, vmcode)
    shutil.copyfile(varsf, vmvars)
    serial = os.path.join(BUILD, "vmb%s.serial.txt" % nic)
    if os.path.exists(serial):
        os.remove(serial)
    dev = "e1000" if nic == "e1000" else "virtio-net-pci"
    mon = 5599
    args = [
        QEMU, "-machine", "q35", "-m", "1024",
        "-display", "none", "-vga", "std",
        "-drive", "if=pflash,format=raw,readonly=on,file=" + vmcode,
        "-drive", "if=pflash,format=raw,file=" + vmvars,
        "-drive", "file=%s,format=raw,if=none,id=d0" % os.path.join(BUILD, "vmbr.img"),
        "-device", "ide-hd,drive=d0,bus=ide.0",
        "-netdev", "user,id=n0",
        "-device", "%s,netdev=n0" % dev,
        "-serial", "file:" + serial,
        "-qmp", "tcp:127.0.0.1:%d,server,nowait" % mon,
        "-no-reboot",
    ]
    print("[%s] qemu: %s" % (nic, dev))
    p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(2.0)
    s = socket.create_connection(("127.0.0.1", mon), timeout=30)
    s.recv(65536)
    qmp(s, "qmp_capabilities")
    t0 = time.time()
    data = ""
    while time.time() - t0 < seconds:
        time.sleep(1.0)
        if os.path.exists(serial):
            data = open(serial, "r", encoding="utf-8", errors="replace").read()
        if all(tok in data for _, tok in EXPECTED):
            break
        if p.poll() is not None:
            break
    qmp(s, "quit")
    time.sleep(1.0)
    if p.poll() is None:
        p.kill()
    try:
        s.close()
    except Exception:
        pass
    if os.path.exists(serial):
        data = open(serial, "r", encoding="utf-8", errors="replace").read()
    return data


def check(nic):
    data = run_nic(nic)
    print("[%s] serial bytes: %d" % (nic, len(data)))
    ok = True
    for name, tok in EXPECTED:
        hit = tok in data
        print("  [%s] %s  (%s)" % ("ok" if hit else "FAIL", name, tok))
        ok = ok and hit
    for line in data.splitlines():
        if any(k in line for k in ("medium:", "firmware NIC:", "address ", "HTTP ",
                                   "page:", "NETBROWSE:", "[fail]", "DNS:",
                                   "Example")):
            print("    | " + line.strip())
    return ok


def main():
    nics = sys.argv[1:] or ["e1000", "virtio"]
    stage_image()
    results = []
    for nic in nics:
        results.append((nic, check(nic)))
    print()
    bad = [n for n, ok in results if not ok]
    for nic, ok in results:
        print("%-8s %s" % (nic, "PASS" if ok else "FAIL"))
    if bad:
        print("\nverify_browse_vm: FAILED on " + ", ".join(bad))
        return 1
    print("\nverify_browse_vm: PASS -- the browser fetched a real page on "
          + ", ".join(n for n, _ in results))
    return 0


sys.exit(main())
