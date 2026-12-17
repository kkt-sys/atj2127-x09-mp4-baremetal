param(
    [ValidateSet("darkos", "doom", "racer3d", "racer", "tetris", "lcd_demo", "my_hello")]
    [string]$Target = "darkos",
    [switch]$BuildOnly
)

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$ld = if ($Target -in @("darkos", "doom")) { "payload_doom.ld" }
      elseif ($Target -in @("racer3d", "racer", "tetris")) { "payload_tetris.ld" }
      else { "payload_mips.ld" }

Write-Host "[1/2] Compiling $Target.c with Zig MIPS32r2 freestanding toolchain..." -ForegroundColor Cyan
python -m ziglang cc -target mipsel-freestanding-eabi -mcpu=mips32r2 -Os -Wall -Wextra `
    -fno-PIC -fno-PIE -mno-abicalls -fno-builtin -nostdlib "-Wl,-e,_start" `
    -T "$dir\$ld" "$dir\start_local.s" "$dir\$Target.c" -o "$dir\$Target.elf"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

python -m ziglang objcopy -O binary "$dir\$Target.elf" "$dir\$Target.bin"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$size = (Get-Item "$dir\$Target.bin").Length
Write-Host "Built $Target.bin ($size bytes)." -ForegroundColor Green

if ($BuildOnly) { exit 0 }

if (-not (Test-Path "$dir\adfus.bin")) {
    Write-Host "Missing adfus.bin! Please compile adfus.bin first (see README.md)." -ForegroundColor Red
    exit 1
}

Write-Host "[2/2] Uploading $Target.bin into ATJ2127 SRAM..." -ForegroundColor Cyan
if (Test-Path E:\) {
    Write-Host "Detected E:\ -> Soft-rebooting MP4 into ADFU mode..."
    python "$dir\adfu_tool.py" reboot
    Start-Sleep -Seconds 3
}

python "$dir\adfu_client.py" simple_switch 0xbfc18000 "$dir\adfus.bin"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Start-Sleep -Milliseconds 500
python "$dir\adfu_client.py" simple_switch 0xbfc20000 "$dir\$Target.bin"
if ($LASTEXITCODE -eq 0) {
    Write-Host "Launched $Target successfully!" -ForegroundColor Green
}
