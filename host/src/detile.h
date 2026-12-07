// Texturas en el orden de memoria de PS4 -> lineales, una sola vez, al crearlas.
#pragma once
#include "common.h"
#include <d3d11.h>
#include <vector>
// false si el modo no se conoce o el tamaño total no cuadra.
bool detile(const D3D11_TEXTURE2D_DESC& d, u32 mode, u32 total, const u8* src, std::vector<u8>& out, std::vector<D3D11_SUBRESOURCE_DATA>& subs);
