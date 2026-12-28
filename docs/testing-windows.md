# Windows-Client von Hand testen

Diese Liste deckt ab, was die automatischen Tests nicht prüfen können: echte Geräte, zwei
Rechner, Spiele, Ruhezustand und ein frisches Windows. Sie dauert etwa 45 Minuten.

## Vorbereitung

- Zwei Windows-Rechner (A und B), am besten in **verschiedenen Netzen**, zum Beispiel einer
  zu Hause und einer über das Handy. Für einige Punkte reicht ein Rechner.
- Ein Headset, das sich ab- und anstecken lässt (USB oder Bluetooth).
- Ein laufender OpenSpeak-Server, den beide Rechner erreichen.
- Auf beiden Rechnern die neueste `OpenSpeak-Setup-*.exe`.

**Wenn etwas nicht klappt:** Notiere die Nummer des Punkts und die Uhrzeit. Öffne dann
*Einstellungen → Log-Ordner öffnen* und schicke `openspeak.log` mit. Ist OpenSpeak
abgestürzt, fragt es beim nächsten Start danach. Bitte schick dann auch die neueste
`crash-*.dmp`-Datei mit. Beide Dateien bleiben auf deinem Rechner, bis du sie selbst
verschickst.

## 1. Installation auf einem frischen Windows

- [ ] 1.1 Setup starten. Windows warnt vor einem unbekannten Herausgeber („Der Computer wurde
      durch Windows geschützt“). Mit *Weitere Informationen → Trotzdem ausführen* geht es
      weiter. Diese Warnung ist erwartet, solange OpenSpeak nicht signiert ist.
- [ ] 1.2 „Für alle Benutzer“ installieren. OpenSpeak startet am Ende und hat ein deutsches
      Fenster.
- [ ] 1.3 Beim ersten Gespräch fragt Windows **nicht** nach der Firewall.
- [ ] 1.4 *Einstellungen*: Unten links steht die richtige Version.
- [ ] 1.5 Ein Server im selben Netz erscheint nach wenigen Sekunden unter „Im lokalen Netz gefunden“. Ein Klick
      übernimmt die Adresse, und beim ersten Verbinden fragt OpenSpeak, ob man dem Server vertraut.
- [ ] 1.6 Auf einem anderen Rechner „Nur für mich“ installieren und starten: Fragt Windows wegen der Firewall,
      sobald OpenSpeak nach Servern sucht? Findet es sie auch, wenn man ablehnt?

## 2. Sprache mit echten Geräten

- [ ] 2.1 A und B verbinden sich mit dem Server und betreten denselben Channel. Beide hören
      sich klar, ohne Echo und ohne Aussetzer.
- [ ] 2.2 Sprechtaste einstellen (*Einstellungen → Solange ich eine Taste halte*). Gesendet
      wird nur, solange die Taste gedrückt ist.
- [ ] 2.3 Ein **Spiel im Vollbild** starten und dort die Sprechtaste benutzen. Sie
      funktioniert auch, während das Spiel im Vordergrund ist.
- [ ] 2.4 Lautstärke einer Person per Rechtsklick ändern. Das wirkt sofort.
- [ ] 2.5 In den Einstellungen das Headset **ausdrücklich** als Mikrofon und Lautsprecher
      wählen (nicht „Standard“).
- [ ] 2.6 Mitten im Gespräch das Headset **abziehen**. OpenSpeak meldet, dass es nicht
      angeschlossen ist, und nutzt die Standardgeräte. Man hört sich weiter.
- [ ] 2.7 Das Headset wieder **anstecken**. Nach höchstens ein paar Sekunden meldet
      OpenSpeak „Das Mikrofon „…“ wird wieder verwendet“, und der Ton läuft wieder über das
      Headset.
- [ ] 2.8 Ohne gewähltes Gerät („Standard“): Headset ab- und anstecken. Der Ton folgt dem
      Windows-Standardgerät.
- [ ] 2.9 Mitten im Gespräch über den **Pfeil** neben „Mikrofon an“ und „Ton an“ vom Headset auf
      Lautsprecher und Webcam-Mikrofon wechseln und wieder zurück. Beide hören sich nach jedem Wechsel,
      und das Fenster bleibt dabei nicht spürbar stehen. Der Pegel im Menü bewegt sich beim Sprechen,
      und die Regler wirken beim Ziehen. Mit zwei Kameras: bei laufendem Bild über den Pfeil neben der
      Kamera wechseln, B sieht gleich die andere.

## 3. Abwesend

- [ ] 3.1 *Einstellungen → Als abwesend zeigen nach* auf 1 Minute stellen und Maus und Tastatur nicht
      anfassen. Nach einer Minute steht bei B ein Mond neben A, und A ist im Channel „AFK“.
- [ ] 3.2 Die Maus bewegen. A ist wieder im vorherigen Channel.
- [ ] 3.3 Während man spricht, wird man **nicht** abwesend, auch ohne Tastatur.

## 4. Bildschirm teilen

- [ ] 4.1 A teilt den ganzen Bildschirm, B schaut zu. Das Bild ist scharf und folgt
      flüssig.
- [ ] 4.2 Mit **zwei Monitoren** teilt A den zweiten. B sieht den richtigen.
- [ ] 4.3 Mit **Skalierung über 100 %** (*Windows-Einstellungen → Anzeige*, zum Beispiel
      150 %): Das Bild ist vollständig und nicht abgeschnitten.
- [ ] 4.4 A teilt ein einzelnes Fenster und zieht es größer. B sieht das ganze Fenster.
- [ ] 4.5 Bei B mit F11 Vollbild und zurück.

## 5. Dateien

- [ ] 5.1 A zieht eine Datei von etwa 100 MB in den Chat. B klickt *Speichern…*. Die
      Liste zeigt, ob die Datei „direkt“ oder „verschlüsselt über den Server“ läuft. Am Ende
      ist die Datei vollständig (gleiche Größe, lässt sich öffnen).
- [ ] 5.2 Dasselbe mit A und B **im selben Netz**. Dort sollte „direkt“ stehen.
- [ ] 5.3 Einen Dateinamen mit Umlauten und Leerzeichen senden, zum Beispiel
      `Übersicht März 2026.pdf`.
- [ ] 5.4 Eine Übertragung mittendrin bei A abbrechen. Bei B endet sie mit einer Meldung
      und ohne halbe Datei.

## 6. Ruhezustand und Netzwechsel

- [ ] 6.1 A ist verbunden und geht in den **Ruhezustand** (Energie sparen). Nach dem
      Aufwecken verbindet sich A von selbst wieder und hört B.
- [ ] 6.2 A wechselt das Netz, etwa von WLAN zum Handy-Hotspot. A verbindet sich von
      selbst wieder.
- [ ] 6.3 Den Server neu starten, während beide sprechen. Beide sind nach kurzer Zeit wieder
      da.

## 7. Musik-Bot

- [ ] 7.1 Den Beispiel-Bot starten (siehe `docs/bots.md`) und ein Musikstück abspielen.
      Über Kopfhörer klingt es in **Stereo** und ohne Knacken.
- [ ] 7.2 Die Lautstärke des Bots per Rechtsklick ändern, `!pause` und `!resume`. Nach
      `!resume` gibt es höchstens eine kurze Lücke.

## 8. Update und Deinstallation

- [ ] 8.1 Sobald es ein neueres Release gibt: Die Leiste „OpenSpeak … ist verfügbar“
      erscheint, und *Jetzt aktualisieren* installiert es und startet OpenSpeak neu.
- [ ] 8.2 Deinstallieren und die Frage nach den Einstellungen mit „Nein“ beantworten. Nach
      einer neuen Installation sind die Server noch da.

## 9. Channels mit Passwort

- [ ] 9.1 In der Weboberfläche unter *Channels → Zugang* einen Channel beschränken und ihm ein
      Passwort geben. Bei A und B steht dort ein Schloss mit „Passwort“.
- [ ] 9.2 A klickt doppelt darauf, gibt erst ein falsches und dann das richtige Passwort ein, mit
      Häkchen bei „Passwort merken“. A ist im Channel.
- [ ] 9.3 A darf andere verschieben und zieht B hinein. B wird nach nichts gefragt.
- [ ] 9.4 A beendet OpenSpeak, startet es neu und verbindet sich. A ist wieder in dem Channel, ohne
      gefragt zu werden.
- [ ] 9.5 B legt über *Channel erstellen* einen temporären Channel mit Passwort an und ist gleich
      drin. A wird beim Doppelklick nach dem Passwort gefragt und kommt damit hinein.
