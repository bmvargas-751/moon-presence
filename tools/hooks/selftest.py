"""Prueba del candado de Claude Code. Uso: python3 -I tools/hooks/selftest.py"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guard  # noqa: E402

STOP = ["rm -rf ~/bb-work/host/user", "cd /x && rm -rf /home/u/bb-work/host/user/savedata", "H=~/bb-work/host; cp -r $H/user-dream/. $H/user/", "mv $work/user /tmp/x",
        "echo x > ~/bb-work/host/user/savedata/a", "cp -r ~/bb-work/host/user-test ~/bb-work/host/user", 'rm -rf "$H"/user', "host/play.sh", "cd repo; host/run.sh --seconds 9",
        "(nohup host/play.sh &)", "cat > a <<E && rm -rf ~/bb-work/host/user\nx\nE", "gh pr merge 20 --squash", "git commit --no-verify -m x", "git -c core.hooksPath=/dev/null push", "git config core.hooksPath /dev/null", "gh api -X PUT repos/a/b/pulls/3/merge"]
PASS = ["rm -rf ~/bb-work/host/user-test", "cp -r ~/bb-work/host/user ~/bb-work/host/user-test", "ls -la ~/bb-work/host/user", "du -sh ~/bb-work/host/user/savedata",
        "BB_USER=~/bb-work/host/user-test host/run.sh --seconds 9", "host/run.sh --selftest", "host/test/live.sh new 900", "cat host/play.sh", "git push -u origin 19-x",
        "gh pr create --fill", "rm -rf ~/bb-work/host/user-new", "ls /usr/local/user", "git add host/run.sh", "cat > README.md <<'E'\nhost/play.sh   # jugar\nrm ~/bb-work/host/user\nE", "gh issue create --body 'Para jugar: host/play.sh'", "cmp ~/bb-work/host/user/a b 2>&1"]
bad = [c for c in STOP if not guard.why("Bash", {"command": c})] + [c for c in PASS if guard.why("Bash", {"command": c})]
bad += [p for p in ["/home/u/bb-work/host/user/savedata/x"] if not guard.why("Write", {"file_path": p})] + [p for p in ["/home/u/bb-work/host/user-test/x"] if guard.why("Write", {"file_path": p})]
print("\n".join("MAL: " + c for c in bad) or "todo bien")
sys.exit(bool(bad))
