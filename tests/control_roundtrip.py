# Run from Banshou.Native on Windows with pefile and psutil. Only temporary copies are modified.
import ctypes as c
import os
import shutil
import subprocess as sp
import sys
import tempfile
import time
from pathlib import Path

import pefile
import psutil

live = "--live" in sys.argv
if not __debug__:
    raise RuntimeError("Do not use -O with assertion-based tests")
u, k = c.windll.user32, c.windll.kernel32


def windows(parent=0, pid=None):
    out = {}

    @c.WINFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p)
    def cb(h, _):
        n = c.c_ulong()
        u.GetWindowThreadProcessId(h, c.byref(n))
        if pid is None or n.value == pid:
            out[u.GetDlgCtrlID(h) if parent else h] = h
        return 1

    u.EnumChildWindows(parent, cb, 0)
    return out


def title(h):
    b = c.create_unicode_buffer(256)
    u.SendMessageW(h, 13, 256, b)
    return b.value


def test(p, v):
    with tempfile.TemporaryDirectory(dir=Path.cwd() if live else None) as d:
        if live:
            shutil.copytree(p.parent, d, dirs_exist_ok=True)
            g = sp.Popen(
                ["Ekd5.exe"],
                executable=str(Path(d) / p.name),
                cwd=d,
                env=dict(os.environ, __COMPAT_LAYER="WINXPSP3"),
            )
        else:
            exe = shutil.copy(p, d)
            for dll in p.parent.glob("*.dll"):
                shutil.copy(dll, d)
            pe = pefile.PE(exe, fast_load=True)
            offset = pe.get_offset_from_rva(pe.OPTIONAL_HEADER.AddressOfEntryPoint)
            revive = pe.get_offset_from_rva(0x92C0 if v == 66 else 0x92C7)
            pe.close()
            with open(exe, "r+b") as f:
                f.seek(offset)
                f.write(bytes.fromhex("ebfe"))
                # Stand-in for the battle engine: record revival as HP = 1.
                f.seek(revive)
                f.write(bytes.fromhex("c705307b4a0001000000c21000"))
            g = sp.Popen([exe], cwd=d)
        w = None
        try:
            time.sleep(8 if live else 0.35)
            if not live:
                # Wait for the temporary entry loop before suspending the main thread.
                process = psutil.Process(g.pid)
                for _ in range(120):
                    if process.cpu_times().user > 0.15:
                        break
                    time.sleep(0.1)
                else:
                    raise RuntimeError("Test fixture did not finish loading")
                process.suspend()
            assert g.poll() is None
            print(v)

            def read(a, n):
                buf = c.create_string_buffer(n)
                assert k.ReadProcessMemory(int(g._handle), a, buf, n, None)
                return buf.raw

            def write(a, data):
                assert k.WriteProcessMemory(int(g._handle), a, data, len(data), None)

            if not live:
                write(0x4A7B2E, b"\x05")
            if not live:
                write(0x4A7B2C, b"\x03")

            def attach():
                nonlocal w
                w = sp.Popen(["dist/扳手.exe", "--attach-pid", str(g.pid)])
                for _ in range(350):
                    time.sleep(0.1)
                    for h in windows(pid=w.pid):
                        b = windows(h)
                        if 1299 in b and u.IsWindowEnabled(u.GetParent(b[1001])):
                            print(title(b[1299]))
                            return h, b
                raise RuntimeError(
                    [
                        title(windows(h)[1299])
                        for h in windows(pid=w.pid)
                        if 1299 in windows(h)
                    ]
                )

            h, b = attach()
            sites = [
                [0x43D574, 0x43D5A5, 0x43E359, 0x44E748, 0x44E754, 0x455379],
                [0x4242AA if v == 66 else 0x4242AF, 0x437BC0, 0x454405, 0x455646],
                [0x44E9D3],
                [0x43D5DC],
                [0x43F74F],
                [0x4387B7, 0x437D59],
                [0x412D82, 0x43D529, 0x43D540] if v == 66 else [0x44E570, 0x44EA73],
                [0x4A7B2E],
                [],
            ]

            def click(i):
                u.SendMessageW(b[1001 + i], 245, 0, 0)
                return u.SendMessageW(b[1001 + i], 240, 0, 0)

            for i, group in enumerate(sites[:7] if live else sites):
                snapshot = lambda: [read(a, 6) for a in group]
                orig = snapshot()
                on = click(i)
                if i == 8:
                    time.sleep(1.6)
                    assert read(0x4A7B30, 4) == bytes([1, 0, 0, 0]), title(b[1299])
                new = snapshot()
                msg = title(b[1299])
                off = click(i) if on else -1
                print(i + 1, on, off, msg, [x.hex() for x in new], snapshot() == orig)
                assert (
                    on == 1
                    and off == 0
                    and orig == snapshot()
                    and all(x != y for x, y in zip(orig, new))
                )
                if i == 7:
                    assert new[0][0] == 1 and orig[0][0] == 5
                if i == 8:
                    write(0x4A7B30, bytes(4))
                    time.sleep(1.3)
                    assert read(0x4A7B30, 4) == bytes(4)

            def target(a):
                assert read(a, 1) == bytes([232])
                return (a + 5 + int.from_bytes(read(a + 1, 4), "little")) & 0xFFFFFFFF

            snapshot = lambda: [
                [read(a, 6) for a in group]
                for group in (sites[:7] if live else sites[:8])
            ]
            before = snapshot()
            if v != 66:
                original = target(0x44E570)
            for i in range(7):
                assert click(i) == 1
            if v != 66:
                dest = target(0x44E570)
                assert dest == target(0x44EA73)
                assert target(dest + 9) == original and target(dest + 0x3C) == 0x43E6AA
                assert read(dest + 0x19, 1) == bytes([48])
            if live:
                time.sleep(2)
                assert all(
                    u.SendMessageW(b[1001 + i], 240, 0, 0) == 1 for i in range(7)
                )
            else:
                w.kill()
                w.wait()
                h, b = attach()
                for i in reversed(range(7)):
                    assert u.SendMessageW(b[1001 + i], 240, 0, 0) == 1, (
                        v,
                        i,
                        title(b[1299]),
                    )
                    assert click(i) == 0, (v, i, title(b[1299]))
                assert before == snapshot()
                print("reattach and cancel PASS")
                for i in range(8):
                    assert click(i) == 1
            u.PostMessageW(h, 16, 0, 0)
            w.wait(timeout=10)
            assert before == snapshot()
            assert g.poll() is None
            print("close and restore PASS")
        finally:
            if w and w.poll() is None:
                w.kill()
                w.wait()
            g.kill()
            g.wait(timeout=4)
            if live:
                time.sleep(2)


paths = [
    next(Path("../../基底").glob(p))
    for p in [
        "刘备6.4*/Ekd5.exe",
        "加强版6.5未加密版/加强版6.5未加密版/Ekd5.exe",
        "复刻版6.6山贼/Ekd5.exe",
    ]
]
if __name__ == "__main__":
    for v, p in enumerate(paths, 64):
        test(p, v)
