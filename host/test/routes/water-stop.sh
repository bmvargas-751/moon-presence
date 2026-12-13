# #54: el parpadeo al pararse en el agua de la alcantarilla de Yharnam central, siempre con la misma vista. Copia de la
# partida en la zona (zone2), salto al sitio de las marcas del usuario (012957…013002), quieto y sin tocar nada; luego,
# fotograma a fotograma (burst), y flicker.py cuenta lo que va y vuelve. TAG nombra la tanda: OUT/water-stop/burst-TAG,
# fuera de la carpeta del recorrido, que se borra en cada pasada.
# Uso: TAG=bias0 host/test/route.sh water-stop --water-bias 0
play zone2 --cheats nodead,hide "$@"
warp -234.3 -59.5 -31.3 "${YAW:-135}"
go "- - 4000"; shot "${TAG:-stop}-vista"
rm -rf "$BB_OUT/burst"
go "- burst ${MS:-3000}"
keep=$BB_OUT/water-stop/burst-${TAG:-stop}; mkdir -p "$BB_OUT/water-stop"; rm -rf "$keep"; cp -r "$BB_OUT/burst" "$keep"
python3 -I "$here/flicker.py" "$keep" | tail -4
