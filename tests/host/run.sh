#!/usr/bin/env bash
# Pruebas en el PC (gcc) del formateador FAT12, el lector FAT y el servidor HTTP.
# Uso: tests/host/run.sh <ruta a lwip/src/include>
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../../src"
LWIP_INC="${1:?indica la ruta a lwip/src/include}"
OUT="$(mktemp -d)"
cd "$OUT"
CFLAGS="-D_GNU_SOURCE -DNOVAHOST_HOST_TEST -g -fsanitize=address,undefined -Wall -Wno-unused-function -Wno-unused-result -I $HERE/stubs -I $SRC"

gcc $CFLAGS -o test_fat "$HERE/test_fat.c" "$SRC/flash_disk.c" "$SRC/fat_ro.c"
./test_fat > fmt.txt                  # formatea una flash vacia y guarda img.bin
grep -q "kaihen cl=2 attr=10" fmt.txt
python3 "$HERE/mkimg.py" img.bin test_disk.img > expected.txt
./test_fat test_disk.img "kaihen/SUB FOLDER/archivo numero 39 con nombre largo.bin" > got.txt
cat got.txt
grep -q "find 'kaihen/SUB FOLDER/archivo numero 39 con nombre largo.bin' ok size=3900" got.txt
while read -r line; do
    sum="${line##*sum=}"
    grep -q "sum=$sum" got.txt || { echo "FALLO: checksum $line"; exit 1; }
done < expected.txt

gcc $CFLAGS -I "$LWIP_INC" -o test_http "$HERE/test_http.c" "$SRC/http_server.c" "$SRC/flash_disk.c" "$SRC/fat_ro.c"
./test_http > http.txt 2>&1
grep -c "closed=1 aborted=0" http.txt | grep -qx 22
grep -q "body sum=2f387edd" http.txt      # Lullaby demo payload.bin completo
grep -q "body sum=b2575143" http.txt      # kaiHEN_big.bin completo
grep -q "body sum=be260500" http.txt      # seedsow.nro con ventana TCP pequena
grep -q "Content-Range: bytes 1000-1999/230024" http.txt
grep -q "503 Service Unavailable" http.txt
grep -q "X-Organization: Nintendo" http.txt
grep -A12 "generate_204" http.txt | grep -q "200 OK"
grep -A4 "Host: ejemplo.com:8080" http.txt | head -3 >/dev/null
grep -A1 "^---- GET / HTTP/1.1 => " http.txt | grep -c "200 OK" | grep -qx 2   # panel en 80 y en 8080 con dominio externo
grep -A1 "^---- GET /README.TXT" http.txt | grep -q "200 OK"           # /archivo -> /kaihen/archivo
grep -A1 "^---- GET /no-existe.bin" http.txt | grep -q "404"
grep -q "uploader_start llamado" http.txt    # /api/send dispara el envio
grep -A15 "GET /api/send" http.txt | grep -q "envio iniciado"
cp http.txt /tmp/run_http.txt
# --- Prueba del uploader (envio del Pico a un host): modo crudo y http ---
gcc -D_GNU_SOURCE -DNOVAHOST_HOST_TEST -g -fsanitize=address,undefined -Wall -Wno-unused-function -Wno-unused-variable \
    -I "$HERE/ustubs" -I "$SRC" -I "$LWIP_INC" -o test_upload "$HERE/test_upload.c" "$SRC/uploader.c" "$SRC/flash_disk.c" "$SRC/fat_ro.c" "$SRC/novaconfig.c"
./test_upload > up.txt 2>&1
cat up.txt
grep -q "destino=192.168.4.10:8080" up.txt           # destino automatico = cliente conectado
grep -q "tiene_POST=0" up.txt                         # modo crudo: sin cabeceras HTTP
grep -q "bytes_crudos=460656" up.txt                  # 6 archivos raiz (382656) + 40 de la subcarpeta (78000)
grep -q "conexiones=46 tiene_POST=1 ok=46 fail=0" up.txt  # modo http: recorre carpetas, 2xx = exito
grep -q "tiene_subcarpeta=1" up.txt                    # la recursion incluyo archivos de /kaihen/sub folder
grep -q "http500 ok=0 fail=46" up.txt                  # http 500 = fallo, no exito
grep -q "cancel_busy=0" up.txt                         # cancelar detiene el envio
grep -q "destino_manual=192.168.4.99" up.txt          # destino manual

echo "OK: todas las pruebas en PC pasaron"
