# Plan: Kanäle mit Passwort, Kanäle für Gruppen, Verschieben hinein

Stand: 23.12.2026, nach 0.1.33. Schritt 1 bis 6 sind gebaut.

## Kurz

| Schritt | Was | Hängt ab von |
|---|---|---|
| 1 | Verschieben in jeden Kanal, den man selbst betreten darf | – |
| 2 | Server: Kanäle nur für Gruppen | – |
| 3 | Server: Passwort für Kanäle | Schritt 2 |
| 4 | Weboberfläche: Dialog „Zugang“ | 2, 3 |
| 5 | Client: Passwort eingeben und merken | 3 |
| 6 | Temporäre Kanäle mit Passwort | 3, 5 |
| 7 | Doku, Texte, Release | 1–6 |

Jeder Schritt ist ein eigener Commit. Schritt 1 ist klein und kann auch allein erscheinen.

## Vorher (0.1.33)

- **Nur für Gruppen** geht schon, aber umständlich: Kanal „privat machen“, dann unter
  *Berechtigungen* für jede Gruppe bis zu acht Regeln setzen (betreten, sprechen, schreiben …).
- **Passwörter** gibt es nur für den ganzen Server.
- **Verschieben** braucht `move_users` im alten und im neuen Kanal. In privaten Kanälen zählt ein
  serverweites `move_users` nicht. Ein Moderator, der dort hineindarf, kann deshalb trotzdem niemanden
  hineinziehen. Das ist die Lücke, die Schritt 1 schließt.

## So soll es werden

Ein Kanal kann **beschränkt** sein. Dann reicht das allgemeine Recht zum Betreten nicht mehr. Hinein
kommt, wer

1. Administrator ist, oder
2. in einer Gruppe ist, die für diesen Kanal eingetragen ist (oder selbst eingetragen ist), oder
3. das Passwort kennt, falls der Kanal eines hat.

| Eingestellt | Wer hineinkommt |
|---|---|
| nur Gruppen | Mitglieder dieser Gruppen |
| nur Passwort | alle, die es kennen |
| beides | Mitglieder ohne Passwort, alle anderen mit |

- **Administratoren kommen in jeden Kanal**, auch in private und auch gegen ein Verbot. Gemeint sind
  alle mit `manage_permissions`; sie könnten sich das Recht ohnehin selbst geben. In privaten Kanälen
  gelten ihre serverweiten Rechte, damit sie dort auch sprechen können.
- **Für alle anderen gewinnen Verbote.** Wem `join` verboten ist, dem hilft auch das Passwort nicht.
- **Beschränkt ist nur das Betreten.** Sprechen, Schreiben und so weiter gelten drinnen wie im
  übrigen Server. Darum genügt eine Regel je Gruppe.
- **Unterkanäle** sind mit beschränkt. Das Passwort des äußeren Kanals öffnet auch sie. Ist ein
  Unterkanal selbst beschränkt, zählt nur seine eigene Einstellung.
- **„Privat“ bleibt**, für Kanäle, in denen alle Rechte eigene sein sollen.

### Verschieben

> Wer andere verschieben darf, darf das in jeden Kanal, den er selbst betreten darf.

- „Betreten dürfen“ heißt: als Administrator, über eine Gruppe, oder weil man das Passwort in dieser
  Verbindung schon eingegeben hat.
- Wer verschoben wird, braucht weder Recht noch Passwort, wie heute. Geht er wieder hinaus, braucht er
  für die Rückkehr eines von beiden.
- Dasselbe gilt beim Herausziehen aus so einem Kanal.
- Unverändert: Niemand verschiebt jemanden, der höher steht, und ein Verbot von `move_users` gewinnt.
- Drag-and-drop und das Menü „Verschieben nach“ folgen derselben Regel. Der Server schickt jedem seine
  Rechte je Kanal, daher funktioniert das auch mit älteren Clients.

## Entscheidungen

Entschieden am 23.12.2026:

1. **Administratoren** kommen immer in jeden Kanal.
2. **Gruppen und Passwort zusammen:** Mitglieder kommen ohne Passwort hinein, andere mit.
3. **Passwort wird geändert:** Wer im Kanal ist, bleibt drin und braucht das neue erst beim nächsten
   Betreten. So ist es auch, wenn ein Kanal zum ersten Mal ein Passwort bekommt. Wird es entfernt,
   müssen die hinaus, die nur damit hineinkamen.
4. **Temporäre Kanäle mit Passwort** (Schritt 6): ja.

## Schritt 1: Verschieben, wohin man selbst darf

- [x] `Access::decide` in `access.rs`: Ein `move_users` von weiter oben zählt in einem privaten Kanal,
      wenn die Person dort `join` hat. Ein Verbot gewinnt weiter. Damit stimmen Server, Liste der
      Rechte an die Clients und die Erklärung in der Weboberfläche ohne weitere Änderung.
- [x] Ebenda: Administratoren haben immer `join`, und ihre serverweiten Rechte zählen auch in privaten
      Kanälen.
- [x] Tests: mit `join` geht es hinein und hinaus, ohne nicht, mit Verbot nicht, höher Stehende nicht.
      Der Client bekommt `move_users` für den Kanal gemeldet, danach richtet sich das Ziehen.

**Fertig, wenn** ein Moderator mit Zutritt jemanden per Drag-and-drop hinein- und wieder
herausziehen kann und einer ohne Zutritt nicht.

## Schritt 2: Kanäle nur für Gruppen (Server)

- [x] Migration für SQLite und PostgreSQL: `channel.restricted`, voreingestellt aus. Bestehende Kanäle
      ändern sich nicht.
- [x] `Access::decide`: In einem beschränkten Kanal zählt `join` von weiter oben nicht, `move_users`
      nur mit Zutritt (wie Schritt 1). Alle anderen Rechte zählen normal.
- [x] `PUT /api/v1/channels/{id}/access` stellt offen, beschränkt oder privat samt Gruppen in **einer**
      Transaktion ein, damit der Kanal nie kurz offen steht. Braucht `manage_permissions`, wie heute
      „privat machen“. Ein Eintrag im Audit-Log. Regeln zum Betreten, die alle oder andere Gruppen in
      diesem Kanal hatten, fallen dabei weg.
- [x] Der erste Kanal kann nicht beschränkt werden, weil dort alle ankommen.
- [x] Wer sein Recht verliert, während er im Kanal ist, kommt wie heute in den ersten Kanal.
- [x] **Backup:** `restricted` sichern und wiederherstellen. Ältere Server würden das Feld übergehen und
      den Kanal öffnen. Backups mit beschränkten Kanälen bekommen deshalb die Formatnummer 2, die ältere
      Server ablehnen.

**Fertig, wenn** Tests zeigen: Mitglied hinein, Fremder nicht, Unterkanal ebenso, Verbot gewinnt,
Neustart und Wiederherstellen erhalten die Beschränkung.

## Schritt 3: Passwort (Server)

- [x] Migration: `channel.password_hash`. Gespeichert wird nur der Argon2-Hash, 4 bis 128 Zeichen wie
      beim Serverpasswort. Weder Passwort noch Hash stehen im Audit-Log oder in einer Antwort der API.
- [x] Protokoll, verträglich mit älteren Versionen:
  - `join` bekommt ein optionales `password`.
  - `Channel` bekommt `password: true`, wenn ein Passwort hineinführt, auch bei Unterkanälen.
  - Neuer Fehler `channel_password`: fehlt oder ist falsch.
- [x] Die Prüfung läuft in `server.rs` außerhalb der Sperre des Hubs, weil sie absichtlich langsam ist.
      Danach wird unter der Sperre noch einmal geprüft, ob Passwort und Rechte noch dieselben sind.
- [x] **Raten begrenzen:** 10 falsche je Minute und Adresse, mit eigenem Zähler, damit sich niemand
      dadurch vom Login aussperrt. Ein Versuch ohne Passwort zählt nicht.
- [x] Die Sitzung merkt sich geöffnete Kanäle, bis das Passwort sich ändert. Danach schickt der Server
      die Rechte neu, dann mit `join` und gegebenenfalls `move_users`. So klappen auch die Rückkehr aus
      dem AFK-Kanal und das Anlegen von Unterkanälen.
- [x] Achtung beim Verschieben: Die Rechte werden heute je Konto geprüft, einmal im Hub und noch einmal
      beim Eintrag ins Audit-Log (`Change::Move` in `store.rs`). Beide müssen wissen, was die Sitzung
      geöffnet hat.
- [x] Python-Bibliothek für Bots: `join(channel_id, password=None)`.

**Fertig, wenn** Tests zeigen: ohne, mit falschem und mit richtigem Passwort; Begrenzung greift;
geändertes Passwort sperrt wieder; Verschieben erst nach der Eingabe; das Backup behält das Passwort.

## Schritt 4: Weboberfläche

Unter *Kanäle* ersetzt „Zugang…“ die Knöpfe „Privat machen“ und „Öffentlich machen“:

```
Zugang zu „Clan“
  ( ) Offen: alle, die Kanäle betreten dürfen
  (•) Beschränkt
        Gruppen        [x] Clan  [ ] Moderator
        Passwort       [ Gesetzt. Zum Ändern neu eingeben. ]
                       [ ] Passwort entfernen
                       Mitglieder der Gruppen und Administratoren brauchen es nicht.
  ( ) Privat: alle Rechte einzeln unter Berechtigungen
                                        [Abbrechen] [Speichern]
```

- [x] Beschränkt ohne Gruppe und ohne Passwort heißt: nur Administratoren. Der Dialog sagt das dazu.
- [x] Einzelne Konten mit eigener Regel werden angezeigt, geändert werden sie unter *Berechtigungen*.
- [x] Spalte *Zugang* zeigt zum Beispiel „Clan oder Passwort“. *Berechtigungen* und *Server*
      weisen auf die Beschränkung hin.
- [x] Beim Verschieben in der Weboberfläche zählt nur der Zutritt über Gruppen. Sonst erscheint eine
      verständliche Meldung.
- [x] Playwright-Tests und deutsche Texte.

## Schritt 5: Client

- [x] Kanäle mit Passwort zeigen das Schloss und „Passwort“ statt „kein Zugang“. Sind sie geöffnet,
      sehen sie aus wie andere, der Tooltip nennt das Passwort.
- [x] Doppelklick oder „Kanal betreten“ fragt nach dem Passwort. Bei einem falschen kommt die Frage mit
      Hinweis wieder.
- [x] Solange OpenSpeak läuft, merkt es sich das Passwort für das Wiederverbinden. Mit „Passwort merken“
      auch darüber hinaus, unter Windows verschlüsselt wie das Serverpasswort. Es gehört zu genau einem
      Server und wird vergessen, wenn es nicht mehr stimmt.
- [x] Wer beim Verbinden in seinen letzten Kanal zurückkehrt und das Passwort nicht (mehr) kennt, bleibt
      im ersten Kanal und liest im Chat, warum. Gefragt wird erst beim Doppelklick.
- [x] Drag-and-drop braucht keinen neuen Code, nur Tests: Ziel gesperrt vor der Eingabe, frei danach.
- [x] Bilder in allen Skins, deutsche Texte.

## Schritt 6: Temporäre Kanäle mit Passwort

- [x] Optionales Passwort im Dialog „Kanal erstellen“ und in `create_channel`, nur für temporäre Kanäle.
- [x] Es liegt als Hash im Speicher und verschwindet mit dem Kanal. Wer ihn anlegt, ist gleich drin.
- [x] Zusätzlich gelten die Rechte des Kanals außen herum. Ohne Datenbank geht es auch.
- [x] Hat der Kanal außen herum selbst ein Passwort, fragt der Client erst danach und dann nach dem
      eigenen. Der Titel der Frage nennt den Kanal, dessen Passwort gemeint ist.
- [x] Das Feld erscheint nur, wenn der Server es kann (`temporary_passwords`). Ältere würden das
      Passwort übergehen und jeden hineinlassen.

## Schritt 7: Abschluss

- [ ] `permissions.md`, `protocol.md`, `api.md`, `bots.md`, Einträge in `CHANGELOG.md` (Englisch).
- [ ] Alle Tests von Server, Web, Client und Bots.
- [ ] Zu zweit ausprobieren: Passwort eingeben, jemanden hineinziehen, Verbindung trennen und
      wiederkommen.

## Ältere Versionen

| | Verhalten |
|---|---|
| Alter Client, neuer Server | Beschränkte Kanäle zeigen Schloss und „kein Zugang“. Mitglieder kommen hinein, ein Passwort lässt sich nicht eingeben. Drag-and-drop folgt den neuen Regeln. |
| Neuer Client, alter Server | Wie heute. |

## Grenzen

- Alle sehen den Kanal und wer darin ist, wie heute. Verstecken ist nicht geplant.
- Wer serverweit flüstern darf, kann auch in einen beschränkten Kanal hineinflüstern, aber nicht
  mithören. Wer das nicht will, nimmt „Privat“.
- Wer das Passwort kennt, kann es weitersagen. Für feste Kreise sind Gruppen besser.
- Passwörter legt nur fest, wer `manage_permissions` hat. Reichte `manage_channels`, könnte sich ein
  Moderator mit einem neuen Passwort selbst Zutritt zu einem Gruppenkanal verschaffen.
