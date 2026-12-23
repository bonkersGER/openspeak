# Plan: Webclient für OpenSpeak

Stand: 23.12.2026, nach Version 0.1.36. Ersetzt den Plan vom 20.12.2026. Alle drei Schritte sind gebaut
und mit künstlichem Ton geprüft; der Versuch mit echten Mikrofonen steht aus.

## Ziel

Auf einer LAN-Party ohne Installation mitreden:

1. `10.0.0.5:9870` in den Browser tippen und die Zertifikatswarnung einmal bestätigen
2. Namen eingeben, auf „Beitreten“ klicken, Mikrofon erlauben
3. Sprechen

Der Webclient ist der schnelle Einstieg, kein Ersatz für den Windows-Client. Wer mehr will, findet
auf der Seite den Link zum Installer.

## Umfang von Version 1

| Dabei | Nicht dabei |
|---|---|
| Name, Serverpasswort falls nötig; beim nächsten Mal ist der Name schon da | Konten, Import und Export von Profilen |
| Channels mit den Leuten darin, wechseln, auch mit Channel-Passwort | Channels anlegen, Leute verschieben, kicken, bannen |
| Sprechen und bis zu 12 Leute gleichzeitig hören | Flüstern, Priority Speaker |
| Sprachaktivierung mit Regler, Push-to-Talk bei Tab im Vordergrund | globale Tasten (kann kein Browser) |
| Mikrofon und Ton stummschalten, Gesamtlautstärke, Wahl des Mikrofons | Lautstärke je Person |
| Anzeige, wer spricht und wer stumm ist | Bildschirme, Webcams, Dateien |
| einfacher Text-Chat im Channel und privat | Icons, Skins, automatische Abwesenheit |
| neu verbinden nach Abbruch, aber nicht nach Kick oder Bann | eigene Ansicht für Handys |
| Deutsch und Englisch | |

Der Chat ist dabei, weil Nachrichten an Webnutzer sonst unbemerkt verschwinden: Der Absender sieht
seine Nachricht als zugestellt, auch wenn der Browser sie nicht anzeigt.

## Aufbau: im Server statt im eigenen Container

Der erste Plan sah einen eigenen Container vor, der `/ws` an den Server weiterreicht. Für das neue Ziel
ist es besser, wenn der Server die Seite selbst ausliefert, so wie heute schon `/admin/`:

```
Browser ──HTTPS + WSS, TCP 9870──> openspeak-server
   └──────── Sprache, UDP 9871 ────────┘
```

- **Nichts zusätzlich einzurichten.** Gleiche Adresse, gleicher Port, eine Zertifikatswarnung. Das geht
  auch bei Servern ohne Docker.
- **Der Server sieht die echten Adressen.** Hinter einem weiterreichenden Container teilen sich alle
  Webnutzer die Limits einer Adresse (30 Logins pro Minute, 100 neue Profile pro Stunde), und
  Bann-Regeln für Adressen träfen alle.
- **Seite und Server passen immer zusammen**, weil sie dieselbe Version haben.
- **Viel weniger zu bauen:** kein eigenes Programm, kein zweites Image, kein festes Docker-Netz.

Dagegen spricht: Ein Update der Seite braucht ein Update des Servers. Und die Seite läuft unter derselben
Adresse wie die Verwaltung. Deren Login liegt im `sessionStorage`, also je Tab; die Verwaltung öffnet den
Webclient deshalb immer in einem neuen Tab mit `noopener`. Dazu bleibt die strenge
`Content-Security-Policy`, und Texte anderer Leute werden nie als HTML eingesetzt.

## Gemessen

Auf der Entwicklungs-VM, über die LAN-Adresse, mit künstlichem Mikrofon:

| Frage | Ergebnis |
|---|---|
| Geht das Mikrofon mit dem selbst erstellten Zertifikat? | in Edge ja, nachdem die Warnung weggeklickt ist; WebSocket ebenso |
| Nimmt der Server ein im Browser erzeugtes Profil an? | ja, ohne Änderung am Server |
| Wie lange dauert es vom Login bis zur Sprachverbindung? | rund 0,15 s |
| Sind mehrere Sprecher richtig zugeordnet? | ja, drei gleichzeitig |
| Hören sich Edge, Firefox und der Windows-Client gegenseitig? | ja, in alle Richtungen |
| Schweigt der Browser in Pausen wirklich? | ja, 0 Pakete |
| Fehlt nach einer Pause der Anfang eines Wortes? | nein, wenn ein Browser zuhört |
| Was kostet das an Verzögerung? | rund 20 ms: 80–85 ms statt 63 ms zwischen zwei Browsern |

Chrome selbst, Safari, Handys und echte Mikrofone sind noch nicht ausprobiert.

## Was zu bauen ist

### Server

1. **Nummer des Opus-Formats je Verbindung** (gebaut). `engine.rs` nahm Opus nur unter Nummer 111 an
   und sendete auch so. Chrome und Edge verwenden 111, Firefox 109 und wäre stumm geblieben. Der Server
   merkt sich jetzt die ausgehandelte Nummer je Verbindung; für vorhandene Clients ändert sich nichts.
   Dazu beginnen die Nummern der Sitzungen bei 4, weil 1 bis 3 in den Paketen Flüstern, Bildschirmton
   und Priority Speaker bedeuten.
2. **Seite ausliefern** unter `/talk/` (gebaut). `/` führt dorthin statt nach `/admin/`.
3. **Schalter** auf der Seite „Server“ der Verwaltung, dazu `--no-web-client` (gebaut). Ist der Webclient
   aus, führt `/` wie bisher zur Verwaltung, und auch eine noch offene Seite kommt nicht mehr hinein: Der
   Server lehnt WebSockets mit der Kopfzeile `Origin` ab, die nur Browser schicken. Wer schon verbunden ist,
   bleibt es.
4. **Link in der Übersicht** der Verwaltung, neben dem `openspeak://`-Link (gebaut).

Am Protokoll ändert sich nichts.

### Seite

Eine zweite Seite im Projekt `web/`, mit React, TypeScript und Vite wie die Verwaltung. Damit gelten
Build, Übersetzungsprüfung, Browser-Tests und CI gleich mit. Der Code der Verwaltung wird nicht mitgeladen.

- **Anmeldung:** Der Browser erzeugt beim ersten Besuch einen Ed25519-Schlüssel und behält ihn. So
  erkennt der Server die Person am nächsten Tag wieder, und nach dem Neuladen ersetzt sie sich selbst,
  statt doppelt da zu sein. Davon sieht man nichts außer dem Namensfeld. Browser ohne Ed25519 bekommen
  einen Hinweis.
- **Sprechpausen:** Ein AudioWorklet misst den Pegel, ein Worker (`RTCRtpScriptTransform`) wirft die
  fertigen Pakete weg, solange niemand spricht. Der Ton läuft dafür 25 ms hinter der Messung her, damit
  der Anfang eines Wortes nicht fehlt. Zwei einfachere Wege taugen nicht: Mit `track.enabled = false`
  sendet der Browser Stille weiter und gälte bei allen dauernd als sprechend. `encodings[0].active`
  schaltet das Senden zwar ab, schneidet aber von jedem Wort 13–37 ms weg und verzerrt den Anfang. Das
  Worklet ist auch nötig, weil Browser normale Timer im Hintergrund drosseln, und beim Spielen ist der
  Tab im Hintergrund.
- **Wer spricht**, steht als CSRC in den Paketen; der Browser liefert es über
  `getContributingSources()`.
- **Echo, Rauschen, Pegel** übernimmt der Browser.
- **Nur Opus anbieten**, ohne RED. Sonst schreibt der Server bei jedem Beitritt zwölf Warnungen ins
  Log.
- **Keine Messung der Bandbreite.** Chrome und Edge schicken dafür leere Pakete, die der Server ablehnt;
  bei den Zuhörern fehlen dann Nummern in der Reihe. Die Seite streicht die passenden Zeilen aus ihrem
  Angebot, seitdem lehnt der Server nichts mehr ab.

## Schritte

### 1. Durchstich

Opus-Nummer im Server und eine schlichte Seite: Name, Beitreten, Channel wechseln, stummschalten. Noch
nicht verlinkt, erreichbar unter `https://<server>:9870/talk/`.

Gebaut am 23.12.2026. Abgeschlossen ist der Schritt, wenn mit echten Mikrofonen:

- Chrome, Edge und Firefox in beide Richtungen mit dem Windows-Client sprechen
- der Anfang eines Satzes nach einer Pause nicht abgeschnitten ist
- es weiterläuft, während ein Spiel im Vollbild im Vordergrund ist, mindestens eine Stunde lang

Das geht nicht auf der Entwicklungs-VM, es braucht echte Leute und Mikrofone. Dabei zeigt sich auch, ob
die feste Schwelle von −45 dB als Vorgabe taugt.

### 2. Oberfläche

Alles aus der Tabelle oben, dazu verständliche Meldungen für die Fälle, die auf einer LAN-Party
vorkommen: Mikrofon abgelehnt oder keines da, Name vergeben, Passwort falsch, Server voll, UDP gesperrt.
Ohne Mikrofon kann man trotzdem zuhören.

Gebaut am 23.12.2026. Was dabei zu wissen ist:

- **Neu verbinden:** Das Mikrofon bleibt offen, nur die Verbindung wird neu aufgebaut, nach 1, 2, 5, 10
  und dann alle 30 Sekunden. Danach ist man im selben Channel, genauso stummgeschaltet, und der Chat ist
  noch da. Nach Kick, Bann oder Beitritt in einem zweiten Tab wird nicht neu verbunden.
- **Private Gespräche** hängen an Name und Profil statt an der Sitzung, damit sie einen Abbruch überstehen.
- **Kein Wiedergabegerät:** Firefox startet den Ton nicht, wenn Lautsprecher und Kopfhörer fehlen, und dann
  hört einen auch niemand. Die Seite sagt das nach drei Sekunden.
- **Voreinstellung des Reglers** ist −45 dB wie im Windows-Client.

### 3. Ausliefern

Schalter, Link in der Verwaltung, `/` umstellen, README, Changelog, Browser-Tests in der CI, Update des
Testservers.

Gebaut am 23.12.2026, das Update des Testservers steht aus. Die Browser-Tests laufen in der CI mit Chrome,
und einer mit Firefox, weil dort die Nummer des Opus-Formats eine andere ist. Firefox braucht dafür ein
Wiedergabegerät; auf dem Rechner der CI spielt PulseAudio eines vor.

Für die Tests wichtig: Edge 159 stürzt ab, wenn der Server `127.0.0.1` als Adresse für Sprache nennt.
Der Testserver muss deshalb eine andere Adresse des Rechners verwenden.

### Danach, nur bei Bedarf

In dieser Reihenfolge: Lautstärke je Person, geteilte Bildschirme ansehen, Ansicht für Handys, QR-Code
in der Verwaltung.

## Risiken und Grenzen

| Thema | Folge | Umgang |
|---|---|---|
| Zertifikatswarnung | schreckt Leute ab | kurze Anleitung in der README; wer eine Domain hat, nimmt ein echtes Zertifikat (`--tls-cert`) |
| Push-to-Talk im Spiel | geht nicht, der Browser sieht die Taste nur im eigenen Tab | Sprachaktivierung ist Standard, Hinweis bei der Auswahl |
| Laute Halle | Sprachaktivierung öffnet durch die Nachbarn | Regler mit Pegelanzeige, Vorgabe in Schritt 1 ermitteln |
| Safari und iPhone | WebSockets mit selbst erstelltem Zertifikat sind dort möglicherweise gesperrt | nicht zugesagt; einmal ausprobieren |
| Gebundene Logins (seit 0.1.31) | Browser können den Schlüssel des Zertifikats nicht sehen. Ein Profil aus dem Windows-Client würde deshalb abgelehnt, und mit `--refuse-old-logins` jeder Webnutzer | kein Import von Profilen; mit dieser Option ist der Webclient aus |
| Browserdaten gelöscht oder privates Fenster | neues Profil, zugeteilte Gruppen sind weg | für Gäste egal, wer Rechte braucht, nimmt den Windows-Client |
| Viele Gäste | jeder Browser legt ein Konto an, wie heute jeder Windows-Client | nichts nötig |

## Entschieden am 23.12.2026

- Der Server liefert die Seite selbst aus, kein eigener Container.
- Der Webclient ist standardmäßig an. Wer nicht jeden hereinlassen will, setzt ein Serverpasswort.
- `/` führt zum Webclient, die Verwaltung bleibt unter `/admin/`.
- Einfacher Text-Chat ist in Version 1 dabei.
