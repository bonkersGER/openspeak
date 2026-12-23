# Plan: Menü für Mikrofon, Ton und Kamera

Stand: 23.12.2026. Die vier Schritte sind gebaut und kommen mit 0.1.34. Offen ist nur die Probe auf
einem PC mit Mikrofon und Kamera, Punkt 2.9 in [testing-windows.md](testing-windows.md). „Heute“ meint
im Text den Client vor diesen Schritten, und das Bild ist der Entwurf von vorher.

## Ziel

Ein Rechtsklick auf „Mikrofon an“, „Ton an“ oder die Kamera öffnet ein kleines Menü. Darin wechselt
man das Gerät und stellt die Lautstärke ein, mitten im Gespräch und ohne die Einstellungen zu öffnen.
Der Linksklick schaltet wie bisher an und aus.

![Entwürfe für das Menü](images/audio-menu-plan.png)

## Kurz

| Schritt | Was | Hängt ab von |
|---|---|---|
| 1 | Menü mit Geräten und Lautstärke | – |
| 2 | Pegel des Mikrofons, schönere Haken | 1 |
| 3 | Pfeil neben den drei Knöpfen | 1 |
| 4 | Texte, Changelog, Prüfung mit echten Geräten | 1–3 |

Jeder Schritt ist ein eigener Commit und lässt einen brauchbaren Client zurück. Server und Protokoll
ändern sich nicht.

## Entscheidung

Entschieden am 23.12.2026: **Variante B**, und die Kamera bekommt dasselbe, also Pfeil und
Geräteauswahl.

Wie findet man das Menü?

- **A Nur Rechtsklick:** wie heute schon bei der Kamera. Ein Satz im Hinweistext des Knopfs sagt es.
- **B Rechtsklick und Pfeil (gewählt):** Neben jedem der Knöpfe sitzt ein schmaler Pfeil, der
  dasselbe Menü öffnet. Ein Rechtsklick allein ist unsichtbar, die meisten würden das Menü nie finden.

In der Breite, in der OpenSpeak zuerst startet (460 px), passen die drei Pfeile neben Knöpfe, die nur
Symbole zeigen. Im schmalsten erlaubten Fenster (380 px) passen sie nicht; dort verschwinden sie, der
Rechtsklick bleibt.

## Was es schon gibt

- Gerät und Lautstärke (0–200 %) stehen in den Einstellungen und wirken sofort. `Audio::apply()`
  öffnet ein Gerät nur neu, wenn ein anderes gewählt ist.
- Das alte Gerät läuft weiter, bis das neue wirklich offen ist (`AudioDevices::use`). Geht das neue
  nicht auf, nimmt OpenSpeak den Systemstandard und sagt es im Chat.
- Ein abgezogenes Gerät wird gemeldet und wieder benutzt, sobald es zurück ist.
- Vorbilder im Code: das Rechtsklick-Menü der Kamera (`MainWindow::showCameraMenu`) und der
  Lautstärke-Regler im Menü einer Person (`ServerPage::fillUserMenu`).

Es fehlt also nur der schnelle Weg dorthin.

## Was im Menü steht

| Mikrofon | Ton | Kamera |
|---|---|---|
| Systemstandard, dahinter in Klammern das Gerät, das gerade Standard ist | ebenso | ebenso |
| alle Mikrofone, das gewählte mit Haken | alle Lautsprecher und Kopfhörer | alle Kameras |
| Lautstärke, 0–200 % | Lautstärke, 0–200 % | Drehen und Spiegeln, wie heute |
| Pegel mit der Schwelle, ab der gesendet wird | – | Kameras anzeigen, wie heute |
| Einstellungen… | Einstellungen… | Einstellungen… |

Regeln:

- Jedes Menü zeigt nur seine Seite. Wer ein Headset aufsetzt, wechselt also zweimal; dafür bleibt
  jedes Menü kurz, und Mikrofon und Lautsprecher dürfen verschiedene Geräte sein.
- Die Auswahl eines Geräts schließt das Menü. Der Regler lässt es offen und wirkt beim Ziehen.
- Ist das gewählte Gerät nicht angeschlossen, steht es mit Haken und „(nicht angeschlossen)“ in der
  Liste, ist aber nicht wählbar.
- Die Lautstärke gilt nur für OpenSpeak, nicht für Windows, und ist dieselbe wie in den Einstellungen.
- Das Menü geht auch, wenn Mikrofon, Ton oder Kamera aus sind. Es schaltet nichts davon ein. Ist die
  Kamera an, wechselt das Bild sofort auf die neue.
- Mit der Tastatur öffnet es sich über die Menütaste, wenn der Knopf den Fokus hat.

## Schritt 1: Menü mit Geräten und Lautstärke

- [x] `Audio::microphones()` und `speakers()` liefern auch, welches Gerät der Systemstandard ist. Der
      Kern weiß es schon (`DeviceInfo::isDefault`), die Klasse wirft es heute weg.
- [x] `ServerPage` meldet den Rechtsklick auf alle drei Knöpfe, `MainWindow` baut das Menü. Das Füllen
      steht in einer eigenen Funktion, damit Tests es ohne echten Klick prüfen können.
- [x] Der Regler aus dem Menü einer Person wird eine gemeinsame Funktion für alle drei Stellen.
- [x] Ziehen am Regler ruft nur `Audio::apply()` auf, nicht `applySettings()`, das auch Skin, Kamera
      und Bildschirme anfasst. Gespeichert wird einmal, wenn das Menü zugeht.
- [x] `&` in Gerätenamen verdoppeln, sonst macht Qt daraus ein Tastenkürzel („Bang & Olufsen“).
- [x] Zwei Geräte mit demselben Namen stehen nur einmal da. OpenSpeak merkt sich den Namen und kann
      sie auch in den Einstellungen nicht unterscheiden.
- [x] Die Geräteliste ist für Tests austauschbar, wie `inFront_` beim Teilen. Heute haben Tests gar
      keine Geräte.
- [x] Kamera: die Geräte kommen oben in das Menü, das es schon gibt.
- [x] Tests: Liste, Haken und Standard stimmen; Auswahl landet in den gespeicherten Einstellungen und
      im Einstellungsfenster; Regler ändert den gemessenen Pegel und den gespielten Ton; nicht
      angeschlossenes Gerät; keine Geräte; Mikrofon aus bleibt aus.

**Fertig, wenn** ein Rechtsklick auf die Knöpfe Gerät und Lautstärke ändert und die Tests grün sind.

## Schritt 2: Pegel und Haken

- [x] `LevelMeter` aus dem Einstellungsfenster in eine eigene Datei ziehen und im Menü zeigen, solange
      es offen ist. So sieht man sofort, ob das neue Mikrofon etwas hört. Das geht auch, wenn das
      Mikrofon aus ist: Es ist dann schon heute offen, nur gesendet wird nichts.
- [x] Die Schwelle nur zeigen, wenn nach Lautstärke gesendet wird, wie in den Einstellungen.
- [x] `QMenu::indicator` in `theme.cpp`: dieselben Haken wie in den Checkboxen, näher am Text. Heute
      sind sie klein und stehen weit links; das betrifft alle Menüs.

**Fertig, wenn** der Pegel sich mit künstlichem Ton bewegt und das Menü in allen Skins als Bild
geprüft ist.

## Schritt 3: Pfeil neben den Knöpfen

- [x] Schmaler Knopf mit `chevron-up` direkt neben Mikrofon, Ton und Kamera, das Menü geht darüber auf. Mit
      eigenem Namen für Screenreader („Mikrofon wählen“ und so weiter).
- [x] Ist Mikrofon oder Ton aus, wird auch der Pfeil rot, damit beide Teile wie ein Knopf aussehen.
- [x] `fitButtons()` kennt drei Stufen: Texte und Pfeile, Symbole und Pfeile, nur Symbole.
- [x] Neben den Knöpfen bleibt Platz für „Niemand hört dich, dein Mikrofon ist aus“. Passt das auch
      neben die Symbole nicht, steht der Text über den Knöpfen.
- [x] Test: Zwischen 380 und 1000 px Breite ist kein Knopf und kein Text abgeschnitten, auf Deutsch und
      Englisch, auch mit Schrift von 150 %.

**Fertig, wenn** die Leiste in jeder Breite passt und man das Menü ohne Rechtsklick findet.

## Schritt 4: Abschluss

- [x] Hinweistext der Knöpfe um „Rechtsklick: Gerät und Lautstärke“ ergänzen.
- [x] Deutsche Texte in `openspeak_de.ts`, Eintrag in `CHANGELOG.md` (Englisch).
- [x] Neuer Punkt unter „Sprache mit echten Geräten“ in `testing-windows.md`: mitten im Gespräch
      zwischen Headset und Lautsprecher wechseln, beide Richtungen.
- [x] Bilder im README neu aufnehmen.

**Fertig, wenn** die Tests grün sind (erledigt) und du auf deinem PC gewechselt hast (offen).

## Was erst dein PC zeigt

Der Entwicklungsrechner hat nur den Ton der Fernverbindung und kein Mikrofon. Zwei Dinge lassen sich
hier deshalb nicht messen:

- **Wie lange ein Wechsel dauert.** Das Gerät wird im selben Thread geöffnet wie das Fenster, schon
  heute. Hängt das Fenster dabei spürbar, kommt das Öffnen in einen eigenen Thread. Das wäre ein
  eigener Schritt, weil auch das Wiederverbinden abgezogener Geräte daran hängt.
- **Wie lange die Geräteliste braucht.** Hier rund 1 ms, beim ersten Mal 9 ms, aber mit nur einem
  Gerät.

## Nicht geplant

- **Geräte im Menü des Tray-Symbols.** Es wäre auch bei offenem Einstellungsfenster erreichbar, das
  die Wahl dann mit seinem alten Stand überschreibt. Geht später, wenn das gelöst ist.
- **Eine Lautstärke je Gerät.** Windows merkt sich schon eine für jedes Gerät.
- **Sendeart und Empfindlichkeit im Menü.** Das ändert man selten, dafür gibt es „Einstellungen…“.
- **Eine Taste zum Gerätewechsel und der Wechsel über das Stream Deck.**
