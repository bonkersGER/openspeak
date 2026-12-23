# Plan: Stream-Deck-Addon für OpenSpeak

Stand: 22.12.2026. Client und Addon sind gebaut und an einem Stream Deck Mini
ausprobiert; sie erscheinen mit 0.1.32. Was über den heutigen Client
gesagt wird, ist im Code geprüft, was über das Stream Deck gesagt wird, in Elgatos Doku (SDK 3).
Annahmen, die sich erst am Gerät zeigen, stehen unter „Erst am Gerät zu klären“.

## Ziel

Fünf Tasten auf dem Stream Deck, die OpenSpeak steuern und immer zeigen, was gerade gilt, auch wenn
man es im Fenster oder mit einer Tastenkombination umgeschaltet hat:

| Taste | Drücken |
|---|---|
| **Mikrofon** | stummschalten und wieder einschalten |
| **Kopfhörer** | Ton aus- und einschalten |
| **Kamera** | Webcam ein- und ausschalten |
| **Bildschirm** | das Programm teilen, das gerade im Vordergrund ist; nochmal drücken beendet es |
| **Wechseln** | statt des geteilten Fensters das teilen, das jetzt vorn ist; wer zuschaut, bleibt dabei |

Nur Windows, wie der Client. Am Server ändert sich nichts, er muss nicht aktualisiert werden.

Nicht in Version 1: Regler am Stream Deck +, Lautstärke oder Bild einzelner Personen, Kanalwechsel,
Flüstern und Vorrang beim Sprechen. Der Aufbau lässt Platz dafür.

## So sehen die Tasten aus

![Entwurf der Tasten](images/streamdeck-keys.svg)

- **Petrol**: Normalzustand. **Rot**: Man hört dich nicht, oder du hörst nichts. **Grün**: Andere
  sehen etwas von dir. **Grau**: geht gerade nicht (nicht verbunden, kein Recht, OpenSpeak läuft nicht).
- Die Symbole sind die des Clients, das Logo liegt blass dahinter. Neu zu zeichnen sind nur die
  durchgestrichene Kamera, der Bildschirm mit Pfeil und mit Stopp und die zwei gegenläufigen Pfeile.
- Laufen zwei OpenSpeak, gehört das Stream Deck dem zuerst gestarteten; endet es, übernimmt das andere.
- **Wechseln** ist grau, solange du nichts teilst.
- Ist der Ton aus, zeigt auch die Mikrofontaste „aus“. So macht es der Client heute schon, denn wer
  nichts hört, sendet auch nichts.
- Klappt etwas nicht, werden Kamera, Teilen und Wechseln kurz rot, mit demselben Symbol. Bei Mikrofon und
  Ton heißt Rot schon „aus“, und wer noch zu hören ist, darf nicht stumm aussehen. Dort blinkt deshalb das
  gelbe Warndreieck des Stream Decks (`showAlert`), ebenso in Multi-Aktionen, die keine Bilder zeigen.
- **Wechseln** sieht danach aus wie vorher. Hat es geklappt, wird die Taste deshalb kurz grün.
  Wird das Fenster schon geteilt, erscheint kurz ein Auge auf Orange: Die anderen sehen es bereits, falsch
  ist nichts.
- Oben rechts steht bei Grün ein kleines Häkchen und bei Rot ein kleines Kreuz, denn für manche sehen beide
  Farben fast gleich aus.
- Wer einer Taste ein eigenes Bild gibt, sieht immer dieses; das Stream Deck lässt das Addon dann
  nichts anderes zeigen, auch nicht die kurzen Antworten in Farbe.

## Aufbau

```
Taste ─> Stream Deck ──WebSocket──> Addon (Node.js) ──Named Pipe──> openspeak.exe
         (Elgato)     <──Zustand──                  <──Zustand──
```

**Das Addon** ist in TypeScript mit Elgatos SDK geschrieben. Node.js bringt das Stream Deck selbst mit
und startet das Addon. Ein eigenes Programm in C++ ginge auch, davon rät Elgato aber ab. Es braucht
Stream Deck 7.1 oder neuer.

**Das Addon entscheidet nichts.** Es meldet „Taste gedrückt“ und zeigt, was OpenSpeak zurückmeldet.
Deshalb ist das automatische Umschalten des Stream Decks abgeschaltet (`DisableAutomaticStates`),
sonst zeigte eine Taste „Kamera an“, obwohl der Server es abgelehnt hat.

**Die Verbindung** ist eine Named Pipe `OpenSpeak-control-<Benutzer>`, die OpenSpeak öffnet und nur für
den eigenen Windows-Benutzer freigibt (`UserAccessOption`). Kein Port, keine Firewall-Frage, nicht aus
dem Netz erreichbar. Am 22.12. ausprobiert: Node.js und `QLocalServer` aus Qt 6.12.1 verstehen sich in
beide Richtungen, und läuft kein OpenSpeak, meldet Node das sofort.

Die vorhandene Pipe für `openspeak://`-Links wird nicht mitbenutzt: Ältere Clients hielten jeden
Befehl darauf für einen Link.

### Was über die Pipe geht

Eine Zeile JSON je Nachricht, höchstens 4096 Bytes.

```
OpenSpeak:  {"event":"state","version":"0.1.32","allowed":true,"connected":true,
             "microphone":"on","sound":"on","camera":"off","share":"off",
             "may":{"camera":true,"share":true}}
Addon:      {"id":7,"do":"share","to":"toggle"}
OpenSpeak:  {"event":"done","id":7}  oder  {"event":"refused","id":7,"reason":"no-window"}
```

- `do` ist `microphone`, `sound`, `camera` oder `share`; `to` ist `on`, `off` oder `toggle`. `on` und
  `off` braucht es für Multi-Aktionen, in denen man „Mikrofon aus“ fest auswählt. `share` kennt außerdem `front`: das
  geteilte Fenster gegen das im Vordergrund tauschen.
- Gründe für `refused`: `not-allowed` (keine Erlaubnis für das Stream Deck), `not-connected`, `no-right`
  (der Server erlaubt es nicht), `no-window`, `not-sharing`, `already-shared` (dieses Fenster wird schon
  geteilt) und `unknown`.
- Der Zustand kommt beim Verbinden und nach jeder Änderung, aber nicht öfter.
- Unbekannte Felder werden überlesen, unbekannte Befehle abgelehnt. So passen auch ein neues Addon
  und ein älterer Client zusammen.
- Titel von Fenstern, Namen, Kanäle und Server gehen nicht über die Pipe; das Addon braucht sie nicht.
- Ist OpenSpeak nicht da, versucht es das Addon alle zwei Sekunden wieder, solange eine seiner Tasten
  zu sehen ist.

## Das Programm im Vordergrund teilen

Heute öffnet „Bildschirm teilen“ immer ein Fenster zum Auswählen. Die Taste überspringt es. Welches
Programm gemeint ist, bestimmt OpenSpeak in dem Moment, in dem der Befehl ankommt:

| Im Vordergrund ist | Geteilt wird |
|---|---|
| ein normales Fenster oder Spiel | dieses Fenster |
| ein Dialog eines Programms | das Hauptfenster dazu |
| OpenSpeak selbst oder die Stream-Deck-Software | dieses Fenster, wie jedes andere |
| der Desktop, die Taskleiste, der Sperrbildschirm | nichts, die Taste wird kurz rot |

Es wird bewusst nicht weiter geraten: Lieber passiert nichts, als dass das falsche Fenster zu sehen ist.
Ein Fenster dahinter wird deshalb nie geteilt. Das virtuelle Stream Deck ist nie im Vordergrund, auch wenn
man darauf klickt. Teilt man OpenSpeak, geht dessen Ton nicht mit, denn das sind die Stimmen der anderen.

- **Rückmeldung**: OpenSpeak zeigt eine Windows-Benachrichtigung „Du teilst jetzt: …“ mit dem Titel des
  Fensters, weil OpenSpeak selbst dabei meist verdeckt ist.
- **Qualität und Ton** sind die aus dem Auswahlfenster vom letzten Mal. Wer nie eines benutzt hat, teilt
  mit 15 Bildern je Sekunde und ohne Ton; für Spiele stellt man also einmal 60 ein.
- **Es bleibt bei diesem Fenster**, auch wenn man danach zu einem anderen Programm wechselt, bis man
  „Wechseln“ drückt. Ist dann kein passendes Fenster vorn, läuft das bisherige weiter, und die Taste wird
  kurz rot. Wird es geschlossen, endet das Teilen wie heute, und die Taste geht zurück auf Petrol.

## Wer steuern darf

Über die Pipe lassen sich Kamera und Bildschirm ohne Rückfrage einschalten. Andere Windows-Benutzer
und andere Rechner kommen nicht heran, andere Programme desselben Benutzers aber schon. Deshalb:

- Verbindet sich zum ersten Mal ein Addon, fragt OpenSpeak einmal: „Ein Stream Deck möchte OpenSpeak
  steuern. Erlauben?“ Bis zur Antwort bleiben die Tasten grau und Befehle werden abgelehnt.
- In den Einstellungen steht danach „Steuerung durch Stream Deck erlauben“ zum Ändern.

Das ist Transparenz und kein Schutz vor Schadsoftware: Ein Programm, das als dieser Benutzer läuft,
könnte die Knöpfe auch selbst anklicken.

## Was sich im Client ändert

| Datei | Änderung |
|---|---|
| `client/app/remote_control.{hpp,cpp}` (neu) | Pipe, Nachrichten, Erlaubnis; weiß nichts von Fenstern |
| `client/app/main_window.cpp` | `askWhatToShare()` aufteilen in Fragen und Teilen, damit beide Wege dasselbe tun; Mikrofon und Ton wie bei den vorhandenen Tastenkombinationen |
| `client/app/screen_capture_windows.cpp` | neue Funktion, die das Fenster im Vordergrund nach der Tabelle oben liefert |
| `client/app/share_dialog.cpp` | die gemerkte Qualität auch ohne Dialog lesen |
| `client/app/settings*.cpp`, `openspeak_de.ts` | Einstellung und Texte |
| `client/tests/app_test.cpp` | Tests, siehe unten |

Ein Tastendruck am Stream Deck ist für Windows keine Eingabe. OpenSpeak zählt ihn deshalb selbst als
Aktivität (`AwayDetector::noteActivity`), sonst gälte man als abwesend, obwohl man gerade etwas tut.

## Das Addon im Projekt

```
streamdeck/
  package.json, tsconfig.json
  src/        plugin.ts (Start), openspeak.ts (Pipe), keys.ts (die Tasten)
  images.mjs  zeichnet die Tasten aus den Symbolen des Clients
  build.mjs   legt Code, Bilder und Lizenzen in den Ordner des Addons
  tests/      das fertige Addon zwischen nachgestelltem Stream Deck und OpenSpeak
  io.github.bonkersger.openspeak.sdPlugin/
    manifest.json, de.json, imgs/
scripts/build-streamdeck.ps1
```

- Node.js holt das Skript wie `build-web.ps1` nach `.tools` (gemeinsam: `get-node.ps1`).
- Heraus kommt `OpenSpeak-StreamDeck-<Version>.streamDeckPlugin`. Es liegt bei jedem Release neben dem
  Installer. Der Updater des Clients sucht nur nach `OpenSpeak-Setup-*.exe` und wird davon nicht gestört.
- Einen Weg für automatische Updates außerhalb von Elgatos Marketplace nennt die Doku nicht. Ein
  neues Addon installiert man also selbst; nötig ist das nur, wenn sich am Addon etwas ändert.
- Deutsch und Englisch, je nach Sprache des Stream Decks.

## Tests

**Automatisch:** alle Befehle, Ablehnungen und Zustände über eine echte Pipe; Erlaubnis erteilt, verweigert
und noch offen; kaputte, zu lange und unbekannte Nachrichten; Auswahl des Fensters mit eigenen
Testfenstern; das Addon gegen eine nachgestellte Pipe, auch mit Neustart von OpenSpeak;
`streamdeck validate` für das Paket.

**Von Hand, mit deinem Stream Deck Mini:** installieren, alle Tasten, Umschalten im Fenster und an
der Taste im Wechsel, ein Spiel und einen Browser teilen, OpenSpeak beenden und starten.

### Erst am Gerät zu klären

- ob ein Doppelklick auf die `.streamDeckPlugin`-Datei zum Installieren reicht (die Doku sagt nur, dass
  man sie direkt weitergeben kann)
- ob Spiele im exklusiven Vollbild ein Bild liefern; sonst müssen sie auf „randloses Fenster“ stehen
- ob die Tasten auf dem kleinen Display gut lesbar sind

## Schritte

1. **Client** (gebaut): Pipe, Erlaubnis, Teilen des Programms im Vordergrund, automatische Tests. Prüfbar ganz
   ohne Stream Deck.
2. **Addon** (gebaut): fünf Tasten mit Bildern, Paket zum Installieren. Danach testest du am Stream Deck Mini.
3. **Release** (0.1.32): Bau in GitHub Actions, Datei am Release, Abschnitt im README.
4. **Später, nach Bedarf**: Einstellungen je Taste (Qualität, Ton, ganzer Bildschirm statt Programm),
   Regler für Lautstärken, Marketplace.

Ohne Client ab 0.1.32 bleiben die Tasten grau.

## Entschieden am 22.12.2026

- OpenSpeak fragt einmal um Erlaubnis.
- Drücken auf „Bildschirm“ beendet das Teilen immer. Zum Tauschen gibt es die eigene Taste „Wechseln“.
- Kennung `io.github.bonkersger.openspeak`; sie lässt sich nach der Veröffentlichung nicht mehr ändern.
- Verteilt wird vorerst nur über GitHub, nicht über Elgatos Marketplace.

## Quellen

Elgato: [Manifest](https://docs.elgato.com/streamdeck/sdk/references/manifest/),
[Tasten](https://docs.elgato.com/streamdeck/sdk/guides/keys/),
[Nachrichten](https://docs.elgato.com/streamdeck/sdk/references/websocket/plugin/),
[Umgebung](https://docs.elgato.com/streamdeck/sdk/introduction/plugin-environment/),
[Verteilung](https://docs.elgato.com/streamdeck/sdk/introduction/distribution/),
[Gestaltung](https://docs.elgato.com/streamdeck/sdk/style-guide/plugin-guidelines/)
