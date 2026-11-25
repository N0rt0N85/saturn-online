# saturn-online: starts Mednafen with the NetLink modem cartridge on the disc in disc\.
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$exe = Join-Path $root 'bin\mednafen.exe'
$mhome = Join-Path $root 'mednafen_home'
$fw = Join-Path $mhome 'firmware'
$addrFile = Join-Path $root 'relay_address.txt'

function Stop-Msg($m) { Write-Host ''; Write-Host "ERROR: $m" -ForegroundColor Red; Read-Host 'Press Enter to close'; exit 1 }

if (-not (Test-Path $exe)) { Stop-Msg "bin\mednafen.exe is missing. Extract the whole zip, do not run from inside it." }
if (-not (@('mpr-17933.bin', 'sega_101.bin') | Where-Object { Test-Path (Join-Path $fw $_) })) {
  Stop-Msg "No Saturn BIOS. Put mpr-17933.bin (US/EU) or sega_101.bin (Japan) in:`n  $fw"
}
$cue = Get-ChildItem -Path (Join-Path $root 'disc') -Filter *.cue -File -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $cue) { Stop-Msg "No .cue file. Put the disc (.cue and its files) in:`n  $(Join-Path $root 'disc')" }

$saved = '127.0.0.1:4822'
if (Test-Path $addrFile) { $saved = (Get-Content $addrFile -TotalCount 1).Trim() }
$addr = Read-Host "Relay address host:port [$saved]"
if (-not $addr) { $addr = $saved }
$addr = $addr.Trim()
if ($addr -notmatch '^\S+:\d+$') { Stop-Msg 'The address must look like host:port.' }
if ($addr -ne $saved) {
  if ((Read-Host 'Remember this address? (y/N)') -match '^[yY]') { Set-Content -Path $addrFile -Value $addr -Encoding ascii }
}
$sec = Read-Host "The relay's secret (Enter: none, not shown)" -AsSecureString
$bstr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($sec)
try { $plain = [Runtime.InteropServices.Marshal]::PtrToStringBSTR($bstr) } finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr) }

$env:MDFN_NLMODEM = $addr
if ($plain) { $env:MDFN_NLMODEM_SECRET = $plain } else { Remove-Item Env:MDFN_NLMODEM_SECRET -ErrorAction SilentlyContinue }
$env:MEDNAFEN_HOME = $mhome
$env:PATH = (Join-Path $root 'bin') + ';' + $env:PATH
$plain = $null
Write-Host "Starting Mednafen with $($cue.Name), relay $addr ..."
& $exe -ss.cart nlmodem $cue.FullName
