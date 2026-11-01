<#
.SYNOPSIS
  Removes "Colour label" from the Explorer context menu.

.PARAMETER Purge
  Also deletes %LOCALAPPDATA%\ColourLabel including the icon files. Folders you
  already coloured would then fall back to the default icon, because their
  desktop.ini points to these files. Without -Purge the icons are kept.
#>
[CmdletBinding()]
param(
    [string]$InstallDir = (Join-Path $env:LOCALAPPDATA 'ColourLabel'),
    [switch]$Purge,
    [switch]$RestartExplorer
)

if ($PSVersionTable.PSEdition -eq 'Core') {
    $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-InstallDir', $InstallDir)
    if ($Purge) { $a += '-Purge' }
    if ($RestartExplorer) { $a += '-RestartExplorer' }
    & "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" @a
    exit $LASTEXITCODE
}

$ErrorActionPreference = 'Continue'
$PkgName      = 'ColourLabel'
$Publisher    = 'CN=ColourLabel'
$ClsidClassic = '{7879DC3C-D63E-45A9-B273-C6B457BD0A66}'

Write-Host '==> Removing Windows 11 package'
Get-AppxPackage -Name $PkgName | Remove-AppxPackage
Get-AppxPackage -Name 'FolderColorMenu' -ErrorAction SilentlyContinue | Remove-AppxPackage   # old version

Write-Host '==> Removing classic menu registration'
$hkcu = [Microsoft.Win32.Registry]::CurrentUser
$hkcu.DeleteSubKeyTree('Software\Classes\Directory\shell\ColourLabel', $false)
$hkcu.DeleteSubKeyTree('Software\Classes\Directory\shell\FolderColor', $false)   # old version
$hkcu.DeleteSubKeyTree("Software\Classes\CLSID\$ClsidClassic", $false)

Write-Host '==> Removing certificate'
$certs = @(Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $Publisher })
$trustedHere = @(Get-ChildItem Cert:\LocalMachine\TrustedPeople | Where-Object { $_.Subject -eq $Publisher })
if ($trustedHere.Count -gt 0) {
    Write-Host '    A UAC prompt will ask to remove the trusted certificate.'
    $cmd = "Get-ChildItem Cert:\LocalMachine\TrustedPeople | Where-Object { `$_.Subject -eq '$Publisher' } | Remove-Item"
    Start-Process "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -Verb RunAs -Wait `
        -ArgumentList '-NoProfile', '-Command', $cmd
}
$certs | Remove-Item -ErrorAction SilentlyContinue

Write-Host '==> Removing files'
if (Test-Path $InstallDir) {
    if ($Purge) {
        try { Remove-Item $InstallDir -Recurse -Force -ErrorAction Stop }
        catch {
            # Explorer still holds the DLL: rename it so it disappears after the next restart of Explorer
            Get-ChildItem $InstallDir -Recurse -File | ForEach-Object {
                try { Remove-Item $_.FullName -Force -ErrorAction Stop }
                catch { try { Rename-Item $_.FullName ($_.Name + '.old') -Force } catch {} }
            }
            Write-Warning 'Some files are still in use; they are removed after Explorer restarts (or delete the folder manually).'
        }
    } else {
        foreach ($f in 'ColourLabelShell.dll', 'ColourLabelHost.exe') {
            $p = Join-Path $InstallDir $f
            if (Test-Path $p) {
                try { Remove-Item $p -Force -ErrorAction Stop }
                catch { try { Rename-Item $p ($f + '.old') -Force } catch {} }
            }
        }
        Write-Host "    Icons kept in $InstallDir (so coloured folders keep their colour). Use -Purge to delete them."
    }
}

if ($RestartExplorer) { Stop-Process -Name explorer -Force }
Write-Host 'Done.' -ForegroundColor Green
