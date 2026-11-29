# Receptor NovaHost para Windows.
# Guarda en la carpeta actual los archivos que el Pico envie al pulsar BOOTSEL
# (o el boton "Enviar" del panel). Ejecutar en PowerShell:
#     powershell -ExecutionPolicy Bypass -File receptor.ps1
# Requisitos: el PC conectado a la red Wi-Fi NovaKaiHEN.
param(
    [int]$Puerto = 8080,
    [string]$Carpeta = "$PSScriptRoot\recibidos"
)

New-Item -ItemType Directory -Force -Path $Carpeta | Out-Null
$listener = New-Object System.Net.HttpListener
$listener.Prefixes.Add("http://+:$Puerto/")
try {
    $listener.Start()
} catch {
    Write-Host "No se pudo abrir el puerto $Puerto. Prueba a ejecutar PowerShell como administrador." -ForegroundColor Red
    Write-Host "O ejecuta una vez (como admin):  netsh http add urlacl url=http://+:$Puerto/ user=Todos"
    exit 1
}
Write-Host "Receptor NovaHost escuchando en el puerto $Puerto." -ForegroundColor Green
Write-Host "Guardando en: $Carpeta"
Write-Host "Conecta el PC a la red NovaKaiHEN y pulsa BOOTSEL en el Pico. Ctrl+C para salir."

while ($listener.IsListening) {
    $ctx = $listener.GetContext()
    $req = $ctx.Request
    $nombre = [System.IO.Path]::GetFileName($req.Url.LocalPath)
    if ([string]::IsNullOrWhiteSpace($nombre)) { $nombre = "archivo_" + (Get-Date -Format "HHmmss") }
    $destino = Join-Path $Carpeta $nombre
    try {
        $fs = [System.IO.File]::Create($destino)
        $req.InputStream.CopyTo($fs)
        $fs.Close()
        $tam = (Get-Item $destino).Length
        Write-Host ("[OK] {0}  ({1} bytes) desde {2}" -f $nombre, $tam, $req.RemoteEndPoint.Address) -ForegroundColor Cyan
        $ctx.Response.StatusCode = 200
    } catch {
        Write-Host ("[ERROR] {0}: {1}" -f $nombre, $_.Exception.Message) -ForegroundColor Red
        $ctx.Response.StatusCode = 500
    }
    $ctx.Response.Close()
}
