#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Генерация src/ca_bundle.c из PEM-файла с корневыми сертификатами.

Все сертификаты склеиваются в один DER-буфер: mbedtls_x509_crt_parse()
принимает несколько DER-сертификатов подряд в одном буфере.
"""
import base64
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(HERE)


def main():
    src = os.path.join(PROJ, "certs", "cacert.pem")
    dst = os.path.join(PROJ, "src", "ca_bundle.c")
    if len(sys.argv) > 1:
        src = sys.argv[1]
    if len(sys.argv) > 2:
        dst = sys.argv[2]

    with open(src, "r", encoding="ascii", errors="replace") as f:
        pem = f.read()

    blocks = []
    cur = []
    inside = False
    for line in pem.splitlines():
        line = line.strip()
        if line.startswith("-----BEGIN CERTIFICATE-----"):
            inside = True
            cur = []
        elif line.startswith("-----END CERTIFICATE-----"):
            if inside and cur:
                blocks.append("".join(cur))
            inside = False
            cur = []
        elif inside:
            cur.append(line)

    ders = []
    for b in blocks:
        try:
            ders.append(base64.b64decode(b))
        except Exception:
            pass

    if not ders:
        print("no certificates found in %s" % src)
        return 1

    blob = b"".join(ders)

    # таблица смещений: mbedtls_x509_crt_parse_der() принимает ровно один
    # DER-сертификат, поэтому храним границы каждого сертификата в буфере.
    offsets = []
    pos = 0
    for d in ders:
        offsets.append((pos, len(d)))
        pos += len(d)

    out = []
    out.append("/* Сгенерировано автоматически: tools/gen_ca.py")
    out.append(" * Источник: %s (%d корневых сертификатов)." % (os.path.basename(src), len(ders)))
    out.append(" * Не редактировать вручную — перегенерируйте при обновлении cacert.pem. */")
    out.append('#include "ca_bundle.h"')
    out.append("")
    out.append("const unsigned int a7_ca_cert_count = %dU;" % len(ders))
    out.append("")
    out.append("const A7CaCert a7_ca_certs[] = {")
    for off, ln in offsets:
        out.append("    { %dU, %dU }," % (off, ln))
    out.append("};")
    out.append("")
    out.append("const unsigned int a7_ca_bundle_len = %dU;" % len(blob))
    out.append("")
    out.append("const unsigned char a7_ca_bundle[] = {")
    line = "   "
    for i, byte in enumerate(blob):
        piece = " 0x%02x," % byte
        if len(line) + len(piece) > 96:
            out.append(line)
            line = "   "
        line += piece
    if line.strip():
        out.append(line)
    out.append("};")
    out.append("")

    with open(dst, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))

    print("wrote %s: %d certs, %d bytes DER" % (dst, len(ders), len(blob)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
