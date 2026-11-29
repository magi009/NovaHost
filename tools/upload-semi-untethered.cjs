#!/usr/bin/env node
/*
 * upload-semi-untethered.cjs  -  Inyector de archivos de NovaHost
 * -----------------------------------------------------------------
 * Cliente de transferencia de archivos por red. Corre en CUALQUIER
 * equipo con Node.js (Windows, Linux, macOS), sin dependencias
 * externas (solo modulos propios de Node: http, net, fs, path).
 *
 * Idea: tu Pico 2 W (o cualquier otro equipo) actua como memoria /
 * almacen de archivos. Con esta herramienta apuntas a la IP del
 * receptor y le envias los archivos que quieras.
 *
 *   node tools/upload-semi-untethered.cjs --host 192.168.4.16 archivo.bin
 *   node tools/upload-semi-untethered.cjs --host 192.168.1.50 --port 8080 --dir payloads
 *
 * El receptor puede ser:
 *   - El propio NovaHost en el Pico (HTTP en el puerto 8080).
 *   - tools/receptor.ps1 en Windows (HttpListener en el 8080).
 *   - Cualquier servidor HTTP que acepte el archivo (ver --mode).
 *
 * NO extrae ni usa ningun .rar; solo envia los archivos que tu le
 * indiques, al host que tu le indiques (--host xxx.xxx.xxx.xxx).
 */

'use strict';

const fs = require('fs');
const path = require('path');
const http = require('http');
const net = require('net');

/* ----------------------------- CLI ------------------------------- */

function printHelp() {
  const name = 'upload-semi-untethered.cjs';
  const lines = [
    '',
    'NovaHost - Inyector de archivos por red',
    '',
    'Uso:',
    '  node tools/' + name + ' --host <IP> [opciones] <archivo...>',
    '',
    'Opciones:',
    '  --host <IP>        IP del receptor (ej. 192.168.4.16). OBLIGATORIO.',
    '  --port <n>         Puerto del receptor. Por defecto 8080.',
    '  --path <ruta>      Ruta HTTP destino. Por defecto "/".',
    '  --mode <m>         "http" (multipart, por defecto) o "raw" (bytes crudos TCP).',
    '  --field <nombre>   Nombre del campo multipart (modo http). Por defecto "file".',
    '  --dir <carpeta>    Envia todos los archivos de una carpeta (recursivo).',
    '  --timeout <ms>     Espera por archivo en ms. Por defecto 15000.',
    '  --retries <n>      Reintentos por archivo si falla. Por defecto 2.',
    '  --insecure-ok      En modo raw, cuenta exito al cerrar la conexion aunque',
    '                     no haya respuesta (NO recomendado).',
    '  -h, --help         Muestra esta ayuda.',
    '',
    'Ejemplos:',
    '  node tools/' + name + ' --host 192.168.4.16 lullaby.bin',
    '  node tools/' + name + ' --host 192.168.1.50 --port 8080 --dir payloads',
    '  node tools/' + name + ' --host 10.0.0.23 --mode raw firmware.uf2',
    '',
  ];
  console.log(lines.join('\n'));
}

function parseArgs(argv) {
  const opt = {
    host: null,
    port: 8080,
    path: '/',
    mode: 'http',
    field: 'file',
    timeout: 15000,
    retries: 2,
    insecureOk: false,
    files: [],
    dirs: [],
    help: false,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    switch (a) {
      case '-h':
      case '--help': opt.help = true; break;
      case '--host': opt.host = argv[++i]; break;
      case '--port': opt.port = parseInt(argv[++i], 10); break;
      case '--path': opt.path = argv[++i]; break;
      case '--mode': opt.mode = String(argv[++i] || '').toLowerCase(); break;
      case '--field': opt.field = argv[++i]; break;
      case '--dir': opt.dirs.push(argv[++i]); break;
      case '--timeout': opt.timeout = parseInt(argv[++i], 10); break;
      case '--retries': opt.retries = parseInt(argv[++i], 10); break;
      case '--insecure-ok': opt.insecureOk = true; break;
      default:
        if (a.startsWith('--')) {
          console.error('Opcion desconocida: ' + a);
          process.exit(2);
        }
        opt.files.push(a);
    }
  }
  return opt;
}

/* --------------------------- utilidades -------------------------- */

function walkDir(dir, out) {
  const entries = fs.readdirSync(dir, { withFileTypes: true });
  for (const e of entries) {
    const full = path.join(dir, e.name);
    if (e.isDirectory()) walkDir(full, out);
    else if (e.isFile()) out.push(full);
  }
  return out;
}

function collectFiles(opt) {
  const list = [];
  for (const f of opt.files) {
    if (!fs.existsSync(f)) { console.error('No existe: ' + f); continue; }
    const st = fs.statSync(f);
    if (st.isDirectory()) walkDir(f, list);
    else list.push(f);
  }
  for (const d of opt.dirs) {
    if (!fs.existsSync(d)) { console.error('No existe la carpeta: ' + d); continue; }
    walkDir(d, list);
  }
  return list;
}

function human(bytes) {
  if (bytes < 1024) return bytes + ' B';
  if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + ' KB';
  return (bytes / (1024 * 1024)).toFixed(2) + ' MB';
}

/* ------------------------ envio modo HTTP ------------------------ */
/* multipart/form-data con un unico campo de archivo.                */

function sendHttp(opt, filePath) {
  return new Promise((resolve) => {
    const data = fs.readFileSync(filePath);
    const fileName = path.basename(filePath);
    const boundary = '----NovaHost' + Date.now().toString(16) +
                     Math.random().toString(16).slice(2);

    const head = Buffer.from(
      '--' + boundary + '\r\n' +
      'Content-Disposition: form-data; name="' + opt.field + '"; ' +
      'filename="' + fileName + '"\r\n' +
      'Content-Type: application/octet-stream\r\n\r\n', 'utf8');
    const tail = Buffer.from('\r\n--' + boundary + '--\r\n', 'utf8');
    const body = Buffer.concat([head, data, tail]);

    const req = http.request({
      host: opt.host,
      port: opt.port,
      path: opt.path,
      method: 'POST',
      headers: {
        'Content-Type': 'multipart/form-data; boundary=' + boundary,
        'Content-Length': body.length,
        'X-Filename': fileName,
        'Connection': 'close',
      },
    }, (res) => {
      let chunks = '';
      res.on('data', (c) => { if (chunks.length < 2048) chunks += c.toString(); });
      res.on('end', () => {
        const ok = res.statusCode >= 200 && res.statusCode < 300;
        resolve({
          ok,
          code: res.statusCode,
          error: ok ? null : ('HTTP ' + res.statusCode + ' ' + chunks.trim().slice(0, 120)),
        });
      });
    });

    req.setTimeout(opt.timeout, () => {
      req.destroy(new Error('timeout'));
    });
    req.on('error', (e) => resolve({ ok: false, code: 0, error: e.message }));
    req.write(body);
    req.end();
  });
}

/* ------------------------- envio modo RAW ------------------------ */
/* abre TCP, manda los bytes del archivo tal cual, espera cierre.    */
/* exito = todos los bytes escritos + cierre limpio (salvo que       */
/* --insecure-ok relaje la condicion).                               */

function sendRaw(opt, filePath) {
  return new Promise((resolve) => {
    const data = fs.readFileSync(filePath);
    let wroteAll = false;
    let settled = false;

    const done = (r) => { if (!settled) { settled = true; resolve(r); } };

    const sock = net.connect({ host: opt.host, port: opt.port }, () => {
      sock.write(data, () => { wroteAll = true; sock.end(); });
    });

    sock.setTimeout(opt.timeout, () => {
      sock.destroy();
      done({ ok: false, code: 0, error: 'timeout' });
    });
    sock.on('error', (e) => done({ ok: false, code: 0, error: e.message }));
    sock.on('close', (hadErr) => {
      if (hadErr) return done({ ok: false, code: 0, error: 'conexion con error' });
      if (wroteAll) return done({ ok: true, code: 0, error: null });
      if (opt.insecureOk) return done({ ok: true, code: 0, error: null });
      done({ ok: false, code: 0, error: 'cierre antes de enviar todo' });
    });
  });
}

/* ----------------------------- main ------------------------------ */

async function main() {
  const opt = parseArgs(process.argv.slice(2));
  if (opt.help) { printHelp(); process.exit(0); }

  if (!opt.host) {
    console.error('Falta --host <IP>. Usa --help para ver la ayuda.');
    process.exit(2);
  }
  if (opt.mode !== 'http' && opt.mode !== 'raw') {
    console.error('--mode debe ser "http" o "raw".');
    process.exit(2);
  }

  const files = collectFiles(opt);
  if (files.length === 0) {
    console.error('No hay archivos que enviar. Indica archivos o --dir <carpeta>.');
    process.exit(1);
  }

  console.log('Receptor : ' + opt.host + ':' + opt.port +
              (opt.mode === 'http' ? ('  ruta ' + opt.path) : '') +
              '  (modo ' + opt.mode + ')');
  console.log('Archivos : ' + files.length);
  console.log('');

  const send = opt.mode === 'http' ? sendHttp : sendRaw;
  let ok = 0, fail = 0;

  for (let i = 0; i < files.length; i++) {
    const f = files[i];
    const size = fs.statSync(f).size;
    const label = '[' + (i + 1) + '/' + files.length + '] ' +
                  path.basename(f) + ' (' + human(size) + ')';

    let result = null;
    for (let attempt = 0; attempt <= opt.retries; attempt++) {
      if (attempt > 0) process.stdout.write('  reintento ' + attempt + '... ');
      result = await send(opt, f);
      if (result.ok) break;
    }

    if (result.ok) {
      ok++;
      console.log('OK   ' + label + (result.code ? ('  [HTTP ' + result.code + ']') : ''));
    } else {
      fail++;
      console.log('FALL ' + label + '  -> ' + (result.error || 'error desconocido'));
    }
  }

  console.log('');
  console.log('Resumen: ' + ok + ' enviados, ' + fail + ' fallidos.');
  process.exit(fail === 0 ? 0 : 1);
}

main().catch((e) => {
  console.error('Error inesperado: ' + (e && e.message ? e.message : e));
  process.exit(1);
});
