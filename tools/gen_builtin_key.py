#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Генерация src/builtin_key.c: обфускация встроенного ключа.

Схема (НЕ криптография, только защита от случайного просмотра):
  h       = SHA-256(A7_BUILTIN_KEY_SEED)
  block_i = SHA-256(h || uint32_le(i))
  blob[i] = plain[i] XOR block_i[i % 32]

Декодирование — cfg.c (builtin_key_decode / builtin_key()).

Использование:
  python tools/gen_builtin_key.py <provider> <url> <key> [outfile]
  Ключ можно взять из переменной окружения A7_BUILTIN_KEY (безопаснее,
  чем в командной строке); тогда третий аргумент не нужен.
"""
import hashlib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(HERE)
SEED = b"Agent7XP/builtin-key/v1"


def derive_block(seed_hash, i):
    h = hashlib.sha256()
    h.update(seed_hash)
    h.update(struct.pack("<I", i))
    return h.digest()


def obfuscate(plain):
    sh = hashlib.sha256(SEED).digest()
    blob = bytearray(len(plain))
    for i, b in enumerate(plain):
        blob[i] = b ^ derive_block(sh, i // 32)[i % 32]
    return bytes(blob)


def c_array(name, data):
    lines = []
    lines.append("const unsigned char %s[] = {" % name)
    line = "   "
    for byte in data:
        piece = " 0x%02x," % byte
        if len(line) + len(piece) > 96:
            lines.append(line)
            line = "   "
        line += piece
    if line.strip():
        lines.append(line)
    lines.append("};")
    return "\n".join(lines)


def main():
    provider = sys.argv[1] if len(sys.argv) > 1 else "groq"
    url = sys.argv[2] if len(sys.argv) > 2 else "https://api.groq.com/openai/v1/chat/completions"
    key = sys.argv[3] if len(sys.argv) > 3 else os.environ.get("A7_BUILTIN_KEY", "")
    out = sys.argv[4] if len(sys.argv) > 4 else os.path.join(PROJ, "src", "builtin_key.c")

    blob = obfuscate(key.encode("utf-8"))
    if not blob:
        blob = bytes([0])

    text = []
    text.append("/* Agent7XP — встроенный API-ключ (обфусцирован, см. tools/gen_builtin_key.py). */")
    text.append('#include "builtin_key.h"')
    text.append("")
    text.append(c_array("a7_builtin_key_blob", blob))
    text.append("")
    text.append("const unsigned int a7_builtin_key_blob_len = %dU;" % len(blob))
    text.append("")
    text.append('const char a7_builtin_key_provider[] = "%s";' % provider)
    text.append('const char a7_builtin_key_url[] = "%s";' % url)
    text.append("")

    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(text))

    print("wrote %s: blob %d bytes (key %d chars)" % (out, len(blob), len(key)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
