#!/usr/bin/env python3
"""Pruebas unitarias en memoria de tools/online/mock_server.py (#66), sin abrir puertos de red."""

from __future__ import annotations

import base64
import os
import sys
import xml.etree.ElementTree as ET

sys.path.insert(0, os.path.dirname(__file__))
import mock_server as ms


def main() -> None:
    # 1. XML de estado (<gameurl0>)
    raw_xml = ms.status_xml("http://127.0.0.1:18080")
    root = ET.fromstring(raw_xml.decode("utf-8"))
    assert root.findtext("status") == "0"
    assert root.findtext("gameurl0") == "http://127.0.0.1:18080/bb"

    # 2. Almacén SQLite: login, mensajes, valoraciones, manchas, fantasmas y glifos de cálices
    store = ms.OnlineStore(":memory:")
    wid = store.record_wire(
        "POST",
        "/bb/api_Login",
        "https://bb.fromsoftware.invalid/api_Login",
        "1000000000000042",
        "CazadorUno",
        {"User-Agent": "BB/1.09"},
        b"\x01\x02\x03\x04",
    )
    assert wid == 1

    tok = store.login("1000000000000042", "CazadorUno")
    assert tok.startswith("sess_1000000000000042_")

    mid = store.add_message("m24_01_00_00", "1000000000000042", "CazadorUno", b"cuidado_con_la_sangre")
    assert store.rate_message(mid, good=True)
    msgs = store.list_messages("m24_01_00_00")
    assert len(msgs) == 1 and msgs[0]["good"] == 1
    assert base64.b64decode(msgs[0]["payload_b64"]) == b"cuidado_con_la_sangre"

    bid = store.add_bloodstain("m24_01_00_00", "1000000000000042", b"replay_frames_xyz")
    stains = store.list_bloodstains("m24_01_00_00")
    assert len(stains) == 1 and stains[0]["id"] == bid

    store.push_ghost("m24_01_00_00", "1000000000000042", b"ghost_pose_stream")
    # El propio jugador no recibe su propio fantasma; otro jugador en la misma zona sí
    assert store.pop_ghosts("m24_01_00_00", "1000000000000042") == []
    other_ghosts = store.pop_ghosts("m24_01_00_00", "1000000000000099")
    assert len(other_ghosts) == 1

    glyph = store.put_chalice("pwmf22gu", "1000000000000042", "CazadorUno", 1, b"chalice_dungeon_seed_blob")
    assert glyph == "pwmf22gu"
    ch = store.get_chalice("PWMF22GU")
    assert ch is not None and ch["author"] == "CazadorUno"
    assert base64.b64decode(ch["payload_b64"]) == b"chalice_dungeon_seed_blob"

    auto_glyph = store.put_chalice("", "1000000000000042", "CazadorUno", 1, b"auto_seed")
    assert len(auto_glyph) == 8 and store.get_chalice(auto_glyph) is not None

    assert store.delete_message(mid, "1000000000000099") is False
    assert store.delete_message(mid, "1000000000000042") is True
    assert store.list_messages("m24_01_00_00") == []

    stats = store.stats()
    assert stats["wire_captures"] == 1 and stats["sessions"] == 1 and stats["chalice_channels"] == 2
    store.close()
    print("todo bien")


if __name__ == "__main__":
    main()
