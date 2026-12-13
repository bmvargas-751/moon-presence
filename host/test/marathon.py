"""Juega seguido en la prueba en vivo (#16); lo llama routes/marathon.sh.
Uso: marathon.py LÁMPARAS.tsv SEGUNDOS [por cuál empezar]     sale con 1 si el juego se cierra o no vuelve al Sueño"""
import csv
import math
import os
import random
import re
import struct
import subprocess
import sys
import time

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__)), os.path.dirname(os.path.abspath(__file__)) + "/../../tools/nav"]
import navmesh  # noqa: E402
import walk  # noqa: E402

OUT, DREAM = walk.OUT, "m21_00_00_00"
ORDER = [18, 19, 20, 21, 16, 17, 13, 14, 15, 11, 12, 32, 33, 38, 40, 34, 35, 36, 37, 42, 43, 39, 41, 22, 23, 24, 10, 25, 26, 27,
         28, 29, 30, 31, 44, 45, 46, 47, 49, 50, 51, 52, 53, 54]
STAY, DEATHS = 240, 2  # segundos y muertes, como mucho, en cada zona


class Closed(Exception):
    pass


class Died(Exception):
    pass


class Log:  # run.log, leído a trozos
    def __init__(self):
        self.at, self.loads, self.refused, self.end = 0, 0, 0, ""

    def read(self):
        with open(OUT + "/run.log", "rb") as f:
            f.seek(self.at)
            data = f.read()
        data = data[:data.rfind(b"\n") + 1]
        self.at += len(data)
        self.loads += data.count("«CSChrThread0» creado".encode())
        self.refused += data.count("el juego no crea".encode())
        m = re.search("(== FALLO|== El juego lanza|== __stack_chk_fail|== El hilo principal|887a00|salir \\().*".encode(), data)
        if m and not self.end:
            self.end = m.group(0).decode("utf-8", "replace")[:150]
        if self.end:
            raise Closed(self.end)


log, meshes, foes = Log(), {}, {}


def say(text):
    line = time.strftime("%H:%M:%S ") + text
    print(line, flush=True)
    with open(OUT + "/marathon.txt", "a") as f:
        f.write(line + "\n")


def pad(*order):
    t = time.time()
    subprocess.run([walk.REPO + "/host/pad.sh", *map(str, order)], env={**os.environ, "BB_OUT": OUT}, stdout=subprocess.DEVNULL)
    log.read()
    if time.time() - t > 38:
        raise Closed("el juego no responde al mando")


def act(*order):  # como pad, dentro de una zona: avisa si ha habido una carga, que aquí es una muerte
    n = log.loads
    pad(*order)
    if log.loads > n:
        raise Died


def player():
    for _ in range(5):
        try:
            p = open(OUT + "/player.txt").read().split()
            return p[0], tuple(map(float, p[-4:-1]))
        except (OSError, ValueError, IndexError):
            time.sleep(0.1)
    return "", (0, 0, 0)


def wait_play(name, secs=90):  # hasta estar en ese mapa, quieto y jugando
    end = time.time() + secs
    while time.time() < end:
        pad("-", "-", 700)
        if player()[0] == name:
            pad("-", "-", 6000)
            return True
    return False


def flag(n):
    with open(OUT + "/debug-cmd.txt", "w") as f:
        f.write(f"flag {n} 1\n")


def travel(number, name):
    for _ in range(3):
        flag(number)
        if wait_play(name):
            return True
    return False


def enemies(name):  # las piezas del .msb con nombre interno cNNNN_NNNN (en +8), menos las humanas (c0000)
    if name not in foes:
        data, at = navmesh.formats.dcx(f"{navmesh.GAME}/dvdroot_ps4/map/MapStudio/{name}.msb.dcx"), 0x10
        foes[name] = []
        while 0 < at < len(data):
            count, title = struct.unpack_from("<iq", data, at + 4)
            offs = struct.unpack_from(f"<{count}q", data, at + 16)
            if navmesh.formats.wstr(data, title) == "PARTS_PARAM_ST":
                for o in offs[:-1]:
                    inner = navmesh.formats.wstr(data, o + struct.unpack_from("<q", data, o + 8)[0])
                    if re.match(r"c(?!0000)\d{4}_", inner):
                        foes[name].append(struct.unpack_from("<3f", data, o + 0x28))
            at = offs[-1] if offs else 0
    return foes[name]


def way(name, a, b):
    try:
        if name not in meshes:
            meshes[name] = navmesh.Mesh(name)
        pts = meshes[name].path(a, b, [])
        return [(p[0], p[2]) for p in navmesh.thin(pts[1:], 3)] if pts else []
    except Exception:  # sin malla o sin camino: recto
        return []


def fight(times):
    for _ in range(times):
        act("-", "r1", 150)
        act("-", "-", 450)
        act("-", "r1", 150)
        act("-", "-", 450)
        act(random.choice(["w", "a", "d", "s"]), "circle,tap", 600)


def go(px, pz, until):  # hacia un punto; False si se atasca
    best = 1e9
    for step in range(12):
        x, _, z, yaw = walk.where()
        log.read()
        far = math.hypot(px - x, pz - z)
        if far < 1.5 or time.time() > until:
            return True
        if step > 2 and far > best - 0.2:
            act("sa" if step % 2 else "sd", "circle,tap", 500)
        best = min(best, far)
        turn = (math.degrees(math.atan2(px - x, pz - z)) - yaw + 180) % 360 - 180
        if abs(turn) > 8:
            act("-", "-", round(abs(turn) / walk.TURN), 120 if turn > 0 else -120, 0)
        act("w", "-", min(1500, 150 + round(far * 250)))
    return False


def zone(name):  # andar hacia los enemigos y pelear; devuelve (muertes, metros, enemigos a los que llegó)
    end, deaths, metres, met, done = time.time() + STAY, 0, 0.0, 0, set()
    while time.time() < end and deaths < DEATHS:
        n = log.loads
        try:
            where, at = player()
            left = sorted((math.dist(at, p), p) for p in enemies(name) if p not in done and abs(p[1] - at[1]) < 15)
            if where != name or not left:
                act("w", "-", 1500)
                fight(2)
                act("-", "-", 600, 120, 0)
                continue
            foe = left[0][1]
            done.add(foe)
            ok = True
            for i, p in enumerate(way(name, at, foe) or [(foe[0], foe[2])]):
                ok = go(*p, end)
                if not ok or time.time() > end:
                    break
                if i % 4 == 3:
                    fight(1)
            metres += math.dist(at, player()[1])
            met += ok
            fight(3)
        except Died:
            deaths += 1
            say(f"   muerte {deaths}: reaparece")
            if not wait_play(name):
                say("   tras morir está en " + player()[0])
                if player()[0] == DREAM:
                    break
        except subprocess.CalledProcessError:
            log.read()
        if log.loads > n + 1:
            say(f"   {log.loads - n} cargas seguidas")
    return deaths, metres, met


def shot(name):
    try:
        from PIL import Image
        os.makedirs(OUT + "/marathon", exist_ok=True)
        Image.open(OUT + "/live.bmp").convert("RGB").resize((960, 540)).save(f"{OUT}/marathon/{name}.png")
    except Exception as e:
        say(f"   sin captura: {e}")


def telemetry(since):  # de la telemetría, desde el segundo since: (segundo, fps, tirones, privada, libre, libre B)
    rows = [r for r in csv.DictReader(open(OUT + "/telemetry.csv")) if r.get("gfx_b_free_mb")]
    part = [r for r in rows if int(r["t_s"]) > since] or rows[-1:]
    return (int(rows[-1]["t_s"]), sum(int(r["frames"]) for r in part) / len(part), sum(int(r["frames_over_40ms"]) for r in part),
            int(rows[-1]["private_mb"]), min(int(r["gfx_free_mb"]) for r in part), min(int(r["gfx_b_free_mb"]) for r in part))


def main():
    table = {int(r[0]): r for r in csv.reader(open(sys.argv[1]), delimiter="\t")}
    end, i = time.time() + float(sys.argv[2]), int(sys.argv[3]) if len(sys.argv) > 3 else 0
    path = OUT + "/marathon.tsv"
    if not os.path.exists(path):
        with open(path, "w") as f:
            f.write("hora\tlámpara\tmapa\tzona\tresultado\tmuertes\tmetros\tenemigos\tsegundo\tfps\ttirones\tprivada_mb\tlibre_mb\tlibre_b_mb\tno_creados\n")
    second = 0
    try:
        while time.time() < end:
            n = ORDER[i % len(ORDER)]
            i += 1
            _, name, title, _, _, there, home, pos = table[n][:8]
            say(f"lámpara {n}: {title} ({name})")
            deaths, metres, met, result = 0, 0, 0, "bien"
            if travel(there, name):
                shot(f"{i:03d}-{n}")
                deaths, metres, met = zone(name)
                if player()[0] != DREAM and not travel(home, DREAM):
                    result = "no vuelve al Sueño"
            else:
                result = "no llega: " + player()[0]
            second, *t = telemetry(second)
            row = [time.strftime("%H:%M:%S"), n, name, title, result, deaths, round(metres), met, second, f"{t[0]:.1f}", *t[1:], log.refused]
            with open(path, "a") as f:
                f.write("\t".join(map(str, row)) + "\n")
            say(f"   {result}; {deaths} muertes, {metres:.0f} m, {met} enemigos; {t[0]:.1f} fps, privada {t[2]} MB, libre {t[3]} y {t[4]} MB")
            if result != "bien" and player()[0] != DREAM:
                say("se reabre: " + result)
                return 1
    except Closed as e:
        say(f"el juego se ha cerrado: {e}")
        return 1
    say("tiempo cumplido")
    return 0


if __name__ == "__main__":
    sys.exit(main())
