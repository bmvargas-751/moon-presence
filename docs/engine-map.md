# Mapa del backend gráfico: DS3 PC ↔ Bloodborne

Generado con `tools/rosetta/cg2map.py`. No editar a mano: los métodos leídos a mano van en `tools/rosetta/cg2_methods.tsv`.

La capa es `CoreGraphics2` (`DLCG2`): GX la llama con llamadas directas y cada plataforma trae su implementación (D3D11 en PC, Gnm en PS4).

| Binario | sha256 |
|---|---|
| DS3 PC | `ef5e07c55222f14ffddecf2c724a0c2a95cef0d4da0e075b0de0bb108b69498c` |
| BB (ELF de trabajo, `ps4flat.py`) | `16b28d0f233be7e17ee54ecb2033c57622c11ca2dd33039157a1091ac0b7dd5e` |

Direcciones: DS3 PC como RVA; BB como vaddr del ELF. «Llamadores»: funciones que llaman directamente al método. «Evidencia»: de dónde sale el par.

## Validación

- Tabla de órdenes: `36` entradas en los dos lados, en el mismo orden.
- Métodos: `93`; con pareja en BB: `89`.
- Usos en funciones de arriba emparejadas sin estas semillas: `10` de `13` coinciden (control barajado: `3.6%`).

## Texturas

| Clase y método | DS3 PC | BB | Llamadores PC / BB | Evidencia |
|---|---|---|---|---|
| `CGDeviceContext` CopyResource | `0x1920260` | `0x2168660` | 17 / 13 | orden |
| `CGDeviceContext` CopySubresourceRegion | `0x1920280` | `0x2168880` | 8 / 12 | orden |
| `CGDeviceContext` UpdateSubresource | `0x1920300` | `0x2168a20` | 106 / 75 | orden |
| `CGDeviceContext` VSSetShaderResources | `0x19205e0` | `0x2168d00` | 10 / 6 | tabla de órdenes, código 5 |
| `CGDeviceContext` PSSetShaderResources | `0x1920da0` | `0x21692e0` | 114 / 89 | tabla de órdenes, código 21 |
| `CGDeviceContext` CSSetShaderResources | `0x1921160` | `0x2169460` | 8 / 7 | tabla de órdenes, código 25 |
| `CGDevice` CreateTexture1D | `0x1925600` | — | 1 / — | no está en BB (sin usar) |
| `CGDevice` CreateTexture2D | `0x19256d0` | `0x2165f90` | 17 / 19 | orden y nombre en PC |
| `CGDevice` CreateTexture3D | `0x1925830` | `0x2166300` | 6 / 6 | orden y nombre en PC |
| `CGDevice` CreateShaderResourceView | `0x1925b10` | `0x21669a0` | 38 / 30 | orden y nombre en PC |
| `CGDevice` CreateUnorderedAccessView | `0x1925bf0` | `0x2166b60` | 14 / 11 | orden y nombre en PC |

## Búferes

| Clase y método | DS3 PC | BB | Llamadores PC / BB | Evidencia |
|---|---|---|---|---|
| `CGDeviceContext` IASetIndexBuffer | `0x1920460` | `0x2168cb0` | 15 / 6 | tabla de órdenes, código 2 |
| `CGDeviceContext` IASetVertexBuffers | `0x19204c0` | `0x2168cc0` | 38 / 26 | tabla de órdenes, código 3 |
| `CGDeviceContext` VSSetConstantBuffers | `0x1920660` | `0x2168d90` | 38 / 10 | tabla de órdenes, código 6 |
| `CGDeviceContext` HSSetConstantBuffers | `0x1920820` | `0x2168ec0` | 4 / 3 | tabla de órdenes, código 10 |
| `CGDeviceContext` DSSetConstantBuffers | `0x19209d0` | `0x2168ff0` | 10 / 10 | tabla de órdenes, código 14 |
| `CGDeviceContext` GSSetConstantBuffers | `0x1920b80` | `0x2169120` | 8 / 3 | tabla de órdenes, código 18 |
| `CGDeviceContext` PSSetConstantBuffers | `0x1920e20` | `0x2169370` | 66 / 62 | tabla de órdenes, código 22 |
| `CGDeviceContext` CSSetConstantBuffers | `0x19211e0` | `0x21694f0` | 9 / 6 | tabla de órdenes, código 26 |
| `CGDeviceContext` Map | `0x1921860` | `0x2169c30` | 7 / 6 | orden: en BB espera a la GPU (scePthreadYield) |
| `CGDeviceContext` Unmap | `0x1921940` | `0x2169eb0` | 7 / 5 | orden |
| `CGDevice` CreateBuffer | `0x19254f0` | `0x2165c10` | 57 / 47 | orden y nombre en PC |

## Shaders

| Clase y método | DS3 PC | BB | Llamadores PC / BB | Evidencia |
|---|---|---|---|---|
| `CGDeviceContext` IASetInputLayout | `0x19203f0` | `0x2168c90` | 53 / 42 | tabla de órdenes, código 0 |
| `CGDeviceContext` VSSetShader | `0x19206e0` | `0x2168e00` | 90 / 53 | tabla de órdenes, código 7 |
| `CGDeviceContext` HSSetShader | `0x19208a0` | `0x2168f30` | 44 / 28 | tabla de órdenes, código 11 |
| `CGDeviceContext` DSSetShader | `0x1920a50` | `0x2169060` | 45 / 29 | tabla de órdenes, código 15 |
| `CGDeviceContext` GSSetShader | `0x1920c00` | `0x2169190` | 57 / 29 | tabla de órdenes, código 19 |
| `CGDeviceContext` PSSetShader | `0x1920ea0` | `0x21693e0` | 111 / 71 | tabla de órdenes, código 23 |
| `CGDeviceContext` CSSetShader | `0x19212f0` | `0x21695b0` | 12 / 11 | tabla de órdenes, código 27 |
| `CGDevice` CreateInputLayout (código y tamaño) | `0x19250a0` | `0x2165650` | 18 / 5 | lectura: 5 argumentos comprobados en los dos lados |
| `CGDevice` CreateInputLayout (código) | `0x1925210` | `0x21657a0` | 16 / 3 | lectura: 4 argumentos comprobados en los dos lados |
| `CGDevice` CreateVertexShader | `0x1925cc0` | `0x2166d00` | 3 / 3 | orden y nombre en PC |
| `CGDevice` CreateHullShader | `0x1925d30` | `0x2166e10` | 1 / 1 | orden y nombre en PC |
| `CGDevice` CreateDomainShader | `0x1925da0` | `0x2166f20` | 1 / 1 | orden y nombre en PC |
| `CGDevice` CreateGeometryShader | `0x1925e10` | `0x2167030` | 1 / 1 | orden y nombre en PC |
| `CGDevice` CreatePixelShader | `0x1926030` | `0x21672d0` | 3 / 3 | orden y nombre en PC |
| `CGDevice` CreateComputeShader | `0x19260a0` | `0x21673e0` | 1 / 1 | orden y nombre en PC |

## Estados

| Clase y método | DS3 PC | BB | Llamadores PC / BB | Evidencia |
|---|---|---|---|---|
| `CGDeviceContext` IASetPrimitiveTopology | `0x1920420` | `0x2168ca0` | 39 / 25 | tabla de órdenes, código 1 |
| `CGDeviceContext` VSSetSamplers | `0x1920560` | `0x2168ce0` | 5 / 3 | tabla de órdenes, código 4 |
| `CGDeviceContext` RSSetState | `0x1920ca0` | `0x2169290` | 98 / 38 | orden: hueco 4x4 entre órdenes de la tabla |
| `CGDeviceContext` PSSetSamplers | `0x1920d20` | `0x21692c0` | 45 / 28 | tabla de órdenes, código 20 |
| `CGDeviceContext` OMSetBlendState | `0x1920ed0` | `0x21693f0` | 11 / 37 | orden |
| `CGDeviceContext` OMSetDepthStencilState | `0x1920f00` | `0x2169400` | 73 / 29 | orden |
| `CGDeviceContext` CSSetSamplers | `0x19210e0` | `0x2169440` | 4 / 4 | tabla de órdenes, código 24 |
| `CGDevice` CreateBlendState | `0x1925360` | `0x21658e0` | 9 / 2 | orden y nombre en PC |
| `CGDevice` CreateDepthStencilState | `0x19253b0` | `0x21659a0` | 13 / 3 | orden y nombre en PC |
| `CGDevice` CreateRasterizerState | `0x1925400` | `0x2165a80` | 10 / 4 | orden y nombre en PC |
| `CGDevice` CreateSamplerState | `0x1925450` | `0x2165b40` | 5 / 2 | orden y nombre en PC |

## Render targets

| Clase y método | DS3 PC | BB | Llamadores PC / BB | Evidencia |
|---|---|---|---|---|
| `CGDeviceContext` ClearDepthStencilView | `0x19201a0` | `0x21685f0` | 10 / 3 | lectura: vista, máscara, profundidad y stencil en los dos lados |
| `CGDeviceContext` ClearRenderTargetView | `0x1920200` | `0x2168630` | 23 / 16 | lectura: una vista y el color |
| `CGDeviceContext` RSSetViewports | `0x1920cd0` | `0x21692a0` | 25 / 14 | orden: hueco 4x4 entre órdenes de la tabla |
| `CGDeviceContext` RSSetScissorRects | `0x1920cf0` | `0x21692b0` | 12 / 4 | orden: hueco 4x4 entre órdenes de la tabla |
| `CGDeviceContext` OMSetRenderTargets | `0x1920f40` | `0x2169420` | 11 / 25 | orden |
| `CGDeviceContext` OMSetRenderTargetsAndUnorderedAccessViews | `0x1920fc0` | `0x2169430` | 1 / 0 | orden |
| `CGDevice` CreateDepthStencilView | `0x1925950` | `0x2166610` | 2 / 2 | orden y nombre en PC |
| `CGDevice` CreateRenderTargetView | `0x1925a30` | `0x21667a0` | 7 / 7 | orden y nombre en PC |

## Draws y dispatch

| Clase y método | DS3 PC | BB | Llamadores PC / BB | Evidencia |
|---|---|---|---|---|
| `CGDeviceContext` Dispatch | `0x1921320` | `0x21695c0` | 3 / 1 | tabla de órdenes, código 28 |
| `CGDeviceContext` DispatchIndirect | `0x1921350` | `0x2169640` | 1 / 0 | orden: hueco 1x1 entre órdenes de la tabla |
| `CGDeviceContext` Draw | `0x1921370` | `0x21696c0` | 11 / 31 | tabla de órdenes, código 29 |
| `CGDeviceContext` DrawIndexed | `0x1921390` | `0x2169780` | 11 / 10 | tabla de órdenes, código 30 |
| `CGDeviceContext` DrawInstanced | `0x19213b0` | `0x2169840` | 3 / 1 | tabla de órdenes, código 31 |
| `CGDeviceContext` DrawIndexedInstanced | `0x19213f0` | `0x2169900` | 2 / 3 | tabla de órdenes, código 32 |
| `CGDeviceContext` DrawInstancedIndirect | `0x1921430` | `0x21699d0` | 2 / 2 | tabla de órdenes, código 33 |
| `CGDeviceContext` DrawIndexedInstancedIndirect | `0x1921450` | `0x2169ab0` | 1 / 1 | tabla de órdenes, código 34 |
| `CGDeviceContext` DrawAuto | `0x1921550` | `0x2169ba0` | 1 / 1 | tabla de órdenes, código 35 |

## Presentación y dispositivo

| Clase y método | DS3 PC | BB | Llamadores PC / BB | Evidencia |
|---|---|---|---|---|
| `CGSwapChain` GetDesc | `0x21391e0` | `0x26d5d50` | 2 / 2 | lectura: copia la descripción |
| `CGSwapChain` SetGammaCurve | `0x2139210` | `0x26d5d90` | 1 / 2 | lectura: los dos guardan la curva de 0x300c bytes |
| `CGSwapChain` SetFullscreenState | `0x2139230` | `0x26d5db0` | 2 / 0 | orden: en BB no hace nada |
| `CGSwapChain` GetFullscreenState | `0x2139240` | `0x26d5dc0` | 3 / 0 | lectura: en BB devuelve falso y nulo |
| `CGSwapChain` Present | `0x2139260` | `0x26d5dd0` | 1 / 1 | lectura: en BB acaba en sceGnmSubmitAndFlipCommandBuffers; la llama GXSwapChainCtrl.cpp |

## Otros

| Clase y método | DS3 PC | BB | Llamadores PC / BB | Evidencia |
|---|---|---|---|---|
| `CGDeviceContext` ClearState | `0x1920180` | `0x2168530` | 2 / 6 | lectura: en BB restaura todos los subobjetos del contexto |
| `CGDeviceContext` ClearUnorderedAccessViewUint | `0x1920220` | — | 3 / — | no está en BB (CoreGraphics2 1.7.18) |
| `CGDeviceContext` ClearUnorderedAccessViewFloat | `0x1920240` | — | 1 / — | no está en BB (CoreGraphics2 1.7.18) |
| `CGDeviceContext` ResolveSubresource | `0x1920350` | `0x2168b60` | 3 / 3 | orden |
| `CGDeviceContext` CopyStructureCount | `0x19203c0` | `0x2168be0` | 0 / 3 | lectura: búfer, desplazamiento y vista UAV; en PC, ranura 0x188 del contexto |
| `CGDeviceContext` HSSetSamplers | `0x1920720` | `0x2168e10` | 2 / 1 | tabla de órdenes, código 8 |
| `CGDeviceContext` HSSetShaderResources | `0x19207a0` | `0x2168e30` | 2 / 1 | tabla de órdenes, código 9 |
| `CGDeviceContext` DSSetSamplers | `0x19208d0` | `0x2168f40` | 4 / 2 | tabla de órdenes, código 12 |
| `CGDeviceContext` DSSetShaderResources | `0x1920950` | `0x2168f60` | 6 / 3 | tabla de órdenes, código 13 |
| `CGDeviceContext` GSSetSamplers | `0x1920a80` | `0x2169070` | 2 / 1 | tabla de órdenes, código 16 |
| `CGDeviceContext` GSSetShaderResources | `0x1920b00` | `0x2169090` | 2 / 1 | tabla de órdenes, código 17 |
| `CGDeviceContext` SOSetTargets | `0x1920c30` | `0x21691a0` | 2 / 1 | orden: hueco 4x4 entre órdenes de la tabla |
| `CGDeviceContext` OMSetEqaaState | `0x1920f30` | `0x2169410` | 9 / 0 | orden: vacía en los dos lados |
| `CGDeviceContext` CSSetUnorderedAccessViews | `0x1921260` | `0x2169560` | 8 / 6 | orden: hueco 1x1 entre órdenes de la tabla |
| `CGDeviceContext` Begin | `0x1921960` | `0x2169ec0` | 2 / 3 | lectura: en BB separa consulta y predicado por tipo |
| `CGDeviceContext` End | `0x19219d0` | `0x216a070` | 3 / 6 | orden |
| `CGDeviceContext` GetData | `0x1921a10` | `0x216a2f0` | 3 / 3 | orden |
| `CGDeviceContext` SetPredication | `0x1921a70` | `0x216a770` | 0 / 0 | orden |
| `CGDeviceContext` GetType | `0x1921ac0` | `0x216a7c0` | 12 / 9 | lectura: devuelve el tipo de contexto |
| `CGDevice` CreateEqaaState | `0x19254a0` | — | 0 / — | no está en BB (CoreGraphics2 1.7.18) |
| `CGDevice` CreateGeometryShaderWithStreamOutput | `0x1925e80` | `0x2167140` | 1 / 1 | orden |
| `CGDevice` CreateQuery | `0x1926110` | `0x21674f0` | 2 / 1 | lectura: el mismo switch de 16 tipos |
| `CGDevice` CreatePredicate | `0x1926170` | `0x21675d0` | 1 / 2 | lectura: dos tipos |
