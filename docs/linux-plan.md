# Plan: der Linux-Client

Stand: 27.12.2026, Version 0.1.42. Der Linux-Client war seit dem 15.12. zurückgestellt. Dieser Plan
bringt ihn auf den Stand des Windows-Clients und wird Schritt für Schritt abgearbeitet.

## 1. Ziel

Eine Datei `OpenSpeak-x86_64.AppImage` pro Version, neben dem Installer für Windows. Sie läuft ohne
Installation auf jeder verbreiteten Distribution ab glibc 2.36: Debian 12, Ubuntu 24.04, Mint 22, Fedora,
Arch, SteamOS. X11 und Wayland zählen beide, denn die meisten neuen Systeme starten mit Wayland.

Nicht geplant: ARM, Flatpak und Pakete für einzelne Distributionen (vielleicht später), macOS, und das
Stream Deck unter Linux, für das es keine Software von Elgato gibt.

## 2. Was schon da ist und was fehlt

Stand vor Schritt 0. Der Code für Linux ist nie entfernt worden, aber die CI baut ihn nur auf Knopfdruck. In den letzten 100
Läufen kam das nicht vor. Ob er noch baut, zeigt Schritt 0.

| Bereich | Heute unter Linux | Fehlt |
|---|---|---|
| Sprache, Channels, Chat, Dateien, Webcam | derselbe Code wie unter Windows | Test mit echten Geräten |
| Globale Tasten | nichts, die Einstellung ist ausgeblendet | X11 und Wayland |
| Abwesend | nur Eingaben im eigenen Fenster ([away.cpp](../client/app/away.cpp)) | ganzer Desktop |
| Gemerkte Passwörter | gibt es nicht; das Geheimnis des Profils liegt im Klartext in der Einstellungsdatei | Schlüsselbund |
| Bildschirm teilen | über Qt Multimedia, nie ausprobiert | Prüfung, Auswahl unter Wayland |
| Ton des Bildschirms | nichts | Aufnahme ohne die eigenen Stimmen |
| H.264 | nichts | Dekoder und Encoder |
| Paket, Updates, `openspeak://` | nichts | alles |
| Absturzberichte | nichts | bewusst zurückgestellt, siehe 5. |

**H.264 geht auch die anderen an:** Kann nur ein Zuschauer kein H.264, stellt der Teilende für alle auf VP9
um und kodiert auf dem Prozessor. Ein einziger Linux-Nutzer nimmt heute also jedem im Channel die
Grafikkarte weg. Deshalb kommt das Dekodieren vor den anderen Verbesserungen am Bild.

## 3. Wie gebaut und getestet wird

- **Basis ist Debian 12.** Ein Programm läuft nur auf Systemen mit derselben oder einer neueren glibc als
  der, mit der es gebaut wurde. Bisher baute die CI auf Ubuntu 24.04 (glibc 2.39), das wäre für Debian 12
  zu neu. Ubuntu 22.04 wäre noch älter, wird aber nur noch bis April 2027 gepflegt.
- **CI:** Linux wird bei jeder Änderung mitgebaut, wie Windows.
- **Lokal:** WSL 1 auf der Entwicklungs-VM. WSL 2 und Docker brauchen verschachtelte Virtualisierung, die
  sie nicht hat.
- **Was sich automatisch testen lässt:** Tasten und Leerlauf unter X11 mit einem virtuellen Bildschirm
  (Xvfb) und künstlichen Eingaben (XTest). Portale, Schlüsselbund und Benachrichtigungen gegen nachgebaute
  Dienste auf einem eigenen D-Bus. H.264 mit Bildern, die der Test selbst erzeugt.
- **Was nur ein echter Rechner zeigt:** Mikrofon und Lautsprecher, Grafikkarten, GNOME und KDE unter
  Wayland. Dafür gibt es eine Checkliste: [testing-linux.md](testing-linux.md).

## 4. Schritte

Jeder Schritt lässt etwas Brauchbares zurück und wird einzeln committet.

### Schritt 0: Linux baut wieder
Workflow, Build und Tests auf Debian 12, dabei alles reparieren, was seit dem 15.12. liegen geblieben ist.
**Fertig, wenn** Unit-Tests, App-Tests und der Test mit zwei Clients unter Linux grün sind.

### Schritt 1: AppImage
Programm, Qt und übrige Bibliotheken in eine Datei, dazu Symbol, `.desktop`-Datei und Lizenztexte. Beim
ersten Start fragt OpenSpeak, ob es ins Anwendungsmenü soll; damit funktionieren auch
`openspeak://`-Links. **Fertig, wenn** die CI die Datei baut und sie in frischen Containern mit
Debian 12, Ubuntu 24.04, Fedora und Arch startet.

### Schritt 2: Globale Tasten
- **X11:** Rohdaten der Eingabegeräte über XInput2, auf einem eigenen Thread. Andere Programme bekommen die
  Taste weiterhin, auch Spiele im Vollbild. Maustasten 4 und 5 gehen mit.
- **Wayland:** Programme sehen Tasten anderer Fenster dort absichtlich nicht. Der offizielle Weg ist das
  Portal `GlobalShortcuts` (KDE Plasma, GNOME ab 48, Hyprland). Die Taste wählt man dort in einem Dialog
  des Desktops, und OpenSpeak zeigt in den Einstellungen, welche es ist. Ohne Portal sagt OpenSpeak
  klar, dass es nicht geht, statt eine Taste anzubieten, die nichts tut.

### Schritt 3: Abwesend auf dem ganzen Desktop
X11 über die Bildschirmschoner-Erweiterung, Wayland über `ext-idle-notify-v1`, GNOME über seinen eigenen
Dienst. Wo nichts davon da ist, bleibt es beim eigenen Fenster.

### Schritt 4: Passwörter und Profil
Ein zufälliger Schlüssel liegt im Schlüsselbund (Secret Service: GNOME Keyring, KWallet, KeePassXC),
verschlüsselt wird damit wie bisher in den Einstellungen. Ohne Schlüsselbund merkt sich OpenSpeak wie
heute keine Passwörter. Das Profil bleibt dagegen unverschlüsselt in der Einstellungsdatei, die nur ihr
Besitzer lesen darf, wie ein Schlüssel für SSH: Wer den Desktop wechselt, hat dort einen anderen
Schlüsselbund und wäre sonst für alle Server ein Fremder.

### Schritt 5: H.264 ansehen
Dekoder mit dem FFmpeg 9.0.2, das Qt ohnehin mitbringt, auf dem Prozessor. Ab da kostet ein Linux-Zuschauer
die anderen nichts mehr. `scripts/check-libraries.py` achtet auf Lücken in diesem Dekoder.

### Schritt 6: Bildschirm teilen
X11: Bildschirme und Fenster prüfen, dazu das Fenster im Vordergrund. Wayland: Der Desktop zeigt seine eigene
Auswahl, also bietet der Dialog dort nur „Bildschirm oder Fenster auswählen“ an, statt einer Liste, die nicht stimmt.
Danach Kodieren auf der Grafikkarte mit VA-API (AMD, Intel) und NVENC (NVIDIA), sonst weiter VP9.

### Schritt 7: Ton des Bildschirms
Über die Schnittstelle von PulseAudio, die auch PipeWire anbietet: Jedes Programm, das etwas abspielt, wird
einzeln mitgehört und gemischt, nur OpenSpeak selbst nicht. Bei einem Fenster nur dessen Programm. Welches das ist,
sagt nur X11: Bei einem Fenster unter Wayland gibt es keinen Ton, denn alles mitzuschicken wäre eine böse
Überraschung. Der Client erklärt das und verweist auf den ganzen Bildschirm.

### Schritt 8: Updates
Der Client sucht wie unter Windows nach neuen Versionen, prüft die Prüfsumme und ersetzt die AppImage-Datei beim
Beenden. Liegt sie in einem Ordner, in den er nicht schreiben darf, zeigt er die Downloadseite. Die Datei
heißt deshalb in jeder Version gleich: Ihr Name bleibt beim Ersetzen, und Verknüpfungen darauf auch.

### Schritt 9: Feinschliff und Veröffentlichung
Desktops ohne Infobereich (GNOME): Benachrichtigungen kommen vom Desktop selbst, und die Einstellungen sagen,
dass es ohne Infobereich kein Weiterlaufen gibt. README, Roadmap, Checkliste und Changelog, AppImage im Release
samt Herkunftsnachweis. Texte, die nur Windows nannten.

## 5. Bewusst zurückgestellt

- **Absturzberichte:** Linux hält Abstürze meist selbst fest (`coredumpctl`). Ein eigener Bericht darf keine
  Passwörter enthalten; das hat unter Windows viel Arbeit gemacht und kommt erst, wenn es gebraucht wird.
- **Bilder ohne Umweg über den Arbeitsspeicher**, wie unter Windows seit 0.1.18: erst messen, ob es nötig ist.
- **H.264 auf der Grafikkarte dekodieren** (VA-API, NVDEC): Der Prozessor schafft es, und die Bilder müssten zum
  Zeichnen doch zurück in den Arbeitsspeicher. Lohnt sich erst zusammen mit dem Punkt davor.

## 6. Risiken

- Die Wayland-Portale verhalten sich je Desktop verschieden. Nachgebaute Dienste im Test zeigen nur, dass
  OpenSpeak sich an die Regeln hält.
- Grafikkarten gibt es weder in der VM noch in der CI. VA-API und NVENC bleiben ungeprüft, bis jemand sie auf
  einem echten Rechner startet; bis dahin fällt OpenSpeak bei jedem Fehler auf VP9 zurück.

## 7. Stand

- [x] Schritt 0: Linux baut wieder
- [x] Schritt 1: AppImage
- [x] Schritt 2: Globale Tasten
- [x] Schritt 3: Abwesend
- [x] Schritt 4: Passwörter und Profil
- [x] Schritt 5: H.264 ansehen
- [x] Schritt 6: Bildschirm teilen (VA-API und NVENC ungeprüft, siehe Risiken)
- [x] Schritt 7: Ton des Bildschirms
- [x] Schritt 8: Updates
- [x] Schritt 9: Feinschliff (veröffentlicht mit 0.1.43 am 27.12.2026)
