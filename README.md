# NovaHost v0.2

Firmware nativo de punto de acceso local para **Raspberry Pi Pico 2 W**. Crea la red Wi-Fi:

- **SSID:** NovaKaiHEN
- **Contraseña:** Nova2026
- **IP del Pico:** 192.168.4.1

Este prototipo ofrece una red local; no enruta Internet ni modifica archivos de la consola. Está basado en el ejemplo `access_point` de `raspberrypi/pico-examples` (BSD-3-Clause).

## Compilación automática

Cada push a `main` inicia GitHub Actions. También puedes iniciar una compilación manual desde **Actions → Build NovaHost UF2 → Run workflow**.

Al terminar, abre la ejecución exitosa, baja a **Artifacts** y descarga `novahost-pico2w-uf2`. El archivo es:

`picow_access_point_background.uf2`

## Instalación

1. Apaga el Pico 2 W.
2. Mantén presionado **BOOTSEL** y conéctalo por USB.
3. Suelta BOOTSEL cuando aparezca la unidad de almacenamiento.
4. Copia el archivo UF2 a esa unidad. El Pico se reiniciará.
5. Desde el Switch o el teléfono, conéctate a **NovaKaiHEN** con la contraseña **Nova2026** y abre `http://192.168.4.1/`.

Verifica el funcionamiento y el alcance en el hardware antes de usarlo para otros fines.
