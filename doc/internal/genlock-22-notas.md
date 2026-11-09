# openMSX con GenLocker: estado y siguientes pasos

Notas de trabajo (actualizadas el 8 de noviembre de 2026). El nombre del archivo
viene de cuando solo existía la rama sobre la versión 22.

## Estado

Hay dos ramas:

- `genlock-22.0`: sobre la etiqueta `RELEASE_22_0` (SDL2). Es la versión estable,
  instalada en `~/.local/openMSX`. Solo lleva el genlock original de
  `antxiko/openMSXgenlocker` (fusionado sin conflictos).
- `genlock-master`: sobre `upstream/master` (SDL3, 139 commits por delante de la
  22.0 al crearla). Vive en un worktree aparte, instalada en
  `~/.local/openMSX-master`. **Todos sus commits son locales; no se ha subido
  nada.** Contiene:
  1. Los 6 commits del genlock original, aplicados con `cherry-pick` sin
     conflictos.
  2. Digitalización de vídeo externo en el VDP (`VDP::digitizeExternalVideo()`).
  3. Puertos F6, F7 y F8 de la NMS 8280 (`MSXNMS8280Video`) y mezcla al 50 %.
  4. Cartucho Sony HBI-V1 (`SonyHBIV1`) y su extensión.
  5. Variantes `Philips_NMS_8280G` (alemana) y `Philips_NMS_8280F` (francesa) con
     las ROMs reales.
  6. Audio de la fuente externa (`ExternalAudio`, ver más abajo).

### Probado

- NMS 8280: `SET VIDEO 2 : COLOR ,0,0` superpone la webcam; `COPY SCREEN` en
  `SCREEN 8` digitaliza (congelar y volver al vídeo en directo funciona);
  `OUT &HF6,&B11011111` activa la mezcla al 50 % (comprobado con la webcam y con
  capturas de una imagen de barras: 221 → 111).
- HBI-V1: `CALL DCLS` y `CALL AD` en `SCREEN 8` (MSX2) y `SCREEN 12` (MSX2+);
  el programa de digitalización del disco de Sony hace START en `SCREEN 8`.
- Las variantes G y F arrancan, escriben bien la CMOS por defecto y superponen.
- Audio externo: con un tono de prueba sale a 440,0 Hz con −58 dB de residuo, sin
  huecos ni clics; con el micrófono real llega señal al anillo y a la salida;
  si el puente se detiene hay silencio (no se repite audio viejo) y al
  reiniciarlo se recupera solo.

### Sin probar

- Capturadora real y streams de red (también su audio).
- Panel: la casilla «Capture audio» compila y genera los argumentos correctos,
  pero no se ha pulsado en la interfaz gráfica.
- HBI-V1 en `SCREEN 10` y `SCREEN 11`; fidelidad de los colores YJK; el cartucho
  real (los registros siguen lo que hacen otros emuladores).
- Teclado alemán y francés de las variantes G y F.
- Rebobinado y repeticiones con la digitalización (ver «Pendiente»).

## Compilar

Dependencias en Arch/Omarchy además de las habituales: `tcl`, `glew`, `ffmpeg`
(captura) y, para `genlock-master`, `sdl3` y `sdl3_ttf`.

En `build/custom.mk` (cambio local, sin commit, porque depende del equipo):

```make
INSTALL_BASE:=/home/USUARIO/.local/openMSX-master
SYMLINK_FOR_BINARY:=false
```

Después: `./configure && make -j8 && make install`.

- `INSTALL_BASE` tiene que ser una ruta absoluta: el parser de openMSX no
  entiende `$(HOME)`.
- La ruta queda fijada dentro del binario, así que hay que definirla antes de
  compilar.
- Las ROMs van en `~/.openMSX/share/systemroms`. openMSX las busca por SHA-1
  dentro de ese árbol, no por nombre.

## Trampas al probar

- **Lo que hay en `~/.openMSX/share` tiene prioridad sobre lo instalado.** Las
  copias de `machines/Philips_NMS_8280.xml` y de `shaders/*.frag` del usuario
  taparon los cambios del repositorio (sin el XML nuevo no se carga el
  dispositivo; sin los shaders nuevos no hay mezcla). Hay que copiarlos allí o
  borrar las copias. Las copias de seguridad están en `*.bak` y
  `shaders-bak-20261108/`.
- **`OPENMSX_USER_DATA` no aísla `~/.openMSX/persistent`** (CMOS, SRAM). Para
  probar sin ensuciar datos del usuario, usar `HOME=<temporal>` con
  `.openMSX/share/systemroms` copiado dentro. No hay que seguir enlaces
  simbólicos para las ROMs.
- Con scripts: `set save_settings_on_exit off`, envolver los comandos en
  `catch` y terminar siempre con `exit`. El comando `type` se pierde si se
  teclea antes de que BASIC esté listo (las MSX2+ tardan más: a partir de unos
  30 s).
- No usar `pkill openmsx`: puede cerrar la sesión abierta del usuario.

## Uso

Arrancar `openmsx -machine Philips_NMS_8280` (o `_8280G`, `_8280F`), abrir
**Settings > Video > External video input...**, elegir la fuente y pulsar
**Start**. Si el puente se lanza por fuera del panel, el vídeo llega, pero el
panel no reconoce la captura.

| Comandos en BASIC | Efecto |
|---|---|
| `COLOR ,0,0 : SET VIDEO 2` | Superponer: el vídeo se ve a través del color 0. |
| `SET VIDEO 1` | Digitalizar: imagen del ordenador sola, color 0 opaco. |
| `OUT &HF6,&B11011111` / `OUT &HF6,&HFF` | Activar / apagar la mezcla al 50 %. |
| `SCREEN 8 : COPY SCREEN` | Digitalizar. El manual trae un programa completo con bucle y congelado. |
| `SET VIDEO 2,1` | Vídeo externo al 50 % (según el manual; **no implementado**). |

Sin `COLOR ,0,0`, `SET VIDEO 1` y `SET VIDEO 2` se ven igual, porque el fondo por
defecto (color 4) nunca es transparente.

HBI-V1: `openmsx -machine <MSX2 o MSX2+> -ext Sony_HBI-V1`. La ROM (32 KB) debe
estar en `systemroms`; la extensión acepta las dos versiones conocidas
(`94c4089f…` y `dbafa0f6…`) y busca `hbi-v1.rom`.

### Audio externo

El puente (`--audio-output`) lanza un segundo ffmpeg solo de audio (PulseAudio en
Linux, DirectShow en Windows, AVFoundation en Mac, o el mismo `-i` de un stream)
y escribe PCM s16 estéreo de 48 kHz en un anillo de 2 s (`live.pcm`: cabecera de
32 bytes con la posición de escritura, ver el docstring del script). Se evita
`mmap` a propósito: truncar un archivo mapeado puede dar un fallo de bus.
Opciones: `--audio-device`, `--audio-gain` (dB; los micrófonos suelen ir bajos),
`--audio-test-tone`, `--list-audio-devices[-file]`.

El dispositivo `ExternalAudio` (`src/sound/ExternalAudio.cc`) lee el anillo,
remuestrea con interpolación cúbica al ritmo del anfitrión y ajusta la velocidad
de lectura (máx. ±1 %) para mantener el retardo de `external_audio_delay` (120 ms
por defecto), en vez de saltar cuando los relojes derivan. Tras un corte o un
reinicio del puente espera audio nuevo. No usa el remuestreador de openMSX: el HQ
metía pequeños saltos de una muestra en una señal continua. Ajustes:
`external_audio_file`, `external_audio_delay` y `external-audio_volume`. Está en
las tres máquinas 8280 y en la extensión `External_Audio` para las demás. En el
panel, «Capture audio» (dispositivo, ganancia, retardo).

**Deslizador de mezcla de audio (INT/EXT).** El control 26 del frontal del 8280 mezcla
el audio externo (EXT) con el del ordenador (INT) y, sin audio externo, hace de
volumen del ordenador (manual de usuario, cap. 8). Se emula con el ajuste
`external_audio_mix` (0 = solo INT, 50 = ambos a tope, 100 = solo EXT; por defecto
50, sin efecto) y un control en el panel. El lado INT usa un factor nuevo del
mezclador, `MSXMixer::setInternalGain()`, que se aplica a todos los dispositivos
salvo a los que devuelven `SoundDevice::isExternalSource()`. Comprobado con dos
tonos (externo 440 Hz y PSG): 50 → 100 %/100 %, 100 → 100 %/0 %, 0 → 0 %/100 %,
25 → 50 %/100 %, 75 → 100 %/50 %.

**Enrutado del audio por el puerto F7.** El parámetro de audio de `SET VIDEO` es el
**quinto** (`SET VIDEO ,,,,3`; el cuarto solo admite 0 o 1), con valores 0–15. La
sub-ROM escribe `F7[1:0] = ~(v & 3)` y `F8[1:0] = (v >> 2) & 3`. Según la
especificación MSX2 y lo medido: **F7 bit 0 = 0 mezcla el audio externo en el canal
derecho y bit 1 = 0 en el izquierdo**. Así, 0 = ninguno (solo el ordenador),
1 = derecho, 2 = izquierdo, 3 = ambos. Tras el arranque F7 vale `0xD3`: audio
externo apagado en los dos canales. Lo implementa `MSXNMS8280Video` hacia
`MSXExternalAudio::setRouting()`, **solo si el ajuste
`external_audio_follow_set_video` está activado** (por defecto no, para que el
audio suene sin tener que ejecutar `SET VIDEO ,,,,3`; casilla «Obey SET VIDEO audio
routing» en el panel). Medido con el tono externo: sin `SET VIDEO` silencio,
`,,,,3` ambos, `,,,,1` solo derecho, `,,,,2` solo izquierdo, `,,,,0` ninguno, y con el
ajuste apagado siempre suena. El significado de F8 sigue sin conocerse.
Ojo: la lectura de F7 devuelve los bits 2:0 siempre a 1 (`| 0x07`), así que BASIC
no ve esos tres bits del latch.

Limitaciones conocidas: el retardo no se alinea solo con el vídeo (ajuste manual);
con la emulación a velocidad distinta de 1× el audio no puede seguirla; el audio no
forma parte del estado guardado.

## Qué se ha averiguado del hardware

Fuentes (en `~/Work/manuales-nms8280`, fuera del repositorio): manual de servicio
del NMS 8280 (escaneo, 49 páginas, OCR con Tesseract), manual de usuario, discos
de Philips y de Sony, esquemas del HBI-V1, conjuntos de ROMs 8280/8280F/8280G y el
repositorio `Hesoten/blueMSX-plus`, usado solo como referencia de comportamiento
(es GPL; no se ha copiado código).

### Puertos de la NMS 8280

- **F6** («mode select 1», datos D2–D6): salidas DIZ (nivel de digitalización),
  YMIX y B/W hacia la unidad analógica. El **bit 5 a 0 activa la mezcla**
  (dos fuentes: la página de msxblue y `VIDGRA52.COM`). La sub-ROM nunca usa F6.
- **F7** («mode select 2», datos D3–D7; entrada Vdet): salidas YM, PC/SI y
  SY0/SY1 hacia los indicadores. La sub-ROM la escribe con copia en `FAF7`, deja
  los bits 7:6 como el inverso de R#9 bits 5:4, y la lee al arrancar
  (`IN F7 AND 77h != 77h`) para detectar el hardware. En el arranque escribe
  `0xD3`.
- **F8**: mezcla de audio; la sub-ROM la escribe con copia en `FFF8` (vale 0 al
  iniciar).
- `SET VIDEO` acepta hasta siete parámetros (modo, intensidad, efecto,
  sincronía, audio, vídeo, a/v). Modos: 0 normal, 1 digitalizar, 2 superponer,
  3 solo vídeo. Los modos 1 y 2 dejan igual R#9 (S1:S0 = 01); **solo cambia
  R#8 bit 5 (TP)**.
- Los bits concretos de F7 y F8 (enrutado de audio y vídeo, LEDs) **no están
  decodificados del todo**.

### Parámetros de `SET VIDEO`

Orden: `SET VIDEO modo,Ym,CB,sync,audio,entrada,A/V` (el modo ocupa dos pasos en la
sub-ROM). Medido ejecutando cada parámetro por separado desde `SET VIDEO
0,0,0,0,0,0,0` y leyendo R#8, R#9 y las copias de los puertos (`FAF7`, `FFF8`):

| Parámetro | Valores | Lo que escribe | Efecto emulado |
|---|---|---|---|
| 1 modo | 0 | R#9 S=00; F7[7:6]=11 | solo el ordenador |
| | 1 | S=01, R#8 TP=1; F7[7:6]=10 | digitalizar: imagen del ordenador opaca |
| | 2 | S=01, TP=0; F7[7:6]=10 | superponer (color 0 transparente) |
| | 3 | S=10; F7[7:6]=01 | **solo el vídeo externo** |
| 2 Ym | 0/1 | F7 bit 5 | **vídeo externo al 50 %** (manual: `SET VIDEO 2,1`) |
| 3 CB | 0/1 | R#8 bit 4 | **con CB=1 y MS=0, en pantallas bitmap, solo vídeo externo** |
| 4 sync | 0/1 | F7 bit 3 | solo estado (sincronía interna/externa del analógico) |
| 5 audio | 0–15 | F7[1:0]=~(v&3); F8[1:0]=v>>2 | enrutado L/R del audio externo (con el ajuste) |
| 6 entrada | 0/1 | F7 bit 2 | solo estado (SCART / otra entrada) |
| 7 A/V | 0/1 | F7 bit 4 | solo estado (salida SCART) |

Los parámetros 4, 6 y 7 gobiernan rutas analógicas del 8280 (sincronía, entrada y
salida) que con una sola fuente digital no tienen imagen que cambiar; su estado se
puede leer con el depurador: `debug read {Video control ports} N` (0 = F6, 1 = F7,
2 = F8). Ejemplo: `SET VIDEO 2,1,1,1,3,1,1` deja F7 = 0xBC. El significado de F8
sigue sin conocerse. Ojo al probar: en modo directo BASIC vuelve a la pantalla de
texto al volver al prompt; para ver una `SCREEN 5/8` hay que mantener el programa
en marcha (por ejemplo `SCREEN 8:SET VIDEO 0,0,1:A$=INPUT$(1)`). Con Ym en las
mezclas se multiplica el vídeo por 0,5 y se mantiene la fórmula de la mezcla (la
tabla del manual es ambigua ahí).

Filas de la tabla del manual (cap. 10) y lo que se hace; «mezcla» es el bit 5 de F6
a 0 (`OUT &HF6,&B11011111`):

| `SET VIDEO` | mezcla | Resultado emulado |
|---|---|---|
| 0 | no | solo el ordenador, 100 % |
| 0 | sí | solo el ordenador al **50 %** (`computerGain`, también sin fuente de vídeo) |
| 1 | no | solo el ordenador, 100 % (color 0 opaco) |
| 1 | sí | mezcla 50/50 de las dos imágenes completas |
| 2 | no | superponer al 100 % |
| 2 | sí | imagen del ordenador al 50 % sobre el vídeo al 100 % (la zona transparente muestra el vídeo completo) |
| 2,1 | no | superponer al 100 % sobre el vídeo al 50 % |
| 2,1 | sí | como la anterior con la mezcla (vídeo ×0,5 y mezcla) |
| 3 | cualquiera | solo el vídeo externo (×0,5 con Ym) |

La atenuación sin vídeo externo es el uniforme `computerGain`, que solo se aplica en
la variante de los shaders sin superposición (cada shader renombra su `main` a
`shaderMain` y un `main` común lo multiplica). Se probó con los cinco algoritmos de
escalado (simple, ScaleNx, hq, RGBtriplet, TV). No está implementada la mezcla con
el modo 3, que la tabla no cubre.

### Panel frontal del 8280

Ventana «NMS 8280 front panel...» (menú de ajustes de vídeo) con los controles del
frontal del manual, que viven en `MSXNMS8280Video` salvo el de audio:

| Control (manual) | Ajuste | Efecto |
|---|---|---|
| (25) nivel de digitalización | `external_video_level` (0–100, 50 = normal) | brillo del vídeo externo (×0–2) en pantalla y **al digitalizar** (`VDP::setVideoLevel`); se combina con Ym |
| (27) mezcla de vídeo | `video_mix_level` (0–100, 100 = GRAPHIC) | intensidad de la imagen del ordenador al superponer (`computerLevel`); ≤ 2 es el clic-stop: solo vídeo externo |
| (26) mezcla de audio | `external_audio_mix` | ver «Audio externo» |
| (21) selector de fuente | `av_source_euroconnector` | solo enciende los LEDs (hay una única fuente) |
| (22) AV IN/OUT, (23) AV IN | — | LED encendido si la fuente seleccionada está activa: superponer **o** deslizador de vídeo en EXT (manual cap. 8) |
| (24) SUPERIMPOSE | — | sincronía externa: F7 bits 7:6 ≠ 11 (R#9 S ≠ 00) |

Los LEDs se pueden leer sin la GUI con `debug read {Video control ports} 3` (bit 0
superponer, bit 1 AV IN/OUT, bit 2 AV IN). Medido: nivel 25/50/100 → 102/204/255 en
pantalla (barra cian) y bytes 6C/FC/FC al digitalizar; deslizador 100/50/clic-stop →
azul pleno / mitad / vídeo; LEDs superponer+Euro = 3, + AV IN = 5, modo 0 = 0, modo 0
con el deslizador en EXT = 2.

La ventana se dibuja con ImGui como ventana propia (multi-viewport). **No se ha visto
todavía**: las capturas de pantalla con `grim` incluyen lo que haya delante, así que
la comprobación visual (aspecto de los LEDs y de los tres deslizadores verticales)
queda para quien lo use.

### Digitalización

Va por el VDP, no por los puertos: con **R#0 bit 6 (DG)** activo, el VDP vuelca
el vídeo externo a la VRAM en `SCREEN 5–8`. Implementado una vez por fotograma,
con el fotograma externo estirado sobre toda el área de salida. Suposiciones aún
sin verificar en hardware: R#7 actúa de máscara (por eso `COLOR ,,255`), se
elige el color de paleta más cercano en `SCREEN 5–7` y `SCREEN 8` es RGB 3-3-2.

### Mezcla al 50 %

La hace el shader GL con el uniforme `superMix` (6 shaders: default, rgb, hq,
scale2x, tv, simple). Con color 0 opaco (`SET VIDEO 1`) mezcla las imágenes
completas; con color 0 transparente (`SET VIDEO 2`) baja a la mitad la imagen del
ordenador sobre el vídeo completo. `SuperImposedFrame` no interviene: solo se usa
para superponer fotogramas del VDP antes de escalar (caso del LaserDisc).

### Sony HBI-V1

Cartucho mapeado en memoria: ROM de 32 KB en 0x4000–0xBFFF (cabecera `AB`,
manejador de `CALL` en 0x4035), ventana de lectura de su VRAM interna de
256×212 en 0x7E00 y registros en 0x7FFC–0x7FFF (comando, bloque inicial, modo y
tamaños de bloque, retardo). Las dos ROMs conocidas solo difieren en
0x3E00–0x3FFF, que no es ROM sino esa ventana y los registros. La ROM copia la
imagen con 212 `OTIR` de 256 bytes desde 0x7E00.

### ROMs del 8280

- Conjunto «8280» normal: idéntico al del 8250 (BIOS, sub-ROM y disco).
- Variantes G y F (chips reales): la BIOS difiere en las tablas de teclado e
  idioma (340 y 470 bytes), el disco G es el del 8250 v1.08 y la sub-ROM difiere
  de la del 8250 en 114 bytes de código, sin cambios en el uso de F7 y F8.
- F y G solo se distinguen en la sub-ROM por **un byte (0x3726)**: el registro 12
  del bloque 2 de la CMOS por defecto (2 internacional, 4 F, 5 G). Nada lo lee
  (ni la sub-ROM ni los programas de Philips); probablemente es un código de
  idioma.

## Pendiente, en el orden propuesto

1. **Audio externo, lo que falta.** Probar con la webcam desde el panel y con una
   capturadora o un stream; alinear el retardo con el del vídeo; que el
   deslizador de mezcla de audio (INT/EXT) y F8 gobiernen el nivel y la fuente.
2. **Panel frontal, lo que falta.** Revisar el aspecto de la ventana; si la fuente
   externa debe poder elegirse con el selector (21) cuando haya dos, e indicadores
   de alimentación y de disquetes.
3. **Decodificar el resto de F7 y F8** y conectar sus bits (LEDs, parámetro de
   intensidad de `SET VIDEO 2,1`). El enrutado de audio (F7 bits 1:0) ya está.
4. **HBI-V1:** probar `SCREEN 10` y `SCREEN 11`, comparar los colores YJK y
   verificar los registros contra los esquemas de Sony.
5. **Rebobinado y repeticiones.** La digitalización escribe en la VRAM a partir
   del vídeo del equipo, así que no es reproducible. Hay que guardar los
   fotogramas capturados o usar una fuente ligada al tiempo emulado, como el
   LaserDisc.
6. **Mejoras de sincronización.** Retardo, orden de campos y ajuste 50/60 Hz. El
   genlock analógico real no se puede reproducir, porque la capturadora entrega
   fotogramas digitales terminados.
7. **Limpieza:** añadir `MSXNMS8280Video` y `SonyHBIV1` al proyecto de MSVC
   (`build/msvc/openmsx.vcxproj`), documentar los dispositivos y decidir cómo y
   cuándo subir la rama al fork.

## Detalles encontrados

- `SDLRasterizer.cc` tiene un `TODO` de superposición en `GRAPHIC5` (`SCREEN 6`).
- El panel pasa la URL a FFmpeg como `-- -i <URL>`, así que en principio también
  admite una ruta local (sin probar). Faltaría `-re` para que no vaya acelerado
  y un bucle al llegar al final.
- La superposición solo actúa sobre el color 0 (con TP = 0).
- `VDP::updateHostVideoFrame()` relee un PPM de unos 920 KB en cada fotograma
  mientras la fuente esté activa. Sustituirlo por memoria compartida es una
  posible mejora. El formato de píxel del fotograma (R en el byte bajo) se
  asume igual en la digitalización y en el HBI-V1.
- El valor neutro de `VDP::getVerticalAdjust()` es 7, no 0.
- La pantalla visible muestra el vídeo con scanlines (un 20 % por defecto), por
  eso un 255 se mide como 204 o 221.
