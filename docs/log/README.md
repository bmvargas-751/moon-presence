# Diario por issue

Un archivo por issue, `N.md` (`fase-N.md` para las puertas de fase), con sus entradas por fecha:

```md
# #N: título del issue

### AAAA-MM-DD — qué se probó

Cifras, tabla si hace falta y el hash del binario si sale una dirección.
```

Así cada rama toca solo su archivo y los pull requests no chocan. Lo anterior al 2026-12-12 está en `../LOG.md`, igual que los binarios y sus hashes. Buscar: `grep -rn TEXTO docs/log docs/LOG.md`.
