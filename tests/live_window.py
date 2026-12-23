"""Windows GUI test on an isolated copy of the release. --live uses anonymous APIs."""
import ctypes as c
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import os
import secrets

u = c.windll.user32
send = u.SendMessageW
send.argtypes = [c.c_void_p, c.c_uint, c.c_size_t, c.c_void_p]
send.restype = c.c_ssize_t


def wait(fn, timeout=10):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        result = fn()
        if result:
            return result
        time.sleep(.08)
    raise TimeoutError(fn)


def window(pid, kind):
    h = 0
    while True:
        h = u.FindWindowExW(0, h, kind, None)
        if not h:
            return 0
        owner = c.c_ulong()
        u.GetWindowThreadProcessId(h, c.byref(owner))
        if owner.value == pid and u.IsWindowVisible(h):
            return h


def text(h):
    buf = c.create_unicode_buffer(65536)
    send(h, 13, len(buf), buf)
    return buf.value


def click(h, ident):
    button = u.GetDlgItem(h, ident)
    assert button and u.IsWindowEnabled(button), f"missing/disabled button {ident}"
    u.PostMessageW(button, 0xF5, 0, 0)


def run(folder, profile):
    exe = folder / "Agent7XP.exe"
    shutil.copyfile(Path(__file__).resolve().parents[1] / "dist/Agent7XP.exe", exe)
    start = time.monotonic()
    p = subprocess.Popen([exe], cwd=folder)
    try:
        h = wait(lambda: window(p.pid, "Agent7XPMain"))
        wait(lambda: u.IsWindowVisible(h))
        print("Visible PID", p.pid, "startup ms", int(1000 * (time.monotonic() - start)), flush=True)
        chat = u.GetDlgItem(h, 1101)
        for ident, expected in [(1112, "Системный диск"), (1111, "Сетевые адаптеры")]:
            click(h, ident)
            wait(lambda: expected in text(chat) and u.IsWindowEnabled(u.GetDlgItem(h, 1103)))
            print("PASS", ident, flush=True)
        click(h, 1110)
        settings = wait(lambda: window(p.pid, "Agent7XPSettings"))
        if profile:
            send(u.GetDlgItem(settings, 2010), 12, 0, c.create_unicode_buffer(profile))
            click(settings, 2103)
            dialog = wait(lambda: window(p.pid, "#32770"))
            print("Dialog",text(dialog),text(u.GetDlgItem(dialog,65535))[:100],flush=True)
            u.PostMessageW(dialog,16,0,0)
            wait(lambda: u.IsWindowEnabled(settings))
            assert (folder / "agent7xp.keys").exists(), "gateway profile not saved"
        click(settings, 2104)
        wait(lambda: u.IsWindowEnabled(h))
        if profile:
            click(h, 1115)
            wait(lambda: "Чат очищен" in text(chat))
            msg = c.create_unicode_buffer("Без инструментов, ответь только текстом: сколько будет 17 + 25?")
            send(u.GetDlgItem(h, 1102), 12, 0, msg)
            u.PostMessageW(u.GetDlgItem(h, 1102), 0x100, 13, 1)
            wait(lambda: "17 + 25" in text(chat) and u.IsWindowEnabled(u.GetDlgItem(h, 1103)), 130)
            result = text(chat)
            print(result[-300:], flush=True)
            assert "42" in result and "agent-normal" in text(u.GetDlgItem(h,1104))
        u.PostMessageW(h, 16, 0, 0)
        assert p.wait(8) == 0
        print("PASS clean exit", flush=True)
    finally:
        if p.poll() is None:
            p.terminate()
            p.wait()


if __name__ == "__main__":
    for mode in (["LLM7 + Kilo"] if "--live" in sys.argv else [None]):
        with tempfile.TemporaryDirectory() as tmp:
            if not mode:
                run(Path(tmp), None)
                continue
            token = secrets.token_hex(24)
            env = {k:v for k,v in os.environ.items() if k.upper() in ("SYSTEMROOT","PATH","TEMP","TMP")}
            env.update(AGENT_TOKENS=token, PORT="0", HOST="127.0.0.1")
            env.update(ENABLE_LLM7="1", ENABLE_KILO="1")
            print("Testing",mode,flush=True)
            server = subprocess.Popen(["node","provider/server.mjs"],env=env,stdout=subprocess.PIPE,text=True)
            try:
                port = int(server.stdout.readline().split()[-1])
                run(Path(tmp), f"http://127.0.0.1:{port}|{token}")
            finally:
                server.terminate()
                server.wait()
