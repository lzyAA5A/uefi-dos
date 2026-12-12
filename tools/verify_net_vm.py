"""Prove the firmware-NIC code path without the machine: boot UEFI-DOS under
QEMU + EDK2 with a real (emulated) NIC and let plat_net_* run against a
genuine EFI_SIMPLE_NETWORK driver -- the same driver model a laptop firmware
publishes.

    python tools\\verify_net_vm.py            # e1000 and virtio-net, both must pass
    python tools\\verify_net_vm.py e1000      # just one

What it does, per NIC:
  1. assembles build\\vmsnp\\ (BOOTX64.EFI + NETBOOT.EXE + CONFIG.SYS + AUTOEXEC),
  2. builds build\\vmsnp.img from it (tools\\make_tree_image.py),
  3. boots QEMU with that NIC behind QEMU's user-mode network (a DHCP server,
     a DNS relay and an ICMP responder all come with it, so nothing here is
     canned by us -- if the guest's own stack is wrong, this fails),
  4. reads the UEFI-DOS console off COM1 and asserts the expected lines.

Exit code 0 only when every assertion holds for every NIC.  The serial log is
kept at build\\vm<nic>.serial.txt so a failure can be read afterwards.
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
    "NET",
    "RUN64 TOOLS\\NETBOOT.EXE --log \\NETLOG.TXT",
    "RUN64 TOOLS\\NETBOOT.EXE --log \\NETDNS.TXT --dns www.example.com",
    "RUN64 TOOLS\\NETBOOT.EXE --log \\NETALL.TXT --dns www.example.com --http www.example.com",
    "ECHO.",
    "ECHO ==== NETLOG.TXT ====",
    "TYPE \\NETLOG.TXT",
    "ECHO.",
    "ECHO ==== NETDNS.TXT ====",
    "TYPE \\NETDNS.TXT",
    "ECHO.",
    "ECHO ==== NETALL.TXT ====",
    "TYPE \\NETALL.TXT",
]

CONFIG_SYS = ["FILES=40", "LASTDRIVE=D", "EXECHIGH=ON", "MOUSESPEED=2"]

# Every one of these must appear in the guest console, per NIC.
EXPECTED = [
    ("medium line says wire", "medium: PHYSICAL WIRE"),
    ("firmware NIC opened", "firmware NIC: opened"),
    ("dhcp+arp+ping run", "NETBOOT: 8 ok, 0 failed"),
    ("dns run", "NETBOOT: 9 ok, 0 failed"),
    ("dns + tcp run", "NETBOOT: 10 ok, 0 failed"),
    ("a page came back", "HTTP/1."),
    ("a name resolved", "DNS: "),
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
    """Assemble build\\vmsnp\\ and turn it into build\\vmsnp.img."""
    src = os.path.join(BUILD, "vmsnp")
    if os.path.isdir(src):
        shutil.rmtree(src, ignore_errors=True)
    boot = os.path.join(src, "EFI", "BOOT")
    tools = os.path.join(src, "TOOLS")
    os.makedirs(boot)
    os.makedirs(tools)
    efi = os.path.join(BUILD, "BOOTX64.EFI")
    nb = os.path.join(BUILD, "sdk", "NETBOOT.EXE")
    for p in (efi, nb):
        if not os.path.exists(p):
            raise SystemExit("missing " + p + " -- build the EFI and the SDK first")
    shutil.copyfile(efi, os.path.join(boot, "BOOTX64.EFI"))
    shutil.copyfile(nb, os.path.join(tools, "NETBOOT.EXE"))
    with open(os.path.join(src, "CONFIG.SYS"), "w", encoding="ascii", newline="\n") as f:
        f.write("\n".join(CONFIG_SYS) + "\n")
    with open(os.path.join(src, "AUTOEXEC.BAT"), "w", encoding="ascii", newline="\n") as f:
        f.write("\n".join(AUTOEXEC) + "\n")
    img = os.path.join(BUILD, "vmsnp.img")
    if os.path.exists(img):
        os.remove(img)
    rc = subprocess.call([PY, os.path.join(ROOT, "tools", "make_tree_image.py"),
                          img, src, "--size-mb", "64"])
    if rc != 0:
        raise SystemExit("make_tree_image.py failed")


def run_nic(nic, seconds=60):
    code, varsf = find_fw()
    vmcode = os.path.join(BUILD, "vmcode.fd")
    vmvars = os.path.join(BUILD, "vmvars.fd")
    shutil.copyfile(code, vmcode)
    shutil.copyfile(varsf, vmvars)
    serial = os.path.join(BUILD, "vm%s.serial.txt" % nic)
    if os.path.exists(serial):
        os.remove(serial)
    dev = "e1000" if nic == "e1000" else "virtio-net-pci"
    mon = 5599
    args = [
        QEMU, "-machine", "q35", "-m", "1024",
        "-display", "none", "-vga", "std",
        "-drive", "if=pflash,format=raw,readonly=on,file=" + vmcode,
        "-drive", "if=pflash,format=raw,file=" + vmvars,
        "-drive", "file=%s,format=raw,if=none,id=d0" % os.path.join(BUILD, "vmsnp.img"),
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
        # every expectation seen -> the guest finished its script, stop early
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
    # the interesting lines, for the log
    for line in data.splitlines():
        if any(k in line for k in ("medium:", "firmware NIC:", "address ", "NETBOOT:",
                                   "wire frames", "DNS:", "[fail]")):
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
        print("\nverify_net_vm: FAILED on " + ", ".join(bad))
        return 1
    print("\nverify_net_vm: PASS -- the firmware NIC path works on "
          + ", ".join(n for n, _ in results))
    return 0


sys.exit(main())
