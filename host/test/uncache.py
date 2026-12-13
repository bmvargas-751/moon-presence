"""Suelta de la caché de WSL los archivos de ~/bb-work: Windows ve esa caché como memoria ocupada."""
import os, sys
n = 0
for root in sys.argv[1:] or [os.path.expanduser("~/bb-work")]:
    for d, _, files in os.walk(root):
        for f in files:
            p = os.path.join(d, f)
            if os.path.islink(p): continue
            try: fd = os.open(p, os.O_RDONLY)
            except OSError: continue
            try: os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED); n += 1
            finally: os.close(fd)
print(n, "archivos")
