# NovaHost v0.4.3 — Raspberry Pi Pico 2 W

Firmware nativo (C, Pico SDK 2.2.0) que convierte el **Pico 2 W** en un servidor local de archivos autónomo: crea su propia red Wi-Fi y comparte por HTTP los archivos que copies desde Windows por USB. No necesita PC, router, Internet, Thonny ni CircuitPython para funcionar.

## Qué hace

| Función | Detalle |
|---|---|
| Wi-Fi AP (por defecto) | SSID **NovaKaiHEN**, contraseña **Nova2026**, WPA2, canal 1, IP 192.168.4.1 |
| Wi-Fi cliente (STA) | Opcional: el Pico se une a una red existente (`wifi sta <SSID> <clave>`), muestra su IP; sin Internet |
| Configuración persistente | Modo Wi-Fi, red STA, IP/puerto destino, modo de envío, ruta, timeout y reintentos se guardan en flash |
| IP / DHCP | Pico en **192.168.4.1**; entrega direcciones 192.168.4.16–23 |
| DNS local | Responde 192.168.4.1 a cualquier nombre (`http://novahost/` también funciona) |
| Cualquier dominio en el 8080 | `http://<cualquier-nombre>:8080/` abre la web local del Pico (el DNS envía todos los nombres a 192.168.4.1) |
| Rutas sueltas | `/archivo` se busca como `/kaihen/archivo` |
| Prueba de conexión | En el puerto 80, cualquier dominio externo recibe `200 OK` con `X-Organization: Nintendo`: la Switch da la red por buena sin abrir el navegador de registro (no hay Internet real) |
| Unidad USB | Al conectarlo a Windows aparece la unidad **NOVAHOST** (FAT12, ~2 MB) con la carpeta **kaihen** |
| Persistencia | Los archivos se guardan en los últimos 2 MB de la flash y sobreviven a apagados y reinicios |
| Servidor HTTP | Puertos **80 y 8080** (`http://192.168.4.1/` y `http://192.168.4.1:8080/`). Panel web con archivos y espacio libre; descarga con soporte de `Range` |
| Enviar a un host | Una **pulsación corta** de BOOTSEL (o el botón del panel, o `http://192.168.4.1:8080/api/send`) envía los archivos de `kaihen` al equipo conectado, al puerto 8080. Modo **crudo** (solo los bytes, por defecto) o **http** (POST) |
| Diagnóstico | Puerto serie USB con registros y consola; muestra peticiones HTTP (con dominio), consultas DNS e intentos de conexión a otros puertos |
| Arranque | Automático al recibir alimentación; watchdog de 8 s |

## Mapa de memoria flash (4 MB)

```
0x000000 ─ firmware (≈ 0,5–1 MB, se verifica en la compilación que no pase de 2 MB)
0x200000 ─ unidad de datos FAT12 de 2 MB (4096 sectores de 512 B, clusters de 1 KB)
0x400000 ─ fin
```

Actualizar el firmware con un `.uf2` **no borra** los archivos de la unidad, siempre que el UF2 no escriba más allá de los 2 MB (NovaHost no lo hace).

## Instalación

1. Descarga `NovaHost_v0.4.3.uf2` desde **Actions → Build NovaHost UF2 → (ejecución) → Artifacts → NovaHost_v0.4.3**.
2. Desconecta el Pico, mantén pulsado **BOOTSEL** y conéctalo por USB; suelta el botón.
3. Copia `NovaHost_v0.4.3.uf2` a la unidad **RP2350**. El Pico se reinicia solo.

En el primer arranque, si la zona de datos está vacía, NovaHost la formatea y crea `kaihen`.

## Uso

### Copiar archivos (Windows)
1. Conecta el Pico al PC: aparece la unidad **NOVAHOST**.
2. Copia, sustituye o elimina archivos dentro de **kaihen** (también se permiten subcarpetas).
3. Antes de desconectar, usa **Expulsar** en Windows (o espera unos segundos a que el LED deje de parpadear rápido). NovaHost graba la caché en flash al expulsar y tras 250 ms sin escrituras.

Tus archivos (≈ 376 KB descomprimidos) caben de sobra: hay ≈ 2 MB útiles.

### Acceder por Wi-Fi
1. Conéctate a **NovaKaiHEN** (contraseña **Nova2026**).
2. Abre `http://192.168.4.1/`.

| Ruta | Respuesta |
|---|---|
| `/` | Panel: red, clientes, estado USB, espacio usado/libre y lista de `kaihen` |
| `/kaihen/<archivo>` | Descarga directa (añade `?dl=1` para forzar "guardar como") |
| `/kaihen/<carpeta>/` | Lista de una subcarpeta |
| `/files/<archivo>` | Alias de `/kaihen/<archivo>` |
| `/api/status` | Estado en JSON |
| `/api/files` | Lista de `kaihen` en JSON (`/api/files/<carpeta>` para subcarpetas) |

### Enviar los archivos al PC (BOOTSEL)

El Pico puede **mandar** los archivos de `kaihen` a tu PC, además de dejar que el PC los descargue.

1. Conecta el PC a la red **NovaKaiHEN**. El Pico le asigna la IP 192.168.4.16 (el primer equipo que se conecta).
2. En el PC, ejecuta el receptor incluido (`tools/receptor.ps1`) en PowerShell:
   ```powershell
   powershell -ExecutionPolicy Bypass -File receptor.ps1
   ```
   Queda a la escucha en el puerto 8080 y guarda lo que llegue en la subcarpeta `recibidos`.
3. En el Pico, **pulsa BOOTSEL una vez** (pulsación corta). También sirve el botón «Enviar archivos ahora» del panel web, o abrir `http://192.168.4.1:8080/api/send`.

El Pico envía cada archivo de la raíz de `kaihen` con un `POST /<nombre>` al puerto 8080 del PC. Puedes ver el progreso en el puerto serie (`ENVIO -> ...`).

- **Destino por defecto:** automático, el último equipo que se conectó a NovaKaiHEN (su IP, p. ej. 192.168.4.10), al puerto 8080. Para fijarlo a mano, en la consola serie: `host 192.168.4.10 8080`.
- **Modo de envío:** por defecto **crudo** (manda solo los bytes del archivo, como espera un receptor de payload). Para enviar con cabeceras HTTP: `modo http`. Para volver: `modo crudo`.
- **No afecta a BOOTSEL para instalar firmware:** instalar un UF2 es *mantener presionado* BOOTSEL al conectar o reiniciar, y de eso se encarga la ROM del chip antes de que arranque este firmware. El envío solo responde a una pulsación corta con el Pico ya en marcha; si lo dejas presionado, no hace nada.

### Funcionamiento sin PC
Alimenta el Pico con cualquier cargador USB o batería: arranca solo y sirve los archivos por Wi-Fi.

## Protección contra corrupción

- Todo el firmware corre en un único hilo: el USB y el servidor HTTP **nunca** acceden a la flash al mismo tiempo.
- El servidor HTTP es de **solo lectura**; solo Windows modifica los archivos.
- Mientras Windows escribe (y durante 2 s después), el servidor responde `503` con recarga automática en lugar de leer un sistema de archivos a medio modificar.
- Si Windows modifica la unidad durante una descarga, la transferencia se corta (el cliente ve una descarga incompleta en lugar de datos mezclados).
- Las escrituras se agrupan en bloques de 4 KB y se verifican tras grabarse.

Limitación: desconectar el cable **mientras** Windows está copiando puede dejar el archivo en curso incompleto, como en cualquier memoria USB.

## Consola serie

En Windows aparece también un puerto COM ("NovaHost Registros"). Ábrelo con cualquier terminal (PuTTY, Tera Term, monitor serie de Arduino, 115200 baudios, aunque la velocidad es indiferente). Al abrirlo se muestran los últimos 8 KB de registros desde el arranque.

| Comando | Acción |
|---|---|
| `help` | Lista de comandos |
| `status` | Wi-Fi, clientes, USB, espacio, peticiones HTTP |
| `ls` | Lista `kaihen` |
| `sync` | Graba la caché pendiente |
| `reboot` | Reinicia |
| `enviar` | Envía los archivos de `kaihen` al host destino |
| `host IP [puerto]` | Fija el destino del envío (ej. `host 192.168.4.10 8080`) |
| `modo crudo` / `modo http` | Enviar solo los bytes, o con cabeceras HTTP POST |
| `bootsel` | Reinicia en modo BOOTSEL para actualizar el firmware sin pulsar el botón |
| `format SI` | **Borra todo** y recrea la unidad con `kaihen` vacía |

LED: parpadeo lento = en espera; rápido = actividad (USB o HTTP).

## Compilación

GitHub Actions compila en cada push y en cada pull request:

1. Pruebas en PC (`tests/host/run.sh`): formateador FAT12, lector FAT con nombres largos/Unicode/archivos fragmentados y el servidor HTTP con lwIP simulado.
2. Compilación con Pico SDK **2.2.0**, `PICO_BOARD=pico2_w`, ARM GCC, CMake y Ninja.
3. Comprobación de que el firmware no invade la zona de datos.
4. Artefacto `NovaHost_v0.4.3` con `NovaHost_v0.4.3.uf2`, `.elf` y `SHA256SUMS.txt`.

Compilación local:

```sh
git clone --branch 2.2.0 https://github.com/raspberrypi/pico-sdk.git
git -C pico-sdk submodule update --init lib/tinyusb lib/cyw43-driver lib/lwip
cmake -S . -B build -G Ninja -DPICO_BOARD=pico2_w -DPICO_SDK_PATH=$PWD/pico-sdk -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## Estructura

```
src/main.c            arranque, Wi-Fi AP, bucle principal, LED, watchdog
src/flash_disk.c      dispositivo de bloques en flash + caché 4 KB + formateo FAT12
src/fat_ro.c          lector FAT12/16 de solo lectura (nombres largos)
src/usb_msc.c         callbacks TinyUSB MSC
src/usb_descriptors.c dispositivo USB compuesto CDC + MSC
src/http_server.c     servidor HTTP (lwIP raw), puertos 80 y 8080
src/uploader.c        cliente HTTP que envia /kaihen al PC
src/bootsel.c         lectura del boton BOOTSEL en marcha
src/net_diag.c        diagnostico de red por USB serie
src/log.c             registros por CDC + consola
third_party/          servidores DHCP (MicroPython, MIT) y DNS (Raspberry Pi, BSD-3) de pico-examples
tools/receptor.ps1    receptor de archivos para Windows
tests/host/           pruebas en PC (FAT, HTTP y envio)
```

## Robustez del envío (v0.4.3)

- **Validación HTTP:** en modo `http`, un archivo solo cuenta como enviado si el receptor responde un código 2xx. En modo `crudo`, cuenta si se enviaron todos los bytes y la conexión cerró bien.
- **Timeout y reintentos:** por archivo, configurables (`timeout`, `reintentos`), con registro de cada intento.
- **Cancelación y progreso:** botón «Cancelar» en el panel y barra de progreso que se actualiza en vivo.
- **Destino explícito:** se puede fijar la IP del receptor (no solo el último cliente) y queda guardada.
- **Carpetas (v0.4.3):** el envío recorre `/kaihen` y todas sus subcarpetas (hasta 8 niveles). Cada archivo se envía con su ruta relativa, p. ej. `sub carpeta/archivo.bin`, conservando la estructura.

## Compatibilidad

- Probado por software (pruebas en PC y compilación); **verifica en tu hardware** el alcance Wi-Fi y el reconocimiento de la unidad en tu Windows.
- La compatibilidad con el receptor de **Seedsow** no está verificada. NovaHost sirve archivos por HTTP/1.1 estándar (`GET`/`HEAD`, `Content-Length`, `Range`) en `http://192.168.4.1/kaihen/<archivo>`; si Seedsow necesita otro protocolo o ruta, habrá que adaptarlo.
- El VID/PID USB (`0xCAFE:0x4E48`) es el de pruebas de TinyUSB; es adecuado para uso personal.

## Licencias

`third_party/dhcpserver` (MIT, MicroPython) y `third_party/dnsserver` (BSD-3-Clause, Raspberry Pi) provienen de `raspberrypi/pico-examples`; ver `third_party/`.
