<#
.SYNOPSIS
  Installs "Colour label" for the Explorer context menu (Windows 10/11).

.DESCRIPTION
  * Copies the DLL + icons to %LOCALAPPDATA%\ColourLabel (per user, no admin needed).
  * Classic menu ("Show more options" / Windows 10): registers the command in HKCU.
  * Windows 11 modern menu: registers a signed sparse package. That needs
      - the Windows SDK tools makeappx.exe + signtool.exe, and
      - a one-time UAC prompt to trust a self-signed certificate
        (Cert:\LocalMachine\TrustedPeople) so the package may be registered.
    If the SDK is missing, only the classic menu is installed.
  Nothing runs in the background: Explorer loads the DLL only when a menu opens.

.PARAMETER InstallDir      Target folder (default %LOCALAPPDATA%\ColourLabel)
.PARAMETER SkipModernMenu  Install only the classic-menu entry
.PARAMETER InstallSdk      Install the Windows SDK via winget without asking, if it is missing
.PARAMETER NoSdkInstall    Never offer to install the Windows SDK (modern menu is then skipped if it is missing)
.PARAMETER RestartExplorer Restart explorer.exe at the end (so the entry shows up immediately)
#>
[CmdletBinding()]
param(
    [string]$InstallDir = (Join-Path $env:LOCALAPPDATA 'ColourLabel'),
    [switch]$SkipModernMenu,
    [switch]$InstallSdk,
    [switch]$NoSdkInstall,
    [switch]$RestartExplorer
)

# Add-AppxPackage only works reliably in Windows PowerShell 5.1
if ($PSVersionTable.PSEdition -eq 'Core') {
    $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-InstallDir', $InstallDir)
    if ($SkipModernMenu) { $a += '-SkipModernMenu' }
    if ($InstallSdk) { $a += '-InstallSdk' }
    if ($NoSdkInstall) { $a += '-NoSdkInstall' }
    if ($RestartExplorer) { $a += '-RestartExplorer' }
    & "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" @a
    exit $LASTEXITCODE
}

$ErrorActionPreference = 'Stop'

$Root        = Split-Path -Parent $PSCommandPath
$PkgName     = 'ColourLabel'
$Publisher   = 'CN=ColourLabel'
$Version     = '1.0.0.0'
$ClsidClassic = '{7879DC3C-D63E-45A9-B273-C6B457BD0A66}'
$ClsidModern  = '{BD6A7CB9-BCE0-48FB-B659-C4FD125CFEC7}'

$osArch = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString()
switch ($osArch) {
    'X64'   { $arch = 'x64' }
    'Arm64' { $arch = 'arm64' }
    default { throw "Unsupported architecture: $osArch" }
}
if ([Environment]::OSVersion.Version.Build -lt 19041) { throw 'Windows 10 2004 or newer is required.' }

function Write-Step($t) { Write-Host "==> $t" -ForegroundColor Cyan }

# ---------------------------------------------------------------------------
# 0. Remove the previous version (it was called "FolderColor" / "Folder Tag")
#    Coloured folders keep working: %LOCALAPPDATA%\FolderColor\icons stays in place.
# ---------------------------------------------------------------------------
$LegacyPkg       = 'FolderColorMenu'
$LegacyPublisher = 'CN=FolderColorMenu'
$LegacyDir       = Join-Path $env:LOCALAPPDATA 'FolderColor'
Write-Step 'Removing previous version (if any)'
Get-AppxPackage -Name $LegacyPkg -ErrorAction SilentlyContinue | Remove-AppxPackage -ErrorAction SilentlyContinue
[Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree('Software\Classes\Directory\shell\FolderColor', $false)
foreach ($f in 'FolderColorShell.dll', 'FolderColorHost.exe') {
    $p = Join-Path $LegacyDir $f
    if (Test-Path $p) {
        try { Remove-Item $p -Force -ErrorAction Stop }
        catch { try { Rename-Item $p ("$f.{0}.old" -f [guid]::NewGuid().ToString('N').Substring(0, 8)) -Force } catch {} }
    }
}
Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $LegacyPublisher } |
    Remove-Item -ErrorAction SilentlyContinue

# ---------------------------------------------------------------------------
# 1. Files
# ---------------------------------------------------------------------------
Write-Step "Copying files to $InstallDir"
New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
Get-ChildItem $InstallDir -Filter '*.old' -ErrorAction SilentlyContinue |
    ForEach-Object { try { Remove-Item $_.FullName -Force } catch {} }

function Copy-Replace([string]$From, [string]$To) {
    try { Copy-Item $From $To -Force -ErrorAction Stop }
    catch {
        # DLL is loaded by Explorer: a loaded file can be renamed, not overwritten
        if (Test-Path $To) {
            Move-Item $To ("$To.{0}.old" -f [guid]::NewGuid().ToString('N').Substring(0, 8)) -Force
        }
        Copy-Item $From $To -Force
    }
}

$dll = Join-Path $InstallDir 'ColourLabelShell.dll'
Copy-Replace (Join-Path $Root "bin\$arch\ColourLabelShell.dll") $dll
Copy-Replace (Join-Path $Root "bin\$arch\ColourLabelHost.exe") (Join-Path $InstallDir 'ColourLabelHost.exe')
New-Item -ItemType Directory -Force -Path (Join-Path $InstallDir 'icons') | Out-Null
Copy-Item (Join-Path $Root 'icons\*.ico') (Join-Path $InstallDir 'icons') -Force
New-Item -ItemType Directory -Force -Path (Join-Path $InstallDir 'custom') | Out-Null

# ---------------------------------------------------------------------------
# 2. Classic menu (HKCU, in-proc)
# ---------------------------------------------------------------------------
Write-Step 'Registering classic context menu (HKCU)'
$hkcu = [Microsoft.Win32.Registry]::CurrentUser
$k = $hkcu.CreateSubKey("Software\Classes\CLSID\$ClsidClassic")
$k.SetValue('', 'Colour Label'); $k.Close()
$k = $hkcu.CreateSubKey("Software\Classes\CLSID\$ClsidClassic\InprocServer32")
$k.SetValue('', $dll); $k.SetValue('ThreadingModel', 'Apartment'); $k.Close()
$k = $hkcu.CreateSubKey('Software\Classes\Directory\shell\ColourLabel')
$k.SetValue('ExplorerCommandHandler', $ClsidClassic); $k.Close()

# ---------------------------------------------------------------------------
# 3. Windows 11 modern menu (signed sparse package)
# ---------------------------------------------------------------------------
$German = ((Get-UICulture).TwoLetterISOLanguageName -eq 'de')
function T([string]$de, [string]$en) { if ($German) { $de } else { $en } }

function Find-SdkTool([string]$name) {
    $kits = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
    if (-not (Test-Path $kits)) { return $null }
    Get-ChildItem $kits -Recurse -Filter $name -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match '\\x64\\' } | Sort-Object FullName -Descending | Select-Object -First 1
}

# Asks (unless -InstallSdk) and installs the newest Windows SDK that winget offers.
function Install-WindowsSdk {
    if ($NoSdkInstall) { return $false }
    if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
        Write-Warning (T 'winget wurde nicht gefunden (App-Installer fehlt). Das Windows SDK kann nicht automatisch installiert werden.' `
                         'winget was not found (App Installer missing). The Windows SDK cannot be installed automatically.')
        return $false
    }

    if (-not $InstallSdk) {
        Write-Host ''
        Write-Host (T 'Fuer das Windows-11-Menue (neues Kontextmenue) wird das Windows SDK benoetigt (makeappx.exe + signtool.exe).' `
                      'The Windows 11 modern context menu needs the Windows SDK (makeappx.exe + signtool.exe).') -ForegroundColor Yellow
        Write-Host (T '  - Download einige hundert MB bis ca. 1 GB, Installation ueber winget (eigene UAC-Abfrage).' `
                      '  - Download of a few hundred MB up to about 1 GB, installed via winget (own UAC prompt).')
        Write-Host (T '  - Ohne SDK funktioniert nur das klassische Menue ("Weitere Optionen anzeigen").' `
                      '  - Without it only the classic menu ("Show more options") works.')
        if (-not [Environment]::UserInteractive -or $Host.Name -eq 'Default Host') { return $false }
        $answer = Read-Host (T 'Windows SDK jetzt installieren? [J/n]' 'Install the Windows SDK now? [Y/n]')
        if ($answer -match '^\s*[nN]') { return $false }
    }

    # newest SDK package winget knows (Microsoft.WindowsSDK.10.0.<build>), fallback 26100
    $build = 26100
    try {
        $found = winget search --id Microsoft.WindowsSDK --source winget --accept-source-agreements 2>$null | Out-String
        $builds = @([regex]::Matches($found, 'Microsoft\.WindowsSDK\.10\.0\.(\d+)') |
                    ForEach-Object { [int]$_.Groups[1].Value } | Sort-Object -Descending -Unique)
        if ($builds.Count -gt 0) { $build = $builds[0] }
    } catch {}
    $id = "Microsoft.WindowsSDK.10.0.$build"

    Write-Step ((T 'Installiere' 'Installing') + " $id (winget)")
    winget install --id $id --exact --source winget --silent --accept-package-agreements --accept-source-agreements
    if ($LASTEXITCODE -ne 0) {
        Write-Warning ((T 'winget meldete Exit-Code' 'winget exit code') + " $LASTEXITCODE")
    }
    return $true
}

function Install-ModernMenu {
    $makeappx = Find-SdkTool 'makeappx.exe'
    $signtool = Find-SdkTool 'signtool.exe'
    if (-not $makeappx -or -not $signtool) {
        if (Install-WindowsSdk) {
            $makeappx = Find-SdkTool 'makeappx.exe'
            $signtool = Find-SdkTool 'signtool.exe'
        }
    }
    if (-not $makeappx -or -not $signtool) {
        Write-Warning ((T 'Windows SDK (makeappx.exe / signtool.exe) fehlt - das Windows-11-Menue wird uebersprungen.' `
                          'Windows SDK (makeappx.exe / signtool.exe) not found - the Windows 11 modern menu is skipped.') +
            "`n  " + (T 'Zum Nachholen install.cmd erneut ausfuehren (oder: install.cmd -InstallSdk).' 'To add it later run install.cmd again (or: install.cmd -InstallSdk).') +
            "`n  " + (T 'Das klassische Menue funktioniert bereits.' 'The classic menu already works.'))
        return $false
    }

    Write-Step 'Preparing certificate'
    $cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $Publisher -and $_.NotAfter -gt (Get-Date).AddDays(30) } |
            Sort-Object NotAfter -Descending | Select-Object -First 1
    if (-not $cert) {
        $cert = New-SelfSignedCertificate -Type Custom -Subject $Publisher -KeyUsage DigitalSignature `
            -FriendlyName 'Colour Label package signing' -CertStoreLocation 'Cert:\CurrentUser\My' `
            -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddYears(10) `
            -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3', '2.5.29.19={text}')
    }
    $trusted = Get-ChildItem Cert:\LocalMachine\TrustedPeople | Where-Object { $_.Thumbprint -eq $cert.Thumbprint }
    if (-not $trusted) {
        Write-Host '    A UAC prompt will ask to trust the certificate (needed once, only for registering the package).'
        $cer = Join-Path $env:TEMP 'ColourLabel.cer'
        Export-Certificate -Cert $cert -FilePath $cer | Out-Null
        $cmd = "Get-ChildItem Cert:\LocalMachine\TrustedPeople | Where-Object { `$_.Subject -eq '$LegacyPublisher' } | Remove-Item; " +
               "Import-Certificate -FilePath '$cer' -CertStoreLocation Cert:\LocalMachine\TrustedPeople | Out-Null"
        Start-Process "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -Verb RunAs -Wait `
            -ArgumentList '-NoProfile', '-Command', $cmd
        Remove-Item $cer -ErrorAction SilentlyContinue
        if (-not (Get-ChildItem Cert:\LocalMachine\TrustedPeople | Where-Object { $_.Thumbprint -eq $cert.Thumbprint })) {
            Write-Warning 'Certificate was not trusted (UAC cancelled?) - modern menu skipped.'
            return $false
        }
    }

    Write-Step 'Building and signing the sparse package'
    $stage = Join-Path $env:TEMP 'ColourLabelPkg'
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
    New-Item -ItemType Directory -Force -Path (Join-Path $stage 'assets') | Out-Null
    Copy-Item (Join-Path $Root 'assets\*.png') (Join-Path $stage 'assets')
    $manifest = Get-Content (Join-Path $Root 'package\AppxManifest.xml.in') -Raw -Encoding UTF8
    $manifest = $manifest.Replace('@PKGNAME@', $PkgName).Replace('@PUBLISHER@', $Publisher).Replace('@VERSION@', $Version)
    $manifest = $manifest.Replace('@ARCH@', $arch).Replace('@CLSID@', $ClsidModern.Trim('{', '}'))
    [IO.File]::WriteAllText((Join-Path $stage 'AppxManifest.xml'), $manifest, (New-Object Text.UTF8Encoding $false))

    $msix = Join-Path $env:TEMP 'ColourLabel.msix'
    if (Test-Path $msix) { Remove-Item $msix -Force }
    & $makeappx.FullName pack /d $stage /p $msix /nv /o | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'makeappx failed' }
    & $signtool.FullName sign /fd SHA256 /sha1 $cert.Thumbprint /s My $msix | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'signtool failed' }

    Write-Step 'Registering the package'
    Get-AppxPackage -Name $PkgName | Remove-AppxPackage
    Add-AppxPackage -Path $msix -ExternalLocation $InstallDir
    Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item $msix -Force -ErrorAction SilentlyContinue
    return $true
}

$modern = $false
if (-not $SkipModernMenu -and [Environment]::OSVersion.Version.Build -ge 22000) {
    try { $modern = Install-ModernMenu }
    catch { Write-Warning "Modern menu not installed: $($_.Exception.Message)" }
}

Write-Host ''
Write-Host 'Done.' -ForegroundColor Green
Write-Host "  Classic menu : installed"
Write-Host ("  Modern menu  : " + $(if ($modern) { 'installed' } else { 'not installed' }))

if ($RestartExplorer) {
    Stop-Process -Name explorer -Force
} else {
    Write-Host 'If the entry does not show up yet: restart Explorer (Task Manager) or sign out/in.'
}
