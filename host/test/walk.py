"""Lleva al personaje por una lista de puntos, en la prueba en vivo: mira dónde está, gira y anda, hasta llegar.
Uso: host/test/walk.py x,z [x,z …]     sin puntos: dice dónde está. Sale con 1 si no llega."""
import math
import os
import subprocess
import sys
import time

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.environ.get("BB_OUT") or os.path.expanduser("~/bb-work/host/out-test")
BEHIND = 3.4  # lo que va la cámara por detrás
TURN = 0.119  # grados por milisegundo, con la palanca a 120


def pad(*order):
    subprocess.run([REPO + "/host/pad.sh", *map(str, order)], check=True, env={**os.environ, "BB_OUT": OUT})


def where():
    pad("-", "-", 250)  # que la cámara se asiente
    x, y, z, yaw = map(float, open(OUT + "/camera.txt").read().split())
    a = math.radians(yaw)
    try:  # la posición exacta del personaje (#112, con --live); la cámara solo da hacia dónde mira
        p = open(OUT + "/player.txt").read().split()
        if time.time() - os.path.getmtime(OUT + "/player.txt") < 2:
            return float(p[-4]), float(p[-3]), float(p[-2]), yaw
    except (OSError, ValueError, IndexError):
        pass
    return x + BEHIND * math.sin(a), y, z + BEHIND * math.cos(a), yaw


def walk(px, pz):
    best, stuck = 1e9, 0
    for _ in range(25):
        x, _, z, yaw = where()
        far = math.hypot(px - x, pz - z)
        if far < 0.9:
            return True
        stuck = 0 if far < best - 0.2 else stuck + 1
        best = min(best, far)
        if stuck > 2:  # contra algo: un paso atrás y a un lado, cada vez al otro
            pad("sa" if stuck % 2 else "sd", "-", 500)
            if stuck > 6:
                break
            continue
        turn = (math.degrees(math.atan2(px - x, pz - z)) - yaw + 180) % 360 - 180
        if abs(turn) > 5:
            pad("-", "-", round(abs(turn) / TURN), 120 if turn > 0 else -120, 0)
        pad("w", "-", min(1500, 150 + round(far * 250)))
    print("no llega a %.1f,%.1f; está en %.1f,%.1f" % (px, pz, x, z))
    return False


if __name__ == "__main__":
    ok = all(walk(*map(float, p.split(","))) for p in sys.argv[1:])
    print("en %.1f,%.1f (altura %.1f), mirando a %.0f°" % (lambda w: (w[0], w[2], w[1], w[3]))(where()))
    sys.exit(not ok)
