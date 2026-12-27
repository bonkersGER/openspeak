# Linux-Client von Hand testen

Diese Liste deckt ab, was die automatischen Tests nicht prüfen können: echte Geräte, Grafikkarten und
echte Desktops. Alles andere läuft bei jeder Änderung auf GitHub. Sie dauert etwa 45 Minuten, und jeder
Abschnitt ist auch für sich nützlich.

## Vorbereitung

- Ein Rechner mit Linux (A) und einer mit Windows oder Linux (B). Am meisten bringt ein Desktop mit
  Wayland, also ein aktuelles GNOME oder KDE Plasma.
- Ein laufender OpenSpeak-Server, den beide Rechner erreichen.
- Auf A die Datei `OpenSpeak-x86_64.AppImage`, in einem eigenen Ordner, zum Beispiel `~/Programme`.

**Bitte notiere vorab:** Distribution und Version, Desktop, X11 oder Wayland (`echo $XDG_SESSION_TYPE`) und
die Grafikkarte.

**Wenn etwas nicht klappt:** Notiere die Nummer des Punkts und die Uhrzeit. Öffne dann *Einstellungen →
Log-Ordner öffnen* und schicke `openspeak.log` mit. Startet OpenSpeak gar nicht, starte es in einem Terminal
und schicke, was dort steht. Einen Absturz hält Linux meist selbst fest: `coredumpctl info openspeak`.

## 1. Erster Start

- [ ] 1.1 Datei ausführbar machen (Rechtsklick → *Eigenschaften*, oder `chmod +x`) und starten. Das Fenster
      erscheint in der Sprache des Systems.
- [ ] 1.2 Die Frage nach dem Anwendungsmenü mit *Ja* beantworten. OpenSpeak steht danach im Menü, mit Symbol.
- [ ] 1.3 Einen `openspeak://`-Link im Browser anklicken. Das laufende OpenSpeak kommt nach vorne und fragt,
      ob es sich verbinden soll.
- [ ] 1.4 Mit einem Server verbinden und das Passwort merken. Eventuell fragt der Schlüsselbund nach seinem
      Passwort. Nach einem Neustart von OpenSpeak ist das Passwort noch da.

## 2. Sprache mit echten Geräten

- [ ] 2.1 A und B hören sich klar, ohne Echo und ohne Aussetzer.
- [ ] 2.2 In den Einstellungen Mikrofon und Lautsprecher ausdrücklich wählen. Die Namen sind verständlich.
- [ ] 2.3 Mitten im Gespräch das Headset abziehen und wieder anstecken. Man hört sich weiter, und das Headset
      wird danach wieder benutzt.
- [ ] 2.4 Mit Bluetooth-Headset: Mikrofon und Ton gehen zugleich.

## 3. Tasten in jedem Programm

- [ ] 3.1 Sprechtaste einstellen. Mit Wayland öffnet der Desktop dafür ein eigenes Fenster (GNOME ab 48, KDE
      Plasma, Hyprland); sonst steht in den Einstellungen, dass es hier nicht geht.
- [ ] 3.2 Die Sprechtaste wirkt, während ein anderes Programm vorne ist, auch in einem Spiel im Vollbild.
- [ ] 3.3 Nach einem Neustart von OpenSpeak wirkt sie weiter, ohne neue Frage.

## 4. Abwesend

- [ ] 4.1 *Einstellungen → Als abwesend zeigen nach* auf 1 Minute stellen und A nicht anfassen: Nach einer
      Minute steht bei B ein Mond. Arbeitet man in einem anderen Programm, wird man **nicht** abwesend.

## 5. Bildschirm teilen

- [ ] 5.1 Ganzen Bildschirm teilen. Mit Wayland fragt der Desktop, welchen. B sieht das Bild scharf, flüssig
      und mit Mauszeiger.
- [ ] 5.2 Ein einzelnes Fenster teilen und größer ziehen. B sieht das ganze Fenster.
- [ ] 5.3 Mit Ton: Auf A läuft Musik oder ein Video, B hört sie und **nicht** sich selbst. Mit Wayland geht Ton
      nur beim ganzen Bildschirm.
- [ ] 5.4 **Grafikkarte:** Seit A teilt, steht im Log `encoding H.264 with …`, mit `nvenc` (NVIDIA) oder `vaapi`
      (AMD, Intel): Dann kodiert die Grafikkarte. Steht dort stattdessen `staying with VP9` oder `using VP9`,
      sagen die Zeilen davor, warum. Bitte alle Zeilen mit `H.264` mitschicken.
- [ ] 5.5 Fünf Minuten lang teilen, während ein Spiel läuft. Das Bild bleibt flüssig.
- [ ] 5.6 B teilt von Windows aus. A sieht das Bild flüssig.

## 6. Infobereich und Benachrichtigungen

- [ ] 6.1 Mit Infobereich (KDE, Cinnamon, Xfce): Das Symbol ist da und zeigt, ob man spricht. *Einstellungen →
      Fenster schließen* auf „Lässt OpenSpeak im Infobereich weiterlaufen“ stellen; ein Klick auf das
      Symbol holt das Fenster zurück.
- [ ] 6.2 Ohne Infobereich (GNOME): An derselben Stelle steht, dass es keinen gibt, und Schließen beendet
      OpenSpeak.
- [ ] 6.3 B schickt A eine private Nachricht, während ein anderes Programm vorne ist. Der Desktop zeigt sie, und
      ein Klick darauf holt OpenSpeak nach vorne.

## 7. Ruhezustand, Abmelden, Update

- [ ] 7.1 A geht in den Ruhezustand. Nach dem Aufwecken verbindet sich A von selbst wieder.
- [ ] 7.2 A meldet sich vom Desktop ab, ohne OpenSpeak zu beenden. B sieht A sofort gehen.
- [ ] 7.3 Sobald es eine neuere Version gibt: *Jetzt installieren* ersetzt die Datei und startet OpenSpeak neu. Der
      Name der Datei bleibt gleich, und der Eintrag im Menü geht weiter.
