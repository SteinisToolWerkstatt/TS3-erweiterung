# TS3-Kanalansage

Wenn jemand deinen TeamSpeak-Channel betritt, hörst du den Rufnamen. Aus
`[XYNO] PinkPanther86 | Kevin` wird „Kevin ist da.“ Die Ansage läuft lokal
auf dem Rechner der Person, die das Add-on installiert hat.

**TeamSpeak 3.6.x für Windows (64 Bit) · Plugin-API 26**

## Installation

1. Öffne das [aktuelle Release](https://github.com/SteinisToolWerkstatt/TS3-erweiterung/releases/latest). Lade unter **Assets** die Datei mit der Endung `.ts3_plugin` herunter.
2. Doppelklicke auf die Datei, wähle **Installieren** und starte TeamSpeak erneut.
3. Verbinde dich mit einem Server und gib im TS3-Chat `/kanalansage test` ein. Du hörst „Max ist da.“

## Doppelte Meldungen

Nach dem ersten Start mit aktiviertem Add-on TeamSpeak einmal vollständig
beenden und erneut öffnen. Die Kanalansage deaktiviert im Standard-Sound-Pack
die fünf TS-Meldungen für direkte Beitritte, Channelwechsel und Verschieben in
deinen eigenen Channel.

Verwendet dein Server-Favorit ein anderes Sound Pack, wähle es unter
`/kanalansage meldungen`. Zum Rückgängigmachen entfernst du dort den Haken bei
**Doppelte Beitrittsansagen abschalten**, speicherst und beendest TS3. Das Add-on
stellt die von ihm selbst entfernten Haken wieder her. Das gewählte Sound Pack
gilt auf allen Servern, die es verwenden.

## Stimmen und Rufnamen

- Mit `/kanalansage stimme` kannst du **Karlsson, Karlssina, Thorsten und Thorsina** probehören und eine Stimme speichern.
- Unter **Ansagesprache** gibt es Deutsch und Englisch. **LJ Speech** spricht „Marco joined“ und „Marco left“. **Verlassen des Kanals ansagen** aktiviert Abgänge und ist anfangs ausgeschaltet.
- **Piper-Stimme importieren …** übernimmt ein deutsches oder englisches Modell aus einer lokalen `.onnx` samt gleichnamiger `.onnx.json`. Eine Test-Synthese prüft das Modell. Die importierte Stimme bleibt im Benutzerprofil.
- Per **Rechtsklick auf eine Person → Kanalansage → Rufnamen festlegen** bestimmst du die Ansage für diese TS-Identität. Schreib den Rufnamen nach Gehör, etwa **Dschoe** für das englische *Joe*. Über **Ansage anhören** kannst du ihn testen.
- Ohne persönlichen Rufnamen verwendet das Add-on den Namen hinter `|` oder `/`, sonst den Pilotennamen.

Die [PDF-Anleitung](docs/TS3-Kanalansage-0.7.0-Anleitung.pdf) führt durch die Einrichtung und hilft bei typischen Fragen.

## Selbst bauen

Unter Windows x64 mit Python 3.11 oder neuer und PowerShell 7 im Projektordner:

```powershell
python scripts/release.py
```

Das Skript lädt die festgelegten Abhängigkeiten, prüft deren SHA-256-Werte und
baut das Win64-Paket. Die Tests laufen mit temporären TeamSpeak-Profilen und
prüfen unter anderem Rufnamen, Menüs, Sprachwiedergabe, automatisches Abschalten
und Wiederherstellen der fünf Meldungen. Das Paket liegt anschließend in `Release/`.

Die verwendeten Sprachmodelle und Laufzeitkomponenten sind in [Komponenten.txt](Komponenten.txt) aufgeführt.
