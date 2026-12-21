#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Докачка файла по HTTP Range с ограничением по времени.

Использование: dl.py <url> <out> [max_seconds]
Продолжает с того места, где остановились (файл может уже существовать).
"""
import os
import sys
import time
import urllib.request

CHUNK = 256 * 1024


def main():
    if len(sys.argv) < 3:
        print("usage: dl.py <url> <out> [max_seconds]")
        return 2
    url = sys.argv[1]
    out = sys.argv[2]
    budget = float(sys.argv[3]) if len(sys.argv) > 3 else 480.0
    t0 = time.time()

    total = None
    try:
        req = urllib.request.Request(url, method="HEAD")
        with urllib.request.urlopen(req, timeout=60) as r:
            cl = r.headers.get("Content-Length")
            if cl:
                total = int(cl)
    except Exception as e:
        print("HEAD failed: %s" % e)

    have = os.path.getsize(out) if os.path.exists(out) else 0
    if total is not None and have >= total:
        print("already complete: %d bytes" % have)
        return 0

    mode = "ab" if have else "wb"
    f = open(out, mode)
    try:
        while True:
            if time.time() - t0 > budget:
                print("time budget reached at %d bytes" % f.tell())
                f.close()
                return 3
            start = f.tell()
            end = start + 8 * 1024 * 1024 - 1
            if total is not None:
                end = min(end, total - 1)
            req = urllib.request.Request(url)
            req.add_header("Range", "bytes=%d-%d" % (start, end))
            try:
                with urllib.request.urlopen(req, timeout=120) as r:
                    got = 0
                    while True:
                        if time.time() - t0 > budget:
                            break
                        b = r.read(CHUNK)
                        if not b:
                            break
                        f.write(b)
                        got += len(b)
            except Exception as e:
                print("range %d-%d failed: %s" % (start, end, e))
                time.sleep(2)
                continue
            pos = f.tell()
            if total is not None and pos >= total:
                print("done: %d bytes" % pos)
                f.close()
                return 0
            if got == 0:
                print("no progress at %d" % pos)
                f.close()
                return 4
            print("progress: %.1f MB / %s" % (pos / 1048576.0,
                                              ("%.1f MB" % (total / 1048576.0)) if total else "?"))
            sys.stdout.flush()
    finally:
        try:
            f.close()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
