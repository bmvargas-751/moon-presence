#!/usr/bin/env python3
"""Servidor HTTP + SQLite de referencia para la etapa 1 del modo online de Bloodborne (#66).

Sirve:
  - ss.info (`Game.Network.SsInfoUrl`): `<ss>0</ss>` y las 37 direcciones `<api_X>` apuntando a este mismo servidor.
  - Registro completo de cabeceras y cuerpos de cualquier endpoint `api_*` que envíe el juego, para
    inspeccionar el formato exacto en disco sin depender de servidores externos.
  - El login (`/basic_utils/login`) y `SyncCharaId` con el formato que lee BB 1.09; el resto de peticiones, con sus
    listas vacías (paso 2: mensajes, manchas de sangre, fantasmas y cálices, que el almacén SQLite ya guarda).

Uso:
  python3 tools/online/mock_server.py --port 18080 --db /tmp/bb-online.sqlite3
  # y en el host: bbnative.exe ... --online http://127.0.0.1:18080
"""

from __future__ import annotations

import argparse
import base64
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import sqlite3
import threading
import time
from urllib.parse import urlparse


SCHEMA = """
CREATE TABLE IF NOT EXISTS wire_captures (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    ts INTEGER NOT NULL,
    method TEXT NOT NULL,
    path TEXT NOT NULL,
    orig_url TEXT NOT NULL,
    account_id TEXT NOT NULL,
    online_name TEXT NOT NULL,
    headers_json TEXT NOT NULL,
    body BLOB NOT NULL
);

CREATE TABLE IF NOT EXISTS sessions (
    account_id TEXT PRIMARY KEY,
    online_name TEXT NOT NULL,
    session_token TEXT NOT NULL,
    last_seen INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS blood_messages (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    area_id TEXT NOT NULL,
    account_id TEXT NOT NULL,
    online_name TEXT NOT NULL,
    good INTEGER NOT NULL DEFAULT 0,
    bad INTEGER NOT NULL DEFAULT 0,
    payload BLOB NOT NULL,
    created_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS bloodstains (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    area_id TEXT NOT NULL,
    account_id TEXT NOT NULL,
    payload BLOB NOT NULL,
    created_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS ghosts (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    area_id TEXT NOT NULL,
    account_id TEXT NOT NULL,
    payload BLOB NOT NULL,
    created_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS chalice_channels (
    glyph TEXT PRIMARY KEY,
    account_id TEXT NOT NULL,
    online_name TEXT NOT NULL,
    privacy INTEGER NOT NULL DEFAULT 0,
    payload BLOB NOT NULL,
    created_at INTEGER NOT NULL
);
"""


class OnlineStore:
    def __init__(self, db_path: str = ":memory:") -> None:
        self._lock = threading.Lock()
        self._conn = sqlite3.connect(db_path, check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        with self._conn:
            self._conn.executescript(SCHEMA)

    def close(self) -> None:
        with self._lock:
            self._conn.close()

    def record_wire(
        self,
        method: str,
        path: str,
        orig_url: str,
        account_id: str,
        online_name: str,
        headers: dict[str, str],
        body: bytes,
    ) -> int:
        now = int(time.time())
        with self._lock, self._conn:
            cur = self._conn.execute(
                """INSERT INTO wire_captures
                   (ts, method, path, orig_url, account_id, online_name, headers_json, body)
                   VALUES (?, ?, ?, ?, ?, ?, ?, ?)""",
                (now, method, path, orig_url, account_id, online_name, json.dumps(headers, sort_keys=True), body),
            )
            return int(cur.lastrowid)

    def login(self, account_id: str, online_name: str) -> str:
        now = int(time.time())
        token = f"sess_{account_id}_{now:x}"
        with self._lock, self._conn:
            self._conn.execute(
                """INSERT INTO sessions (account_id, online_name, session_token, last_seen)
                   VALUES (?, ?, ?, ?)
                   ON CONFLICT(account_id) DO UPDATE SET
                     online_name = excluded.online_name,
                     session_token = excluded.session_token,
                     last_seen = excluded.last_seen""",
                (account_id, online_name, token, now),
            )
        return token

    def user_id(self, account_id: str) -> int:
        """Número fijo de cada cuenta, el UserId del login (la fila de sessions)."""
        with self._lock:
            row = self._conn.execute("SELECT rowid FROM sessions WHERE account_id = ?", (account_id,)).fetchone()
        return int(row[0]) if row else 0

    def add_message(self, area_id: str, account_id: str, online_name: str, payload: bytes) -> int:
        now = int(time.time())
        with self._lock, self._conn:
            cur = self._conn.execute(
                "INSERT INTO blood_messages (area_id, account_id, online_name, payload, created_at) VALUES (?, ?, ?, ?, ?)",
                (area_id, account_id, online_name, payload, now),
            )
            return int(cur.lastrowid)

    def list_messages(self, area_id: str, limit: int = 32) -> list[dict]:
        with self._lock:
            if area_id:
                rows = self._conn.execute(
                    "SELECT id, area_id, account_id, online_name, good, bad, payload, created_at FROM blood_messages WHERE area_id = ? ORDER BY id DESC LIMIT ?",
                    (area_id, limit),
                ).fetchall()
            else:
                rows = self._conn.execute(
                    "SELECT id, area_id, account_id, online_name, good, bad, payload, created_at FROM blood_messages ORDER BY id DESC LIMIT ?",
                    (limit,),
                ).fetchall()
        return [
            {
                "id": r["id"],
                "area": r["area_id"],
                "author": r["online_name"],
                "good": r["good"],
                "bad": r["bad"],
                "payload_b64": base64.b64encode(r["payload"]).decode("ascii"),
                "ts": r["created_at"],
            }
            for r in rows
        ]

    def rate_message(self, msg_id: int, good: bool) -> bool:
        col = "good" if good else "bad"
        with self._lock, self._conn:
            cur = self._conn.execute(f"UPDATE blood_messages SET {col} = {col} + 1 WHERE id = ?", (msg_id,))
            return cur.rowcount > 0

    def delete_message(self, msg_id: int, account_id: str) -> bool:
        with self._lock, self._conn:
            cur = self._conn.execute("DELETE FROM blood_messages WHERE id = ? AND account_id = ?", (msg_id, account_id))
            return cur.rowcount > 0

    def add_bloodstain(self, area_id: str, account_id: str, payload: bytes) -> int:
        now = int(time.time())
        with self._lock, self._conn:
            cur = self._conn.execute(
                "INSERT INTO bloodstains (area_id, account_id, payload, created_at) VALUES (?, ?, ?, ?)",
                (area_id, account_id, payload, now),
            )
            return int(cur.lastrowid)

    def list_bloodstains(self, area_id: str, limit: int = 16) -> list[dict]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT id, area_id, account_id, payload, created_at FROM bloodstains WHERE (? = '' OR area_id = ?) ORDER BY id DESC LIMIT ?",
                (area_id, area_id, limit),
            ).fetchall()
        return [
            {"id": r["id"], "area": r["area_id"], "payload_b64": base64.b64encode(r["payload"]).decode("ascii"), "ts": r["created_at"]}
            for r in rows
        ]

    def push_ghost(self, area_id: str, account_id: str, payload: bytes) -> int:
        now = int(time.time())
        cutoff = now - 300
        with self._lock, self._conn:
            self._conn.execute("DELETE FROM ghosts WHERE created_at < ?", (cutoff,))
            cur = self._conn.execute(
                "INSERT INTO ghosts (area_id, account_id, payload, created_at) VALUES (?, ?, ?, ?)",
                (area_id, account_id, payload, now),
            )
            return int(cur.lastrowid)

    def pop_ghosts(self, area_id: str, exclude_account: str, limit: int = 8) -> list[dict]:
        with self._lock:
            rows = self._conn.execute(
                """SELECT id, area_id, account_id, payload, created_at FROM ghosts
                   WHERE (? = '' OR area_id = ?) AND account_id != ?
                   ORDER BY id DESC LIMIT ?""",
                (area_id, area_id, exclude_account, limit),
            ).fetchall()
        return [
            {"id": r["id"], "area": r["area_id"], "payload_b64": base64.b64encode(r["payload"]).decode("ascii"), "ts": r["created_at"]}
            for r in rows
        ]

    def put_chalice(self, glyph: str, account_id: str, online_name: str, privacy: int, payload: bytes) -> str:
        glyph = glyph.strip().lower()[:8]
        if not glyph:
            # Genera glifo determinista legible de 8 caracteres (alfabeto sin ambigüedades, estilo cáliz)
            alphabet = "abcdefghijkmnopqrstuvwxyz23456789"
            h = hash((account_id, payload, int(time.time() * 1000))) & 0xFFFFFFFFFFFFFFFF
            chars = []
            for _ in range(8):
                chars.append(alphabet[h % len(alphabet)])
                h //= len(alphabet)
            glyph = "".join(chars)
        now = int(time.time())
        with self._lock, self._conn:
            self._conn.execute(
                """INSERT INTO chalice_channels (glyph, account_id, online_name, privacy, payload, created_at)
                   VALUES (?, ?, ?, ?, ?, ?)
                   ON CONFLICT(glyph) DO UPDATE SET
                     privacy = excluded.privacy,
                     payload = excluded.payload""",
                (glyph, account_id, online_name, privacy, payload, now),
            )
        return glyph

    def get_chalice(self, glyph: str) -> dict | None:
        glyph = glyph.strip().lower()
        with self._lock:
            row = self._conn.execute(
                "SELECT glyph, account_id, online_name, privacy, payload, created_at FROM chalice_channels WHERE glyph = ?",
                (glyph,),
            ).fetchone()
        if not row:
            return None
        return {
            "glyph": row["glyph"],
            "author": row["online_name"],
            "privacy": row["privacy"],
            "payload_b64": base64.b64encode(row["payload"]).decode("ascii"),
            "ts": row["created_at"],
        }

    def stats(self) -> dict[str, int]:
        with self._lock:
            return {
                table: int(self._conn.execute(f"SELECT COUNT(*) FROM {table}").fetchone()[0])
                for table in ("wire_captures", "sessions", "blood_messages", "bloodstains", "ghosts", "chalice_channels")
            }


# Las 37 direcciones que BB 1.09 lee de ss.info, en su orden (tabla 0x805350dd0, `941f887a…5ae7`).
API_NAMES = (
    "Login",
    "ServerTimeGet",
    "SyncCharaId",
    "NoticeNormalGet",
    "NoticeEmergencyGet",
    "UserAgreementGet",
    "BloodMessCreate",
    "BloodMessGetList",
    "BloodMessEvaluate",
    "BloodMessGetEvaluate",
    "BloodMessRemove",
    "BloodMessSearchAdd",
    "ChannelUpload",
    "ChannelShare",
    "ChannelSearch",
    "ChannelWordSearch",
    "ChannelGetDetailsInfo",
    "ChannelGetInfo",
    "ChannelRandomJoin",
    "ChannelAddMaterial",
    "ChannelAddMaterialCompleteNotify",
    "MessengerShellUpload",
    "MultiPlayNetError",
    "UserPropertiesMoveCount",
    "UserPropertiesMoveCountCheck",
    "SummonDataCreate",
    "SummonDataGetList",
    "SummonDataRemove",
    "SummonDataSummon",
    "ChairMessGetList",
    "ChairMessRespawnPointNotice",
    "TombMessCreate",
    "TombMessGetList",
    "DeathVisionGet",
    "TombMessRemove",
    "WanderingGhostCreate",
    "WanderingGhostGet",
)


# Ruta que el juego añade a la dirección de cada <api_X> (BB 1.09, `941f887a…5ae7`).
API_PATHS = {
    "Login": "/basic_utils/login",
    "ServerTimeGet": "/basic_utils/get_datetime",
    "SyncCharaId": "/basic_utils/sync_chara_id",
    "NoticeNormalGet": "/basic_utils/get_normal_notice",
    "NoticeEmergencyGet": "/basic_utils/get_emergency_notice",
    "UserAgreementGet": "/basic_utils/get_user_agreement",
    "BloodMessCreate": "/blood_messenger/create",
    "BloodMessGetList": "/blood_messenger/message_area",
    "BloodMessEvaluate": "/blood_messenger/evaluate_message",
    "BloodMessGetEvaluate": "/blood_messenger/evaluation",
    "BloodMessRemove": "/blood_messenger/delete",
    "BloodMessSearchAdd": "/blood_messenger/exist_messages",
    "ChannelUpload": "/channel/upload",
    "ChannelShare": "/channel/share",
    "ChannelSearch": "/channel/search",
    "ChannelWordSearch": "/channel/word_search",
    "ChannelGetDetailsInfo": "/channel/get_details_info",
    "ChannelGetInfo": "/channel/get_info",
    "ChannelRandomJoin": "/channel/random_join",
    "ChannelAddMaterial": "/channel/add_material",
    "ChannelAddMaterialCompleteNotify": "/channel/notify_add_material_complete",
    "MessengerShellUpload": "/messenger_shell/upload",
    "MultiPlayNetError": "/penalty/notify_multi_play_error",
    "UserPropertiesMoveCount": "/penalty/notify_user_properties_move_count",
    "UserPropertiesMoveCountCheck": "/penalty/check_user_priority_move_count",
    "SummonDataCreate": "/summon_messenger/create",
    "SummonDataGetList": "/summon_messenger/get",
    "SummonDataRemove": "/summon_messenger/delete",
    "SummonDataSummon": "/summon_messenger/request",
    "ChairMessGetList": "/chair_messenger/get",
    "ChairMessRespawnPointNotice": "/chair_messenger/update",
    "TombMessCreate": "/tomb_messenger/create",
    "TombMessGetList": "/tomb_messenger/message_area",
    "DeathVisionGet": "/tomb_messenger/death_vision_get",
    "TombMessRemove": "/tomb_messenger/delete",
    "WanderingGhostCreate": "/wandering_ghost/create",
    "WanderingGhostGet": "/wandering_ghost/get",
}
PATH_TO_API = {r: n for n, r in API_PATHS.items()}

# Las listas que leen las respuestas de BB 1.09; vacías, valen para cualquier petición que no traiga datos.
EMPTY_LISTS = {
    "NoticeList": [], "BloodMessEvaluationList": [], "LostBloodMessIdList": [], "ChairMessList": [], "ChairMessCount": 0,
    "WanderingGhostList": [], "ChannelInfoList": [], "LostChannelIdList": [], "ChannelList": [], "TombMessList": [],
}

def status_xml(base_url: str, blocks: int = 16) -> bytes:
    """ss.info como lo lee BB 1.09 (0x801eb65e0): `<ss>0</ss>` (0 = servidor abierto) y `<gameurlN>` con una
    `<api_X>` por dirección, todo en base64. N es un número que elige el juego; se mandan los bloques 0 a 15."""
    base = base_url.rstrip("/")
    parts = ['<?xml version="1.0" encoding="UTF-8"?>\n<info>\n  <ss>0</ss>\n']
    for n in range(blocks):
        parts.append(f"  <gameurl{n}>")
        parts += [f"<api_{a}>{base}/bb</api_{a}>" for a in API_NAMES]  # el juego añade API_PATHS[a]
        parts.append(f"</gameurl{n}>\n")
    parts.append("</info>\n")
    return base64.b64encode("".join(parts).encode("utf-8"))  # el juego lo decodifica antes de leerlo


def make_handler(store: OnlineStore, public_base: str, quiet: bool = False):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args) -> None:
            if not quiet:
                super().log_message(fmt, *args)

        def _dispatch(self) -> None:
            length = int(self.headers.get("Content-Length", "0") or "0")
            body = self.rfile.read(length) if length > 0 else b""
            parsed = urlparse(self.path)
            account_id = self.headers.get("X-BB-Account-Id", "0000000000000001")
            online_name = self.headers.get("X-BB-Online-Name", "Cazador")
            orig_url = self.headers.get("X-BB-Original-URL", self.path)
            hdr_dict = {k: v for k, v in self.headers.items()}

            store.record_wire(self.command, parsed.path, orig_url, account_id, online_name, hdr_dict, body)
            base_url = public_base or f"http://{self.headers.get('Host', '127.0.0.1:18080')}"

            seg = parsed.path.rsplit("/", 1)[-1]
            for route, name in PATH_TO_API.items():
                if parsed.path.endswith(route):
                    seg = "api_" + name
                    break

            # 1. Diagnóstico del servidor
            if parsed.path == "/_stats":
                self._send_json(200, store.stats())
                return

            # 2. ss.info
            if "api_" not in seg and (seg.endswith(".xml") or seg == "ss.info" or parsed.path in ("/", "/info", "/status.xml")):
                raw = status_xml(base_url)
                self._send_bytes(200, "text/xml; charset=utf-8", raw)
                return

            # 3. Formato de BB 1.09 (0x801e7f240): JSON con ResKind (0 = bien) y, por petición, sus campos; si falta uno, el
            #    juego da la respuesta por mala y la repite. Las claves que sobran no molestan.
            try:
                req = json.loads(body.decode("utf-8")) if body else {}
            except (UnicodeDecodeError, ValueError):
                req = {}
            if seg == "api_Login":  # lo lee 0x801e7c1d0
                account_id = str(req.get("PlatformAccountId", account_id))
                tok = store.login(account_id, online_name)
                self._send_json(200, {"UserId": store.user_id(account_id), "UserStatus": 0,
                                      "LanguageId": req.get("LanguageId", 1), "SessionId": tok, "ServerVersion": 0})
                return
            if seg == "api_SyncCharaId":
                wanted = max(1, int(req.get("CharaIdNum", 1)))
                self._send_json(200, {"PublishCharacterIdList": [{"PublishCharaId": n + 1} for n in range(wanted)]})
                return
            # Mensajes, manchas, fantasmas y cálices (paso 2): por ahora, todas las listas vacías.
            self._send_json(200, EMPTY_LISTS)

        def do_GET(self) -> None:
            self._dispatch()

        def do_POST(self) -> None:
            self._dispatch()

        def do_HEAD(self) -> None:
            raw = status_xml(public_base or "http://127.0.0.1:18080")
            self.send_response(200)
            self.send_header("Content-Type", "text/xml; charset=utf-8")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()

        def _send_bytes(self, code: int, content_type: str, data: bytes) -> None:
            self.send_response(code)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def _send_json(self, code: int, obj: dict) -> None:
            obj = {"ResKind": 0, **obj}  # el juego toma ResKind como resultado de la petición (0x801e7f240); 0 = bien
            data = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self._send_bytes(code, "application/json; charset=utf-8", data)

    return Handler


def main() -> None:
    ap = argparse.ArgumentParser(description="Servidor HTTP + SQLite local de prueba para Bloodborne (#66)")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=18080)
    ap.add_argument("--db", default=":memory:", help="ruta del archivo SQLite (por defecto :memory:)")
    ap.add_argument("--public-url", default="", help="URL pública para las direcciones de ss.info (por defecto http://HOST:PORT)")
    args = ap.parse_args()

    store = OnlineStore(args.db)
    pub = args.public_url or f"http://{args.host}:{args.port}"
    srv = ThreadingHTTPServer((args.host, args.port), make_handler(store, pub))
    print(f"bb-online escuchando en http://{args.host}:{args.port} (SQLite: {args.db})", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
        store.close()


if __name__ == "__main__":
    main()
