# Colour Label – Ordnerfarbe im Windows-11-Kontextmenü

Rechtsklick auf einen (oder mehrere) Ordner → **Colour Label** → Farbe wählen,
eigenes `.ico` wählen oder zurücksetzen. Das Flyout erscheint

* im **modernen Windows-11-Menü** (Sparse-Package + `IExplorerCommand`) und
* im **klassischen Menü** („Weitere Optionen anzeigen“ / Windows 10, Registry + `IExplorerCommand`).

Menüsprache: Deutsch oder Englisch, je nach Windows-Anzeigesprache.

## Installation

1. ZIP entpacken (z. B. nach `C:\Tools\ColourLabel`, der Ordner muss nur während der Installation vorhanden sein).
2. `install.cmd` doppelklicken (kein Admin nötig).
   * Das **klassische Menü** wird sofort per HKCU eingerichtet.
   * Für das **moderne Menü** braucht Windows ein signiertes Paket. Das Skript erzeugt dafür ein
     selbstsigniertes Zertifikat und fragt **einmal per UAC**, ob es unter „Vertrauenswürdige Personen“
     eingetragen werden darf. Außerdem braucht es `makeappx.exe` und `signtool.exe` aus dem Windows SDK:
     fehlt es, **weist das Skript darauf hin, dass es für das moderne Menü nötig ist, und bietet an, die
     neueste passende Version per `winget` zu installieren** (Download je nach Version mehrere hundert MB bis ca. 1 GB,
     eigene UAC-Abfrage). Lehnst du ab, wird nur das klassische Menü installiert; mit erneutem `install.cmd` kannst du es nachholen.
     Schalter: `-InstallSdk` (ohne Rückfrage installieren), `-NoSdkInstall` (nie anbieten).
3. Falls der Eintrag nicht sofort erscheint: Explorer neu starten (`install.cmd -RestartExplorer`) oder ab-/anmelden.

Update von einer älteren Version (FolderColor/Folder Tag): `install.cmd` entfernt sie automatisch; bereits eingefärbte Ordner behalten ihre Farbe.

Deinstallieren: `uninstall.cmd` (Icons bleiben standardmäßig erhalten, damit eingefärbte Ordner ihre Farbe behalten;
`uninstall.cmd -Purge` löscht alles).

## Ressourcenverbrauch

* **Kein Hintergrundprozess, kein Dienst, kein Autostart, keine Threads.**
* Die DLL (ca. 80 KB, nur Win32/COM, keine STL, keine Exceptions, keine RTTI) wird von Explorer – im modernen
  Menü von `dllhost.exe` – erst beim Öffnen des Menüs geladen; `dllhost.exe` beendet sich danach von selbst.
* `GetTitle/GetIcon/GetState` machen keine Datei- oder Registry-Zugriffe; gearbeitet wird erst in `Invoke`
  (nach dem Klick), synchron.

## So funktioniert es

Genau wie der Eigenschaften-Dialog von Windows: In den Ordner wird eine versteckte `desktop.ini` mit
`IconResource=<Pfad>\farbe.ico,0` geschrieben (UTF-16, bestehende Einträge bleiben erhalten) und der Ordner
bekommt das Attribut „Schreibgeschützt“, damit Explorer die Datei auswertet. Danach wird per `SHChangeNotify`
aktualisiert (ggf. F5). „Zurücksetzen“ entfernt nur die Icon-Schlüssel und löscht `desktop.ini`, wenn nichts anderes drinsteht.

Grenzen:

* Die Icons liegen in `%LOCALAPPDATA%\ColourLabel\icons`. Auf einen anderen PC kopierte Ordner zeigen dort das Standard-Icon.
* Eigene `.ico`-Dateien werden nach `%LOCALAPPDATA%\ColourLabel\custom` kopiert, damit sie nicht verschwinden.
* Ordner ohne Schreibrecht (z. B. unter `C:\Program Files`) lassen sich nicht einfärben; es erscheint ein Hinweis.

## Sicherheit des Zertifikats

Das selbstsignierte Zertifikat (`CN=ColourLabel`, Privatschlüssel nicht exportierbar, im Benutzerspeicher)
wird in `LocalMachine\TrustedPeople` eingetragen. Das erlaubt auf diesem PC die Registrierung von Paketen, die damit
signiert sind. `uninstall.cmd` entfernt es wieder. Wer das nicht möchte: `install.cmd -SkipModernMenu`.

## Selbst bauen

```
pip install ziglang pillow
python tools/make_icons.py     # Icons neu erzeugen (optional)
./build.sh                     # x64 + ARM64 DLL
```
Der Quelltext (`src/ColourLabelShell.cpp`) ist reines Win32/COM und lässt sich auch mit MSVC bauen
(Exporte aus `src/ColourLabelShell.def`, Bibliotheken: ole32, shell32, shlwapi, uuid, user32).

## Aufbau

| Pfad | Inhalt |
|---|---|
| `src/ColourLabelShell.cpp` | Shell-Erweiterung (`IExplorerCommand`, Flyout, desktop.ini-Logik) |
| `package/AppxManifest.xml.in` | Sparse-Package-Manifest (COM-Surrogate + `windows.fileExplorerContextMenus`) |
| `install.ps1` / `uninstall.ps1` | Installation/Entfernung |
| `bin/x64`, `bin/arm64` | vorkompilierte DLLs |
| `icons/`, `assets/` | Ordner-Icons und Paket-Logos |

## Diagnose: Icon erscheint verzögert

Explorer merkt sich Ordner-Icons pro Name in geöffneten Ansichten. Ein echtes Umbenennen leert diesen
Speicher, eine normale Aktualisierungsmeldung nicht. Colour Label kann deshalb zusätzliche Meldungen
schicken, ohne den Ordner anzufassen. Die Variante ist ein Bitmuster in
`HKCU\Software\ColourLabel` (DWORD `Refresh`), gesetzt mit `tools\set-refresh-mode.cmd <Wert>`:

| Bit | Wert | Wirkung |
|---|---|---|
| 1 | 1 | Meldung „Ordner wurde auf sich selbst umbenannt“ (nur Meldung) |
| 2 | 2 | Meldung „umbenannt in Temporärname und zurück“ (nur Meldung) |
| 3 | 4 | Meldung „desktop.ini hat sich geändert“ |
| 5 | 16 | Immer Icon-Cache leeren und alle Ansichten aktualisieren |

Standard ist `0` (keine Zusätze): Bei Tests brachte keine der Varianten 1–5 eine sofortige Anzeige. `set-refresh-mode.cmd reset` stellt den Standard wieder her.
Der Wert wird bei jedem Einfärben neu gelesen, ein erneutes Installieren ist nicht nötig.

**Bekannte Einschränkung:** Eine geöffnete Explorer-Ansicht zeigt eine geänderte Farbe teils erst nach einigen Minuten.
Sofort sichtbar ist sie in einem neu geöffneten Explorer-Fenster, nach dem Umbenennen des Ordners oder nach einem Neustart
von Explorer. Das Zurücksetzen auf Standard wirkt sofort.
