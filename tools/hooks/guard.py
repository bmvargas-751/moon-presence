#!/usr/bin/env python3
"""Candado de Claude Code (PreToolUse): la partida del usuario no se toca, y el agente no fusiona ni se salta los candados de git.

Es un cinturón contra despistes, no una muralla: mira el texto de la orden. La red de verdad es la copia que hace host/play.sh.
"""
import json
import re
import sys

REAL = re.compile(r"(?:bb-work/host|\$\{?\w+\}?[\"']?)/user(?![\w-])")
READ = re.compile(r"^\s*(?:\w+=\S*\s+)*(?:ls|du|stat|wc|cat|head|tail|cmp|diff|sha256sum|md5sum|echo|printf|grep)\b")
GAME = re.compile(r"""^\s*\(?(?:\w+=\S*\s+|(?:nohup|bash|sh|exec|then|do|time)\s+|timeout\s+\S+\s+)*["']?[^\s"']*host/(play|run)\.sh\b""")
HEREDOC = re.compile(r"""(<<-?\s*(['"]?)(\w+)\2[^\n]*)\n.*?^\3$""", re.S | re.M)  # texto que se escribe, no órdenes


def why(tool, data):
    if tool in ("Write", "Edit", "NotebookEdit"):
        if REAL.search(data.get("file_path", data.get("notebook_path", ""))):
            return "esa es la partida del usuario; usa ~/bb-work/host/user-test"
        return None
    command = HEREDOC.sub(r"\1", data.get("command", ""))
    for part in re.split(r"\n|;|&&|\|\|", command):
        if re.search(r"\bgh\s+pr\s+merge\b|/pulls/\d+/merge\b", part):
            return "el usuario fusiona los pull requests; el agente nunca"
        if re.search(r"\bgit\b.*\s--no-verify\b|\bgit\b.*core\.hooksPath(?:\s+|=)(?!tools/hooks)\S", part):
            return "no se saltan los candados de git"
        if REAL.search(part):
            copy = re.match(r"""^\s*cp\s+(?:-\w+\s+)*(\S+)\s+(\S+)\s*$""", part)
            if (READ.match(part) and not re.search(r">\s*[^&\s]", part)) or (copy and not REAL.search(copy[2])):
                continue
            return "esa orden toca la partida del usuario; usa ~/bb-work/host/user-test (host/test/live.sh)"
        game = GAME.search(part)
        if game and (game[1] == "play" or "BB_USER=" not in command and "--selftest" not in part):
            return "eso abre el juego con la partida del usuario; usa host/test/live.sh o pon BB_USER=~/bb-work/host/user-test"
    return None


def main():
    try:
        event = json.load(sys.stdin)
    except ValueError:
        return 0
    reason = why(event.get("tool_name", ""), event.get("tool_input") or {})
    if reason:
        print("candado:", reason, file=sys.stderr)
    return 2 if reason else 0


if __name__ == "__main__":
    sys.exit(main())
