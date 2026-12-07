"""Contenedor de los shaders de BB (*.vpo, *.ppo…): registros, ranuras, enlaces y nombres."""
import struct

import gcn

TEX = {2: "Texture2D", 3: "Texture3D", 4: "TextureCube", 6: "Texture2DArray", 8: "Texture2DMS"}


class Shader:
    """Todos los campos salen de las cabeceras; nada se adivina."""

    def __init__(self, data):
        self.data = data
        self.programs = list(gcn.programs(data))
        self.stage, self.words, self.slots = self.programs[0]
        u32 = lambda at: struct.unpack_from("<I", data, at)[0]
        foot = data.find(b"OrbShdr")
        last = data.rfind(b"OrbShdr")
        self.key = data[last + 12:last + 24].hex()  # hash0, hash1, crc: única en los 4.376
        n = u32(0x34) >> 24
        self.regs = struct.unpack_from("<12I", data, 0x44)
        self.inputs, self.exports, self.ps_inputs = [], [], []
        # PA_CL_VS_OUT_CNTL: exportación de posición que lleva las distancias de recorte y cuántas hay
        clip = lambda c: (13 + (c >> 21 & 1), (c & 0xFF).bit_length()) if c & 0xFF else None
        self.clip = clip(u32(0x54)) if self.stage in ("VS", "DS") else None
        if self.stage in ("VS", "ES", "LS", "DS"):
            # tras los registros de la etapa: número de entradas y de salidas, ranuras y las dos tablas
            at = {"VS": 0x58, "DS": 0x58}.get(self.stage, 0x50)
            ni, no = (data[at], data[at + 1]) if at == 0x58 else (data[0x4C], 0)
            at += 4 + 4 * n
            self.inputs = [struct.unpack_from("<BBBB", data, at + 4 * i) for i in range(ni)]  # semántica, vgpr, tamaño
            at += 4 * ni
            if no:
                self.exports = [struct.unpack_from("<H", data, at + 2 * i)[0] for i in range(no)]
        elif self.stage == "PS":
            ni = data[0x6C]
            self.ps_inputs = [struct.unpack_from("<H", data, 0x70 + 4 * n + 2 * i)[0] for i in range(ni)]
        elif self.stage == "GS":  # detrás de las ranuras, la cabecera del programa que copia los vértices emitidos
            self.max_out, at = u32(0x68), 0x6C + 4 * n
            copy = self.copy = Shader.__new__(Shader)
            copy.stage, (_, copy.words, copy.slots) = "COPY", self.programs[1]
            copy.max_out, copy.regs, copy.inputs, copy.ps_inputs, copy.embedded = self.max_out, self.regs, [], [], ()
            copy.textures, copy.uavs, copy.cbuffers = {}, {}, {}
            copy.clip = clip(u32(at + 0x20))
            no, at2 = data[at + 0x25], at + 0x28 + 4 * (u32(at) >> 24)
            copy.exports = [struct.unpack_from("<H", data, at2 + 2 * i)[0] for i in range(no)]
        self.reflection(0x24 + u32(0x10))
        if self.stage == "HS":
            param, top, _, cin, cout, consts, stride = struct.unpack_from("<If5I", data, 0x4C)
            regs = [a[3] for a in self.attrs_in if a[1] == 36]
            self.hull = dict(param=param, max=top, cps_in=cin, cps_out=cout, consts=consts, cp_stride=stride, inputs=max(regs) + 1)
        elif self.stage == "DS":  # la coordenada de un cuadrado es float2; los de tira leen dos puntos
            self.quad = any(a[1] == 42 and a[0] == 1 for a in self.attrs_in)
            self.cps = 3 if not self.quad else 2 if any("uv_radius" in a[4] for a in self.attrs_in) else 1
        dqw = u32(0x38) & 0xFFFF
        self.embedded = struct.unpack_from(f"<{dqw * 4}I", data, foot + 0x1C) if dqw else ()

    def text(self, at):
        at += struct.unpack_from("<I", self.data, at)[0]
        return self.data[at:self.data.index(b"\0", at)].decode("latin1")

    def reflection(self, at):
        d = self.data
        nb, nc, ne, ns, ni, no = struct.unpack_from("<4I2B", d, at)
        at += 0x1C
        self.textures, self.uavs, self.cbuffers = {}, {}, {}
        for _ in range(nb):
            slot, stride = struct.unpack_from("<2I", d, at)
            kind = d[at + 8]
            entry = (kind, stride, self.text(at + 20))
            (self.cbuffers if kind == 22 else self.uavs if 12 <= kind < 22 else self.textures)[slot] = entry
            at += 24
        at += 36 * ne + 16 * ns
        self.attrs_in, self.attrs_out = [], []
        for i in range(ni + no):
            kind, sem, index, res = struct.unpack_from("<4B", d, at)
            (self.attrs_in if i < ni else self.attrs_out).append((kind, sem, index, res, self.text(at + 8), self.text(at + 12)))
            at += 16
