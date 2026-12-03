<p align="center"><img src="assets/banner_racing_club.png" alt="Racing Club+" width="100%"></p>

<p align="center"><a href="https://www.patreon.com/ilesraider/posts/racing-club-175397772"><b>❤️ Patreon: el apoyo se destina al mantenimiento del servidor online. Descarga allí el instalador / Patreon support goes to the upkeep of the online server. Download the installer there</b></a></p>

# Racing Club+ — GTI Club+ Rally Côte d'Azur nativo para PC

Versión nativa para Windows de *GTI Club+ Rally Côte d'Azur* (PS3, NPEB00060), hecha por **recompilación estática**: el código del juego se traduce a C++ y se compila para PC, sin emulador. Los gráficos, el sonido, el mando y el online son de este proyecto.

**No incluye ningún archivo del juego.** El instalador fabrica la versión de PC en tu ordenador a partir de **tu propia copia** (los `.pkg` de PSN, europea NPEB00060 con la actualización 1.02).

## Descarga

En [**Releases**](../../releases/latest):

- **Primera instalación → `RacingClubPlus-Installer-vX.zip`**. Descomprímelo entero (clic derecho > Extraer todo) y abre `Instalar Racing Club+.exe`. Lleva todo dentro: **no hace falta Python, emulador ni firmware**.
- **Ya lo tienes instalado →** abre el instalador y pulsa «Descargar e instalar». `RacingClubPlus-Update-vX.zip` es solo ese paquete de actualización y **no sirve para instalar desde cero**.

Guía completa: [LEEME_INSTALADOR.md](LEEME_INSTALADOR.md).

## Características

- **Hasta 4K** (resolución interna 1280×720, 2560×1440 o 3840×2160), pantalla completa, ventana o ventana sin bordes.
- **60, 120 o 144 imágenes por segundo**, con la física del juego ajustada a la frecuencia.
- **Vulkan, Direct3D 11 y OpenGL**: Vulkan por defecto, el que menos CPU gasta.
- **Mejoras de imagen**: antialiasing SMAA o FXAA, reescalado **AMD FSR 1**, nitidez adaptativa, filtrado anisótropo hasta 16x y **sombras y reflejos a 2x o 4x** de resolución.
- **Sin tirones de shaders**: al arrancar, una pantalla de carga prepara los shaders de las sesiones anteriores.
- **Online** entre jugadores, sin servidores ni cuenta de PSN (red local automática o por IP).
- Mandos de Xbox, PlayStation y genéricos (SDL3), teclado y **cámara** (como la EyeToy).
- Menú de opciones **F1**: la mayoría de cambios se aplican al momento, sin reiniciar.
- Idiomas del juego: español, inglés, francés, alemán e italiano.

## Requisitos

Windows 10/11 de 64 bits, procesador con AVX2, gráfica con Vulkan 1.3, Direct3D 11 u OpenGL 4.5, y unos 3 GB libres.

## Novedades

Las de cada versión están en su página de [Releases](../../releases).

## Para desarrolladores

- `src/recomp/` — motor: `rsx_core` + `rsx_vulkan` / `rsx_d3d11` / `rsx_gl` (gráficos), `spu.cpp` y `lv2.cpp` (SPU y sistema), sonido, red, menú.
- `tools/` — traductores PPU→C++ y SPU→C++ y herramientas de ingeniería inversa (Python).
- `src/formats/` — formatos del motor *Emmersion* (`.ep3`, índices Edge, texturas RSX).
- `third_party/` — SMAA (Jorge Jimenez y otros) y AMD FidelityFX FSR 1, ambos con licencia MIT.

Compila con llvm-mingw + CMake + Ninja (el toolchain del instalador). El código derivado del juego (`re/`, `src/recomp/full`, `gen`, `spu_gen`) se genera en tu equipo y **no se distribuye**.

*GTI Club* es una marca de Konami. Proyecto de aficionados, sin relación con Konami ni con Sumo Digital.
