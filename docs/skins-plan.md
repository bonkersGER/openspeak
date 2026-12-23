# Plan: Skins angleichen, Kanäle und Nutzer trennen, Tray zeigt das Sprechen

Stand: 23.12.2026, nach 0.1.33. Schritt 1 bis 5 sind gebaut. Die Fehler sind mit dem echten
Client nachgestellt. Die Bilder zeigen den echten Client, die Entwürfe darin sind Probefassungen
außerhalb des Repos.

## Kurz

| Schritt | Was | Hängt ab von |
|---|---|---|
| 1 | Fensterauswahl beim Teilen: überlappende Zeilen | – |
| 2 | Kleine Fehler in den neuen Skins | – |
| 3 | Alle Skins gleich aufgebaut, „Nativ“ wird „Wie das System“ | – |
| 4 | Kanäle und Nutzer optisch trennen | Schritt 3 |
| 5 | Tray-Symbol zeigt, dass man spricht | – |
| 6 | Bilder, Texte, Release | 1–5 |

Jeder Schritt ist ein eigener Commit und lässt einen brauchbaren Client zurück. 1 und 2 können
sofort beginnen und auch allein erscheinen.

## Entscheidungen

Entschieden am 23.12.2026:

1. **„Nativ“** bekommt denselben Aufbau wie die anderen Skins, mit den Farben von Windows (hell oder
   dunkel, Akzentfarbe). Dafür verschwinden dort die echten Windows-Bedienelemente. „Nativ“ ist die
   Voreinstellung, nach dem Update sieht OpenSpeak also für die meisten anders aus.
2. **Kanäle und Nutzer:** A Balken.
3. **Tray:** A grüner Rahmen.

## Schritt 1: Fensterauswahl beim Teilen

![Heute und korrigiert](images/skins-plan-share.png)

**Ursache:** Die Einträge kommen in die Liste, bevor das Stylesheet auf sie angewendet ist. Qt legt
sie deshalb mit 20 px Abstand an, gezeichnet werden sie danach 38 px hoch. Hover und Auswahl decken
so die Nachbarzeile zu. Betroffen sind alle vier neuen Skins, „Nativ“ nicht. Die Serverliste auf der
Startseite ist geprüft und in Ordnung.

- [x] `share_dialog.cpp`: `list_->ensurePolished()` direkt nach dem Anlegen der Liste, vor den
      Einträgen. In der Probefassung stimmen die Abstände damit in allen fünf Skins.
- [x] Das Fenster von 420 × 420 auf 480 × 560 vergrößern. Heute sind nur etwa drei Zeilen zu sehen,
      danach gut sechs.
- [x] Test in `shareWindow()`: In jedem Skin beginnt jede Zeile dort, wo die vorige endet. Er muss
      ohne die Korrektur fehlschlagen.

**Fertig, wenn** der Test in allen Skins grün ist und die Maus über der Liste nichts mehr verdeckt.

## Schritt 2: Kleine Fehler in den neuen Skins

Alles in `theme.cpp`, wenn nichts anderes dabei steht.

- [x] **Ausklapplisten:** Der Eintrag unter der Maus ist in den dunklen Skins kaum zu erkennen.
      `QComboBox { combobox-popup: 0; }` zeigt dort dieselben Balken wie in anderen Listen (geprüft).
- [x] **Checkboxen:** Auf dunklem Grund fehlt der Rahmen, eine leere Box ist fast unsichtbar.
      `QCheckBox::indicator` bekommt Rahmen, Akzentfarbe und Haken (neue Symbole `check*.svg`).
- [x] **Auswahl und Hover** haben in Listen dieselbe Farbe. Gewähltes bekommt links einen Streifen in
      der Akzentfarbe, Hover einen schwächeren Hintergrund.
- [x] **Schwarz:** Der eigene Name im Chat sieht aus wie jeder andere, weil die Akzentfarbe fast der
      Textfarbe entspricht. Er bekommt eine eigene Farbe in der Farbtabelle.

**Fertig, wenn** Teilen-Fenster, Einstellungen und Startseite in allen Skins als Bild geprüft sind.

## Schritt 3: Alle Skins gleich aufgebaut

![Nativ, Nachtblau und die Entwürfe für System](images/skins-plan-system.png)

Die vier neuen Skins unterscheiden sich untereinander nur in den Farben. Der Unterschied liegt
zwischen ihnen und „Nativ“:

| | Nativ | Die anderen |
|---|---|---|
| Bildschirm ansehen | Symbol in der Zeile | Knopf „Ansehen“ |
| Eigener Kanal | fette Schrift | Balken und „du bist hier“ |
| Wer spricht | nur das Symbol grün | Symbol und Name grün |
| Chat | eine Zeile je Nachricht | Name und Uhrzeit über dem Text |
| Nachricht schreiben | „Datei…“, „Ordner…“, kein Senden-Knopf | Symbole und „Senden“ |
| Startseite | Beschriftung neben den Feldern | Beschriftung darüber |
| Abstände, Symbole, Trennen-Knopf | klein, grau | größer, Trennen rot |

**Weg:** „Nativ“ wird eine fünfte Farbtabelle, deren Farben aus der Palette von Windows kommen. Das
ist ausprobiert und geht hell wie dunkel. Dann gibt es nur noch einen Aufbau zu pflegen und zu testen.

- [x] `theme.cpp`: Farben für „System“ aus `QApplication::palette()` berechnen, nachdem Fusion und die
      Palette des Systems gesetzt sind.
- [x] Wechselt Windows im Betrieb zwischen hell und dunkel oder die Akzentfarbe, wird neu gefärbt.
      Dabei auch die Symbole auf der Startseite erneuern, die heute nur beim Skin-Wechsel folgen.
- [x] `nativeLook()` und alle Verzweigungen darauf entfernen: `server_page.cpp`, `chat.cpp`,
      `connect_page.cpp`, `connection_status.cpp` und `app_test.cpp`.
- [x] Den Hinweis „Klicke auf das Symbol neben dem Namen“ streichen, es gibt nur noch „Ansehen“.
- [x] Einstellungen: „Nativ“ heißt „Wie das System“. Die gespeicherte Zahl 0 bleibt, niemand
      verliert seine Einstellung.
- [x] Hoher Kontrast in Windows: Rahmen und Text nehmen dann direkt die Farben des Systems.
- [x] Die Bildschirm-Spalte ist nur so breit, wie sie gebraucht wird. Heute sind es immer 92 px, auch
      wenn niemand teilt.
- [x] Tests: `themes()` und „nichts wird abgeschnitten“ laufen über alle fünf Skins.

**Fertig, wenn** `nativeLook` im Code nicht mehr vorkommt und dieselbe Szene in allen fünf Skins bis
auf die Farben gleich aussieht.

## Schritt 4: Kanäle und Nutzer trennen

![Vier Varianten der Kanalliste](images/skins-plan-channels.png)

Heute haben Kanäle und Nutzer dieselbe Zeile, nur Einrückung und Schriftstärke unterscheiden sie.

- **A Balken (gewählt):** Jeder Kanal ist ein durchgehender Balken, Nutzer stehen ohne Hintergrund
  darunter. Der eigene Kanal ist farbig mit Streifen links. Auch Unterkanäle bleiben klar.
- **B Linien:** Linie über jedem Kanal, senkrechte Linie neben den Nutzern. Ruhiger, trennt weniger.
- **C Karten:** Kanal und Nutzer in einem Rahmen. Trennt am stärksten, wird mit vielen Kanälen und
  Unterkanälen aber unruhig.

In allen Varianten steht rechts neu die Zahl der Leute im Kanal.

- [x] `ChannelTree::drawRow` in `server_page.cpp`: Balken je Kanal, ab der Einrückung des Kanals.
- [x] Der Balken nimmt `QPalette::Midlight` aus der Palette der Anwendung. Die Hintergrundfarben des
      Baums selbst sind wegen `background: transparent` Schwarz.
- [x] Zahl der Leute in `rebuildTree()` setzen, auch bei zugeklappten Kanälen und für Screenreader.
- [x] Hover, Tastaturauswahl und das Ziel beim Ziehen müssen auf einem Balken noch erkennbar sein.
- [x] Zeilenhöhe bleibt gleich, damit große Server so schnell bleiben wie heute.
- [x] Test: Zahl stimmt nach Kommen, Gehen und Wechseln. Bilder mit Unterkanal, gesperrtem Kanal,
      Kanalbild und Gruppensymbolen, bei 100 % und 150 % Textgröße.
- [x] Die Knöpfe der Update-Leiste brechen um, wenn das Fenster schmal ist. Im neuen Aufbau waren sie
      sonst abgeschnitten.

**Fertig, wenn** man Kanäle in allen Skins auf einen Blick von Nutzern unterscheidet.

## Schritt 5: Tray zeigt, dass man spricht

![Entwürfe für das Tray-Symbol](images/skins-plan-tray.png)

- **A Rahmen (gewählt):** Das Symbol bleibt und bekommt beim Sprechen einen grünen Rahmen. Das geht
  auch zusammen mit dem roten Symbol fürs Teilen und ist bei 16 px gut zu sehen.
- **B Wellen:** dasselbe Zeichen wie in der Kanalliste, das Symbol wechselt aber bei jedem Satz ganz.
- **C grünes Logo:** ruhig, bei 16 px aber leicht mit dem normalen Logo zu verwechseln.

Regeln: Grün heißt, dass die anderen dich gerade hören. Ist Mikrofon oder Ton aus, bleibt das rote
Symbol ohne Rahmen. Wen die Moderation stummgeschaltet hat oder wer im Kanal nicht sprechen darf,
bekommt auch keinen. Beim Flüstern ist der Rahmen violett wie in der Kanalliste.

- [x] Die Prüfung „spricht gerade“ aus `main_window.cpp` (heute für AFK) in eine eigene Funktion
      ziehen. Sie beachtet schon, dass bei Dauersenden erst ab der Schwelle gesprochen wird.
- [x] Alle 100 ms prüfen, solange man verbunden ist, auch bei geschlossenem Fenster. Der Rahmen bleibt
      300 ms stehen, damit er zwischen Wörtern nicht flackert.
- [x] `Tray` bekommt `setSpeaking(...)`. Das Symbol wird nur gesetzt, wenn es sich ändert; heute
      geschieht das bei jeder Meldung vom Server.
- [x] Hinweistext: „Du sprichst“ beziehungsweise „Du flüsterst“, auf Deutsch und Englisch.
- [x] Tests mit künstlichem Ton: sprechen, aufhören, stumm, flüstern, Dauersenden mit Stille, Teilen
      und Sprechen, getrennt.

**Fertig, wenn** die Tests grün sind und du es auf deinem PC gesehen hast. Windows 11 versteckt neue
Tray-Symbole hinter dem Pfeil; dort muss man OpenSpeak einmal auf die Taskleiste ziehen.

## Schritt 6: Abschluss

- [x] Deutsche Texte in `openspeak_de.ts`, Einträge in `CHANGELOG.md` (Englisch).
- [x] Bilder im README neu aufnehmen (`themes.png`, `client.png`).
- [ ] Alle Tests, dann Release. Die Entwurfsbilder `skins-plan-*.png` danach löschen.

## Nicht geplant

Eigene Farben zum Selbstwählen, weitere Skins und Änderungen an der Weboberfläche.
