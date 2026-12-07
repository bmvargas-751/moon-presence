#!/usr/bin/env python3
"""Saca archivos de los DataN.bhd/.bdt de la copia propia de DS3 PC, a una carpeta FUERA del repo.

Uso: python3 -I tools/pc/ds3data.py --keys <ArchiveKeys.cs de UXM> --game <carpeta Game> --out <salida> /shader/x.dcx …
Las claves públicas de las cabeceras no van en el repo. Solo lee de la carpeta del juego.
"""
import argparse
import base64
import os
import re
import struct

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes


def der(b, at=0):
    """(etiqueta, contenido, siguiente) de un elemento DER."""
    n, p = b[at + 1], at + 2
    if n & 0x80:
        k = n & 0x7F
        n, p = int.from_bytes(b[p:p + k], "big"), p + k
    return b[at], b[p:p + n], p + n


def rsa_key(pem):
    _, seq, _ = der(base64.b64decode("".join(pem.split("-----")[2].split())))
    _, n, at = der(seq)
    return int.from_bytes(n, "big"), int.from_bytes(der(seq, at)[1], "big")


def rsa_header(data, key):
    """Cada bloque del tamaño de la clave da uno menos, sin relleno."""
    n, e = key
    size = (n.bit_length() + 7) // 8
    return b"".join(pow(int.from_bytes(data[i:i + size], "big"), e, n).to_bytes(size, "big")[1:] for i in range(0, len(data), size))


def path_hash(path):
    h = 0
    for c in path.lower().replace("\\", "/"):
        h = (h * 37 + ord(c)) & 0xFFFFFFFF
    return h


def entries(h):
    if h[:4] != b"BHD5":
        raise ValueError("cabecera mal descifrada")
    buckets, at = struct.unpack_from("<II", h, 16)
    for b in range(buckets):
        n, p = struct.unpack_from("<II", h, at + 8 * b)
        for i in range(n):
            name, size, offset, _, aes, real = struct.unpack_from("<IIqqqq", h, p + 40 * i)
            yield name, size, offset, aes, real


def body(bdt, h, size, offset, aes, real):
    bdt.seek(offset)
    d = bytearray(bdt.read(size))
    if aes:
        n, = struct.unpack_from("<i", h, aes + 16)
        for k in range(n):
            a, b = struct.unpack_from("<qq", h, aes + 20 + 16 * k)
            if a != -1 and a != b:
                x = Cipher(algorithms.AES(h[aes:aes + 16]), modes.ECB()).decryptor()
                d[a:b] = x.update(bytes(d[a:b])) + x.finalize()
    return bytes(d[:real] if real > 0 else d)


def main():
    p = argparse.ArgumentParser()
    for a in ("--keys", "--game", "--out"):
        p.add_argument(a, required=True)
    p.add_argument("paths", nargs="+")
    a = p.parse_args()
    pems = [rsa_key(m) for m in re.findall(r"-----BEGIN RSA PUBLIC KEY-----[^-]+-----END RSA PUBLIC KEY-----", open(a.keys, encoding="utf-8-sig").read())]
    want = {path_hash(x): x for x in a.paths}
    for name in ("Data1", "Data2", "Data3", "Data4", "Data5", "DLC1", "DLC2"):
        raw = open(os.path.join(a.game, name + ".bhd"), "rb").read()
        key = next((k for k in pems if rsa_header(raw[:(k[0].bit_length() + 7) // 8], k)[:4] == b"BHD5"), None)
        if not key:
            print(name, "sin clave")
            continue
        h = rsa_header(raw, key)
        with open(os.path.join(a.game, name + ".bdt"), "rb") as bdt:
            for e in entries(h):
                if e[0] in want:
                    d = body(bdt, h, *e[1:])
                    to = os.path.join(a.out, os.path.basename(want[e[0]]))
                    os.makedirs(a.out, exist_ok=True)
                    open(to, "wb").write(d)
                    print(f"{name}: {want[e[0]]}, {len(d)} bytes, {d[:4]}")


if __name__ == "__main__":
    main()
