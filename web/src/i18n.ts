// The texts of the administration, see `translator`.

import { locale, translator } from "./language";

const de = {
  // Login and frame
  "Log in": "Anmelden",
  "Log out": "Abmelden",
  Account: "Konto",
  Password: "Passwort",
  "The voice server's administration. Log in with an account that has a password.":
    "Die Verwaltung des Sprachservers. Melde dich mit einem Konto mit Passwort an.",
  "This connection is not encrypted. Others on the network can read your password.":
    "Diese Verbindung ist nicht verschlüsselt. Andere im Netzwerk können dein Passwort mitlesen.",
  "Your password has been changed. Log in again.":
    "Dein Passwort wurde geändert. Melde dich neu an.",
  Sections: "Bereiche",
  Overview: "Übersicht",
  Accounts: "Konten",
  Bots: "Bots",
  Groups: "Gruppen",
  Channels: "Channels",
  Permissions: "Rechte",
  Bans: "Sperren",
  "Audit log": "Protokoll",
  "My account": "Mein Konto",
  "Loading…": "Wird geladen…",
  // Common
  Name: "Name",
  Cancel: "Abbrechen",
  Create: "Erstellen",
  Rename: "Umbenennen",
  Delete: "Löschen",
  Save: "Speichern",
  Actions: "Aktionen",
  Reason: "Grund",
  "The server cannot be reached.": "Der Server ist nicht erreichbar.",
  // Overview
  "People online": "Personen online",
  "{count} of {max}": "{count} von {max}",
  "Running for": "Läuft seit",
  Version: "Version",
  "Slowest voice packet": "Langsamstes Sprachpaket",
  "Longest time the server needed to pass on a voice packet since it started":
    "Längste Zeit seit dem Start, die der Server zum Weiterleiten eines Sprachpakets gebraucht hat",
  "{count} d": "{count} T.",
  "{count} h": "{count} Std.",
  "{count} min": "{count} Min.",
  "Nobody is here": "Niemand da",
  temporary: "temporär",
  "temporary, with a password": "temporär, mit Passwort",
  "microphone off": "Mikrofon aus",
  "sound off": "Ton aus",
  // Accounts
  "New account": "Neues Konto",
  "At least 8 characters. Pass it on, and let the person change it here.":
    "Mindestens 8 Zeichen. Gib es weiter und lass die Person es hier ändern.",
  Status: "Status",
  Active: "Aktiv",
  Disabled: "Deaktiviert",
  Filter: "Filtern",
  "No accounts match.": "Keine passenden Konten.",
  "Change groups": "Gruppen ändern",
  "Groups of {name}": "Gruppen von {name}",
  "Reset password": "Passwort zurücksetzen",
  "Last seen": "Zuletzt da",
  Profile: "Profil",
  "Password account": "Konto mit Passwort",
  "People in the voice client come with a profile and are listed here on their first visit. Give them groups to give them rights.":
    "Leute im Sprachprogramm kommen mit einem Profil und stehen hier ab ihrem ersten Besuch. Gib ihnen Gruppen, um ihnen Rechte zu geben.",
  "Hand over": "Übergeben",
  "Hand over {name}": "{name} übergeben",
  "New profile": "Neues Profil",
  "Somebody who lost their profile, for example with a new computer, comes back as a new profile. Here the new profile gets the name, groups and bans of the old one. The new profile's own entry is removed, and the old key no longer works.":
    "Wer sein Profil verloren hat, etwa mit einem neuen Computer, kommt als neues Profil wieder. Hier bekommt das neue Profil Namen, Gruppen und Sperren des alten. Der eigene Eintrag des neuen Profils wird entfernt, und der alte Schlüssel gilt nicht mehr.",
  "Compare the fingerprint with the one the person sees in the settings of their client.":
    "Vergleiche den Fingerabdruck mit dem, den die Person in den Einstellungen ihres Programms sieht.",
  "No other profile is there yet. Let the person connect once with the new computer.":
    "Es gibt noch kein anderes Profil. Lass die Person sich einmal mit dem neuen Computer verbinden.",
  // Load on the overview
  now: "jetzt",
  "As a table": "Als Tabelle",
  Time: "Zeit",
  "The load of the server is shown here once it has been measured for a little while.":
    "Die Auslastung des Servers erscheint hier, sobald sie eine Weile gemessen wurde.",
  "Load during the last hour": "Auslastung in der letzten Stunde",
  "Refused, or not delivered because too many talked at once. Should be 0.":
    "Abgelehnt oder nicht zugestellt, weil zu viele gleichzeitig sprachen. Sollte 0 sein.",
  "Lost voice packets": "Verlorene Sprachpakete",
  "Many can mean that somebody is guessing passwords.":
    "Viele können bedeuten, dass jemand Passwörter errät.",
  "Failed logins": "Fehlgeschlagene Anmeldungen",
  Connected: "Verbunden",
  People: "Menschen",
  "Voice packets": "Sprachpakete",
  "per second": "pro Sekunde",
  Received: "Empfangen",
  Sent: "Gesendet",
  "Time to pass on voice": "Zeit für die Weiterleitung",
  "99 % of packets within": "99 % der Pakete innerhalb von",
  "99 %": "99 %",
  Bandwidth: "Bandbreite",
  "Shared screens": "Geteilte Bildschirme",
  "Files through the relay": "Dateien über das Relay",
  Processor: "Prozessor",
  "share of all cores": "Anteil aller Kerne",
  "Whole machine": "Ganzer Rechner",
  "Memory of the server": "Arbeitsspeicher des Servers",
  "Memory of the machine": "Arbeitsspeicher des Rechners",
  "In use by all programs on the server's machine.":
    "Von allen Programmen auf dem Rechner des Servers belegt.",
  "{used} of {total} GB": "{used} von {total} GB",
  Network: "Netzwerk",
  "of the machine; in Docker, of the container": "des Rechners; unter Docker des Containers",
  // Bots
  "New bot": "Neuer Bot",
  "Key of {name}": "Schlüssel von {name}",
  "Copy it now: it is shown only this once. The bot logs in with it instead of a password.":
    "Kopiere ihn jetzt: Er wird nur dieses eine Mal angezeigt. Der Bot meldet sich damit statt mit einem Passwort an.",
  Key: "Schlüssel",
  Copy: "Kopieren",
  Copied: "Kopiert",
  Done: "Fertig",
  "New key": "Neuer Schlüssel",
  "New key for {name}?": "Neuer Schlüssel für {name}?",
  "The old key stops working at once, and the bot is disconnected.":
    "Der alte Schlüssel gilt sofort nicht mehr, und der Bot wird getrennt.",
  "Delete the bot {name}?": "Den Bot {name} löschen?",
  "Its key and permissions are lost.": "Sein Schlüssel und seine Rechte gehen verloren.",
  "Bots are programs that join like people. They have the permissions of their groups.":
    "Bots sind Programme, die wie Menschen beitreten. Sie haben die Rechte ihrer Gruppen.",
  "No bots yet.": "Noch keine Bots.",
  "Bot created": "Bot erstellt",
  "Bot key renewed": "Bot-Schlüssel erneuert",
  "New password for {name}": "Neues Passwort für {name}",
  "New password": "Neues Passwort",
  "Anybody logged in to this page or connected with the old password is logged out.":
    "Wer mit dem alten Passwort auf dieser Seite angemeldet oder verbunden ist, wird abgemeldet.",
  Disable: "Deaktivieren",
  Enable: "Aktivieren",
  Ban: "Sperren",
  "Ban {name}": "{name} sperren",
  "Delete the account {name}?": "Das Konto {name} löschen?",
  "Its permissions are lost, and others can then use the name. If it is banned, the ban ends as well.":
    "Seine Rechte gehen verloren, und andere können den Namen dann benutzen. Ist es gebannt, endet auch der Bann.",
  "Handed over to a new profile": "An ein neues Profil übergeben",
  // Several at once
  "Select {name}": "{name} auswählen",
  "Select everybody in {name}": "Alle in {name} auswählen",
  "Select all that are shown": "Alle angezeigten auswählen",
  Selected: "Ausgewählt",
  "Selected: {count}": "Ausgewählt: {count}",
  "With everybody selected": "Mit allen Ausgewählten",
  "Clear selection": "Auswahl aufheben",
  "Not done for {names}: {reason}": "Nicht erledigt für {names}: {reason}",
  "Groups of these accounts": "Gruppen dieser Konten",
  "Leave as it is": "So lassen",
  Add: "Hinzufügen",
  "Screens of these people": "Bildschirme dieser Personen",
  "What the screen of each of them may use, whatever their groups or the server allow.":
    "So viel darf der Bildschirm von jeder dieser Personen nutzen, egal was ihre Gruppen oder der Server erlauben.",
  "Ban these people": "Diese Personen sperren",
  "Delete these accounts?": "Diese Konten löschen?",
  "Their permissions are lost, and others can then use the names. If one of them is banned, the ban ends as well.":
    "Ihre Rechte gehen verloren, und andere können die Namen dann benutzen. Ist eines davon gebannt, endet auch der Bann.",
  "Disable these accounts?": "Diese Konten deaktivieren?",
  "Enable these accounts?": "Diese Konten aktivieren?",
  "Whoever of them is connected is disconnected, and nobody of them gets in until the account is enabled again.":
    "Wer davon verbunden ist, wird getrennt, und niemand davon kommt herein, bis das Konto wieder aktiviert ist.",
  "Afterwards they can log in again.": "Danach können sie sich wieder anmelden.",
  "Move these people": "Diese Personen verschieben",
  "Remove these people from the server?": "Diese Personen vom Server entfernen?",
  // Groups
  "New group": "Neue Gruppe",
  Members: "Mitglieder",
  "Rename {name}": "{name} umbenennen",
  "Delete the group {name}?": "Die Gruppe {name} löschen?",
  "Members lose the permissions they have through it. Denied permissions of the group are lifted as well.":
    "Mitglieder verlieren die Rechte, die sie durch sie haben. Auch Verbote der Gruppe entfallen.",
  // Channels
  "New channel": "Neuer Channel",
  "New subchannel": "Neuer Subchannel",
  "New subchannel in {name}": "Neuer Subchannel in {name}",
  Move: "Verschieben",
  "Move {name}": "{name} verschieben",
  Into: "Wohin",
  "Top level": "Oberste Ebene",
  "Afterwards the permissions of its new place count.": "Danach gelten die Rechte des neuen Orts.",
  "Permissions of {name} apply": "Rechte von {name} gelten",
  "All its subchannels are deleted as well. People in them are moved to the first channel, and their permissions are lost.":
    "Auch alle Subchannels werden gelöscht. Wer darin ist, kommt in den ersten Channel, und ihre Rechte gehen verloren.",
  Access: "Zugang",
  "Server-wide permissions apply": "Serverweite Rechte gelten",
  "Private: only its own permissions apply": "Privat: nur eigene Rechte gelten",
  "Restricted: only some groups can join": "Beschränkt: nur bestimmte Gruppen kommen hinein",
  "Restricted: only some groups can join, or whoever knows the password":
    "Beschränkt: nur bestimmte Gruppen kommen hinein oder wer das Passwort kennt",
  "Restricted: only administrators": "Beschränkt: nur Administratoren",
  "Restricted: {who}": "Beschränkt: {who}",
  // At the end of "Clan or password".
  password: "Passwort",
  "Access to {name}": "Zugang zu {name}",
  "Open: whoever may join channels on this server": "Offen: alle, die auf diesem Server Channels betreten dürfen",
  "Open: whoever gets into {name}": "Offen: alle, die in {name} hineinkommen",
  "Restricted: some groups, or whoever knows a password": "Beschränkt: bestimmte Gruppen oder wer ein Passwort kennt",
  "Private: every permission on its own, under Permissions": "Privat: alle Rechte einzeln, einzustellen unter Rechte",
  "Users arrive here, so this channel cannot be restricted.":
    "Hier kommen alle an, deshalb lässt sich dieser Channel nicht beschränken.",
  "Groups that get in": "Gruppen, die hineinkommen",
  "Also let in by a rule of their own: {who}. You can change that under Permissions.":
    "Außerdem kommen durch eine eigene Regel hinein: {who}. Das änderst du unter Rechte.",
  "Lets in everybody else who knows it. These groups and administrators do not need it.":
    "Damit kommen auch alle anderen hinein, die es kennen. Diese Gruppen und Administratoren brauchen es nicht.",
  "Set. Type another one to change it.": "Gesetzt. Zum Ändern neu eingeben.",
  None: "Keins",
  "Remove the password": "Passwort entfernen",
  "Like this, only administrators get in.": "So kommen nur Administratoren hinein.",
  "Whoever is inside and no longer gets in goes to the first channel. With a new password everybody stays, and needs it the next time.":
    "Wer darin ist und nicht mehr hineindarf, kommt in den ersten Channel. Bei einem neuen Passwort bleiben alle drin und brauchen es erst beim nächsten Mal.",
  "The password of the channel is removed.": "Das Passwort des Channels wird entfernt.",
  "Users arrive here": "Hier kommen alle an",
  "People who are away go here": "Abwesende kommen hierher",
  "Use for people who are away": "Für Abwesende verwenden",
  "Stop using for people who are away": "Nicht mehr für Abwesende",
  "Afterwards only people with a permission for this channel can join, and admins. Set it up under Permissions.":
    "Danach kommen nur noch Personen mit einem Recht für diesen Channel hinein, und Admins. Richte es unter Rechte ein.",
  "Delete the channel {name}?": "Den Channel {name} löschen?",
  "People in it are moved to the first channel. Its permissions are lost.":
    "Wer darin ist, kommt in den ersten Channel. Seine Rechte gehen verloren.",
  // Permissions
  "Who and where": "Wer und wo",
  Who: "Wer",
  Where: "Wo",
  Everyone: "Alle",
  "Whole server": "Ganzer Server",
  "Deny always wins, wherever it is set. Without any rule, the answer is no.":
    "Ein Verbot gewinnt immer, egal wo es steht. Ohne Regel ist es nicht erlaubt.",
  "This channel is private: what is allowed elsewhere does not count here, only what is denied.":
    "Dieser Channel ist privat: Was anderswo erlaubt ist, zählt hier nicht, Verbote schon.",
  "This channel is restricted: being allowed to join elsewhere does not count here, everything else does. Choose groups and a password under Channels.":
    "Dieser Channel ist beschränkt: Das Recht zum Betreten von anderswo zählt hier nicht, alles andere schon. Gruppen und Passwort wählst du unter Channels.",
  "only with the password": "nur mit dem Passwort",
  "The rules for {name} count here as well.": "Die Regeln für {name} gelten auch hier.",
  Permission: "Recht",
  Rule: "Regel",
  Allow: "Erlauben",
  Deny: "Verbieten",
  "No rule": "Keine Regel",
  Result: "Ergebnis",
  Allowed: "Erlaubt",
  "Not allowed": "Nicht erlaubt",
  "no rule allows it": "keine Regel erlaubt es",
  "through {rule}": "durch {rule}",
  "All rules": "Alle Regeln",
  Edit: "Bearbeiten",
  "Join channels": "Channels betreten",
  "Speak in channels": "In Channels sprechen",
  "Whisper to people and channels": "Personen und Channels anflüstern",
  "Write messages": "Nachrichten schreiben",
  "Share the screen": "Bildschirm teilen",
  "Show the webcam": "Webcam zeigen",
  "Send files": "Dateien senden",
  "Speak with priority": "Mit Vorrang sprechen",
  "Create, rename and delete channels": "Channels erstellen, umbenennen und löschen",
  "Move people": "Personen verschieben",
  "Create temporary channels": "Temporäre Channels erstellen",
  "Remove people from the server": "Personen vom Server entfernen",
  "Ban people": "Personen sperren",
  "Manage accounts": "Konten verwalten",
  "Manage groups and permissions": "Gruppen und Rechte verwalten",
  "Read the audit log": "Protokoll lesen",
  "Whoever has this can get every other permission.":
    "Wer das hat, kann sich jedes andere Recht verschaffen.",
  // Bans
  "Nobody is banned.": "Niemand ist gesperrt.",
  Applies: "Gilt für",
  Until: "Bis",
  Duration: "Dauer",
  Forever: "Für immer",
  "1 hour": "1 Stunde",
  "1 day": "1 Tag",
  "1 week": "1 Woche",
  "Lift ban": "Aufheben",
  "Optional, shown to the person": "Optional, wird der Person angezeigt",
  "A ban holds the profile of a person, whatever name they use. It does not hold somebody who comes back with a new profile. Ban in the voice client or under Accounts.":
    "Eine Sperre gilt für das Profil einer Person, egal welchen Namen sie nutzt. Wer mit einem neuen Profil wiederkommt, wird nicht aufgehalten. Sperren geht im Sprachprogramm oder unter Konten.",
  // Audit log
  When: "Wann",
  "Who did it": "Von wem",
  What: "Was",
  Details: "Einzelheiten",
  "Show older entries": "Ältere Einträge anzeigen",
  "server console": "Serverkonsole",
  "Account created": "Konto erstellt",
  "Password changed": "Passwort geändert",
  "Account disabled": "Konto deaktiviert",
  "Account enabled": "Konto aktiviert",
  "Account deleted": "Konto gelöscht",
  "Added to group": "Zur Gruppe hinzugefügt",
  "Removed from group": "Aus der Gruppe entfernt",
  "Group created": "Gruppe erstellt",
  "Group renamed": "Gruppe umbenannt",
  "Group deleted": "Gruppe gelöscht",
  "Channel created": "Channel erstellt",
  "Channel renamed": "Channel umbenannt",
  "Channel made private": "Channel privat gemacht",
  "Channel made public": "Channel öffentlich gemacht",
  "Channel restricted": "Zugang zum Channel beschränkt",
  "new password": "neues Passwort",
  "password removed": "Passwort entfernt",
  "Channel moved": "Channel verschoben",
  "Channel for people who are away chosen": "Channel für Abwesende festgelegt",
  "Channel no longer for people who are away": "Channel nicht mehr für Abwesende",
  "Channel deleted": "Channel gelöscht",
  "Permission allowed": "Recht erlaubt",
  "Permission denied": "Recht verboten",
  "Rule removed": "Regel entfernt",
  Banned: "Gesperrt",
  "Ban lifted": "Sperre aufgehoben",
  "Removed from the server": "Vom Server entfernt",
  "Moved to another channel": "In einen anderen Channel verschoben",
  "from {from} to {to}": "von {from} nach {to}",
  "new name: {name}": "neuer Name: {name}",
  // My account
  "Change password": "Passwort ändern",
  "Current password": "Aktuelles Passwort",
  "At least 8 characters.": "Mindestens 8 Zeichen.",
  "Repeat new password": "Neues Passwort wiederholen",
  "The new passwords are different.": "Die neuen Passwörter sind verschieden.",
  "What you may do": "Was du darfst",
  "This applies to the whole server. Single channels can differ.":
    "Das gilt für den ganzen Server. Einzelne Channels können abweichen.",
  // Authenticator app
  "Authenticator app": "Authenticator-App",
  "Off. With an app such as Aegis, Google Authenticator or Microsoft Authenticator, logging in here also needs a code that changes every 30 seconds. A stolen password is then not enough.":
    "Aus. Mit einer App wie Aegis, Google Authenticator oder Microsoft Authenticator braucht die Anmeldung hier zusätzlich einen Code, der sich alle 30 Sekunden ändert. Ein gestohlenes Passwort reicht dann nicht mehr.",
  "On: logging in here needs a code from your app after the password.":
    "An: Die Anmeldung hier braucht nach dem Passwort einen Code aus deiner App.",
  "Set up": "Einrichten",
  "Turn on": "Einschalten",
  "Turn off": "Ausschalten",
  "1. Scan the code with the app.": "1. Scanne den Code mit der App.",
  "QR code for the authenticator app": "QR-Code für die Authenticator-App",
  "Or type in this key:": "Oder tippe diesen Schlüssel ein:",
  "2. Enter the code the app shows now, and your password.":
    "2. Gib den Code ein, den die App gerade zeigt, und dein Passwort.",
  "Code from the app": "Code aus der App",
  "Code from the authenticator app": "Code aus der Authenticator-App",
  "The authenticator app is set up. Log in again, with the next code from it.":
    "Die Authenticator-App ist eingerichtet. Melde dich neu an, mit dem nächsten Code aus der App.",
  "The authenticator app is turned off. Log in again.":
    "Die Authenticator-App ist ausgeschaltet. Melde dich neu an.",
  App: "App",
  "Turn off app": "App ausschalten",
  "Turn off the authenticator app of {name}?": "Authenticator-App von {name} ausschalten?",
  "For somebody who lost their phone. They then log in with the password alone and can set up the app again. Anybody logged in to this page with the account is logged out.":
    "Für jemanden, der sein Handy verloren hat. Die Anmeldung geht dann wieder nur mit dem Passwort, und die App lässt sich neu einrichten. Wer mit dem Konto auf dieser Seite angemeldet ist, wird abgemeldet.",
  "For another administrator of this page, choose the group Admin. Each administrator then has their own login and can set up an authenticator app under My account.":
    "Für einen weiteren Administrator dieser Seite wähle die Gruppe Admin. Jeder Administrator hat dann eine eigene Anmeldung und kann unter Mein Konto eine Authenticator-App einrichten.",
  "Authenticator app set up": "Authenticator-App eingerichtet",
  "Authenticator app turned off": "Authenticator-App ausgeschaltet",
  // Errors of the server
  "wrong account name or password": "Kontoname oder Passwort ist falsch.",
  "wrong code": "Der Code ist falsch.",
  "too many wrong codes for this account, try again in 15 minutes":
    "Zu viele falsche Codes für dieses Konto. Versuche es in 15 Minuten noch einmal.",
  "Locked for 15 minutes: too many wrong codes, with the right password":
    "15 Minuten gesperrt: zu viele falsche Codes, mit dem richtigen Passwort",
  "somebody not logged in": "jemand ohne Anmeldung",
  "Logged in to the web interface": "An der Weboberfläche angemeldet",
  "wrong code; is the clock of the phone right?":
    "Der Code ist falsch. Geht die Uhr des Handys richtig?",
  "enter the code from your authenticator app": "Gib den Code aus deiner Authenticator-App ein.",
  "no authenticator app is set up": "Es ist keine Authenticator-App eingerichtet.",
  "turn off the authenticator app first, then set up the new one":
    "Schalte erst die alte Authenticator-App aus und richte dann die neue ein.",
  "only accounts with a password log in to the web interface":
    "Nur Konten mit Passwort melden sich in der Weboberfläche an.",
  "too many failed logins, wait a minute": "Zu viele Fehlversuche. Warte eine Minute.",
  "too many wrong passwords for this account, try again in 15 minutes":
    "Zu viele falsche Passwörter für dieses Konto. Versuch es in 15 Minuten wieder.",
  "you are not allowed to do this": "Das darfst du nicht.",
  "this does not exist any more": "Das gibt es nicht mehr.",
  "this name is already in use": "Dieser Name ist schon vergeben.",
  "log in first": "Die Anmeldung ist abgelaufen. Melde dich neu an.",
  "this account is disabled": "Dieses Konto ist deaktiviert.",
  "the database does not answer": "Die Datenbank antwortet nicht.",
  "this server runs without a database and has no accounts":
    "Dieser Server läuft ohne Datenbank und hat keine Konten.",
  "passwords need at least 8 characters": "Passwörter brauchen mindestens 8 Zeichen.",
  "names have 1 to 32 printable characters":
    "Namen haben 1 bis 32 Zeichen, ohne Leerzeichen am Rand.",
  "names of accounts have only ordinary spaces":
    "Namen von Konten enthalten nur gewöhnliche Leerzeichen.",
  "afterwards nobody could manage permissions any more":
    "Danach könnte niemand mehr die Rechte verwalten.",
  "a channel cannot be inside itself": "Ein Channel kann nicht in sich selbst liegen.",
  "channels can be at most 5 levels deep": "Channels können höchstens 5 Ebenen tief liegen.",
  "users arrive in the first channel, so it cannot be deleted":
    "Im ersten Channel kommen alle an, deshalb lässt er sich nicht löschen.",
  "You are banned from this server.": "Du bist auf diesem Server gesperrt.",
  "You are banned from this server: {reason}": "Du bist auf diesem Server gesperrt: {reason}",
  // Server page
  Server: "Server",
  "Channels and people": "Channels und Leute",
  "Actions for {name}": "Aktionen für {name}",
  "Move…": "Verschieben…",
  Mute: "Stummschalten",
  "Let speak again": "Wieder sprechen lassen",
  "Remove…": "Entfernen…",
  "Ban…": "Sperren…",
  Remove: "Entfernen",
  "Remove {name} from the server?": "{name} vom Server entfernen?",
  "They can come back at once. Ban them to keep them out.":
    "Die Person kann sofort wiederkommen. Sperre sie, um sie fernzuhalten.",
  bot: "Bot",
  away: "abwesend",
  Administrator: "Administrator",
  "muted by a moderator": "von Moderation stummgeschaltet",
  "for people who are away": "für Abwesende",
  private: "privat",
  restricted: "beschränkt",
  "restricted, with a password": "beschränkt, mit Passwort",
  "Most people at once": "Höchstens gleichzeitig",
  "Name of the server": "Name des Servers",
  "Announcement to everybody": "Durchsage an alle",
  "Joining in the browser turned on": "Beitreten im Browser eingeschaltet",
  "Joining in the browser turned off": "Beitreten im Browser ausgeschaltet",
  "Joining in the browser was turned off when the server started.":
    "Das Beitreten im Browser wurde beim Start des Servers ausgeschaltet.",
  "the web client was turned off when the server started":
    "Das Beitreten im Browser wurde beim Start des Servers ausgeschaltet",
  "People can join in the browser": "Man kann im Browser beitreten",
  "Whoever opens the address of this server talks along without installing anything. The password for guests counts there as well.":
    "Wer die Adresse dieses Servers öffnet, spricht mit, ohne etwas zu installieren. Das Passwort für Gäste gilt auch dort.",
  "Only OpenSpeak itself gets in. Whoever is connected in the browser stays until they leave.":
    "Nur mit OpenSpeak selbst kommt man herein. Wer im Browser verbunden ist, bleibt, bis er geht.",
  "To join in the browser": "Zum Beitreten im Browser",
  "Whoever opens this address can talk along without installing anything.":
    "Wer diese Adresse öffnet, kann mitsprechen, ohne etwas zu installieren.",
  Send: "Senden",
  "Everybody who is connected sees it, whatever channel they are in.":
    "Alle Verbundenen sehen sie, egal in welchem Channel sie sind.",
  "Sent. People who got it: {count}": "Gesendet. Empfangen von: {count}",
  "messages have 1 to 2000 characters": "Nachrichten haben 1 bis 2000 Zeichen.",
  "Server password": "Serverpasswort",
  "Server password changed": "Serverpasswort geändert",
  "Server password removed": "Serverpasswort entfernt",
  "Remove the server password?": "Serverpasswort entfernen?",
  "Afterwards everybody who can reach the server gets in.":
    "Danach kommt jeder herein, der den Server erreicht.",
  Set: "Setzen",
  Change: "Ändern",
  "Guests need a password. Whoever is connected stays when it changes, but needs the new one to come back.":
    "Gäste brauchen ein Passwort. Wer verbunden ist, bleibt bei einer Änderung da, braucht aber das neue, um wiederzukommen.",
  "Everybody who can reach the server gets in without a password.":
    "Jeder, der den Server erreicht, kommt ohne Passwort herein.",
  "passwords for servers and channels have 4 to 128 characters and no spaces around them":
    "Passwörter für Server und Channels haben 4 bis 128 Zeichen und keine Leerzeichen am Rand.",
  "Link to join": "Link zum Beitreten",
  "Against flooding": "Schutz vor Flooding",
  "Messages and files": "Nachrichten und Dateien",
  "Changes of the channel": "Channel-Wechsel",
  "{what}: how many": "{what}: wie viele",
  "{what}: seconds": "{what}: Sekunden",
  in: "in",
  seconds: "Sekunden",
  "At most so many at once, then one more each time the share of the seconds has passed. 0 for no limit.":
    "Höchstens so viele auf einmal, danach jeweils eine mehr, sobald der entsprechende Teil der Sekunden vergangen ist. 0 für unbegrenzt.",
  "Flood limit for messages changed": "Flood-Grenze für Nachrichten geändert",
  "Flood limit for channel changes changed": "Flood-Grenze für Channel-Wechsel geändert",
  "{count} in {seconds} s": "{count} in {seconds} s",
  "no limit": "unbegrenzt",
  "Opens OpenSpeak on this computer, which joins the server. Send it to others to invite them.":
    "Öffnet OpenSpeak auf diesem Computer und tritt dem Server bei. Schick ihn anderen, um sie einzuladen.",
  "Shown to everybody in the client.": "Wird allen im Client angezeigt.",
  "Server renamed": "Server umbenannt",
  "{count} of at most {max}": "{count} von höchstens {max} verbunden",
  "Drag people onto a channel to move them, all who are ticked together, and channels onto channels to put them inside. Drop a channel here to put it on the top level.":
    "Ziehe Leute auf einen Channel, um sie zu verschieben, alle angehakten zusammen, und Channels auf Channels, um sie hineinzulegen. Lege einen Channel hier ab, um ihn auf die oberste Ebene zu holen.",
  "Mute others": "Andere stummschalten",
  "Change server settings": "Servereinstellungen ändern",
  Muted: "Stummgeschaltet",
  "Allowed to speak again": "Darf wieder sprechen",
  "Most people at once changed": "Höchstzahl gleichzeitiger Leute geändert",
  "The backup has been restored. Log in again.": "Das Backup wurde wiederhergestellt. Melde dich neu an.",
  "Restore a backup?": "Ein Backup wiederherstellen?",
  Restore: "Wiederherstellen",
  "Restore…": "Wiederherstellen…",
  "This file is no backup of OpenSpeak.": "Diese Datei ist kein Backup von OpenSpeak.",
  "Accounts, groups, permissions, channels, bans and the audit log are replaced by those in the file. Everybody connected is disconnected for a moment, and you have to log in again. The state before is kept in a file next to the database.":
    "Konten, Gruppen, Rechte, Channels, Sperren und das Protokoll werden durch die aus der Datei ersetzt. Alle Verbundenen werden kurz getrennt, und du musst dich neu anmelden. Der Stand davor wird in einer Datei neben der Datenbank aufbewahrt.",
  "Backup file": "Backup-Datei",
  Backup: "Backup",
  "The file holds everything secret about this server: the password hashes of all accounts, the keys of their authenticator apps and the key of the certificate. Whoever has it can pretend to be this server. Keep it where only you can read it, and do not send it to anybody.":
    "Die Datei enthält alles Geheime dieses Servers: die Passwort-Hashes aller Konten, die Schlüssel ihrer Authenticator-Apps und den Schlüssel des Zertifikats. Wer sie hat, kann sich als dieser Server ausgeben. Bewahre sie so auf, dass nur du sie lesen kannst, und schick sie niemandem.",
  "Download backup…": "Backup herunterladen…",
  "Download a backup?": "Ein Backup herunterladen?",
  Download: "Herunterladen",
  "Backup restored": "Backup wiederhergestellt",
  "Backup downloaded": "Backup heruntergeladen",
  "The server answers with error {status}.": "Der Server antwortet mit Fehler {status}.",
  "Sharing screens was turned off when the server started.":
    "Das Teilen von Bildschirmen wurde beim Start des Servers abgeschaltet.",
  "Most a shared screen may use (Mbit/s)": "Höchstens pro geteiltem Bildschirm (Mbit/s)",
  "Everyone watching needs this much from the server. 12 is enough for 1440p at 60 frames per second.":
    "So viel braucht jeder Zuschauer vom Server. 12 reichen für 1440p mit 60 Bildern pro Sekunde.",
  "Most a shared screen may use changed": "Höchstwert für geteilte Bildschirme geändert",
  // Screen limits of groups and accounts
  Default: "Standard",
  "{count} Mbit/s": "{count} Mbit/s",
  Screen: "Bildschirm",
  "Screen limit": "Bildschirm-Grenze",
  "Screens of {name}": "Bildschirme von {name}",
  "What the screens of members may use instead of the server's limit. With several groups the highest counts, and a person's own limit comes first.":
    "So viel dürfen die Bildschirme der Mitglieder statt der Grenze des Servers nutzen. Bei mehreren Gruppen gilt die höchste, und eine eigene Grenze der Person geht vor.",
  "What the screens of this person may use, whatever their groups or the server allow.":
    "So viel dürfen die Bildschirme dieser Person nutzen, egal was ihre Gruppen oder der Server erlauben.",
  "Empty for the limit of the groups or the server. Applies at once, also to screens being shared.":
    "Leer für die Grenze der Gruppen oder des Servers. Gilt sofort, auch für Bildschirme, die gerade geteilt werden.",
  "Limit for shared screens changed": "Grenze für geteilte Bildschirme geändert",
  "a screen may use between 500 and 50000 kbit/s":
    "ein Bildschirm darf zwischen 0,5 und 50 Mbit/s nutzen",
  // Icons of channels and groups
  Icon: "Icon",
  "Icon of {name}": "Icon von {name}",
  "Search for pictures": "Bilder suchen",
  "Symbols are found by their English names.": "Symbole findest du mit englischen Begriffen, etwa „sword“.",
  "The server sends what you search for to Iconify, Steam and Wikimedia Commons on the internet.":
    "Der Server schickt den Suchbegriff an Iconify, Steam und Wikimedia Commons im Internet.",
  "Searching for pictures is turned off on this server.":
    "Die Bildersuche ist auf diesem Server ausgeschaltet.",
  Search: "Suchen",
  "Searching…": "Wird gesucht…",
  Symbols: "Symbole",
  Games: "Spiele",
  Pictures: "Bilder",
  "Nothing found.": "Nichts gefunden.",
  "This service does not answer right now.": "Dieser Dienst antwortet gerade nicht.",
  "Not there? Choose one in Google Images, copy the picture itself and paste it here with Ctrl+V.":
    "Nichts dabei? Wähle eins bei Google Bilder, kopiere das Bild selbst und füge es hier mit Strg+V ein.",
  "Search in Google Images": "In Google Bilder suchen",
  "Own picture": "Eigenes Bild",
  "Or drag it here, or paste it with Ctrl+V.": "Oder zieh es hierher, oder füge es mit Strg+V ein.",
  "No picture chosen yet.": "Noch kein Bild ausgewählt.",
  "Choose a profile": "Wähle ein Profil",
  "Choose a picture first.": "Wähle zuerst ein Bild aus.",
  "That is no picture. Copy the picture itself, not its address.":
    "Das ist kein Bild. Kopiere das Bild selbst, nicht seine Adresse.",
  "This file is no picture the browser can read.": "Diese Datei ist kein Bild, das der Browser lesen kann.",
  Zoom: "Zoom",
  "What is in the icon. Move it with the mouse or the arrow keys.":
    "Das ist im Icon zu sehen. Verschiebe es mit der Maus oder den Pfeiltasten.",
  "As in the list": "So in der Liste",
  "Color of symbols": "Farbe der Symbole",
  "Symbols that have colors of their own keep them.": "Symbole mit eigenen Farben behalten sie.",
  "Remove icon": "Icon entfernen",
  "Channel icon changed": "Channel-Icon geändert",
  "Channel icon removed": "Channel-Icon entfernt",
  "Group icon changed": "Gruppen-Icon geändert",
  "Group icon removed": "Gruppen-Icon entfernt",
  "Shown next to the names of its members": "Steht neben den Namen der Mitglieder",
  "too many searches in a short time, wait a minute": "Zu viele Suchen in kurzer Zeit. Warte eine Minute.",
  "this picture cannot be loaded, choose another one":
    "Dieses Bild lässt sich nicht laden. Wähle ein anderes.",
  // Of the server, see tests/texts.spec.ts.
  "between 1 and 10000 may connect at once":
    "Gleichzeitig dürfen 1 bis 10000 Personen verbunden sein",
  "screens were turned off when the server started":
    "Das Teilen von Bildschirmen wurde beim Start des Servers ausgeschaltet",
  "no such channel":
    "Diesen Channel gibt es nicht",
  "this user is not connected any more":
    "Diese Person ist nicht mehr verbunden",
  "search for 1 to 100 characters":
    "Suche nach 1 bis 100 Zeichen",
  "only pictures from the search can be loaded":
    "Nur Bilder aus der Suche lassen sich laden",
  "the search for pictures is turned off on this server":
    "Die Bildersuche ist auf diesem Server ausgeschaltet",
  "cannot hash the password":
    "Das Passwort lässt sich gerade nicht speichern",
  "cannot create a key right now":
    "Gerade lässt sich kein Schlüssel erzeugen",
  "cannot create a secret right now":
    "Gerade lässt sich kein Geheimnis erzeugen",
  "cannot log in right now":
    "Die Anmeldung ist gerade nicht möglich",
  "this code was used already, wait for the next one":
    "Dieser Code wurde schon benutzt. Warte auf den nächsten",
  "restoring the backup failed": "Das Backup konnte nicht wiederhergestellt werden",
  "the backup is damaged":
    "Das Backup ist beschädigt",
  "the backup has no channels":
    "Das Backup enthält keine Channels",
  "after this backup nobody could manage permissions":
    "Nach diesem Backup könnte niemand mehr Berechtigungen verwalten",
  "this is no backup of OpenSpeak 1":
    "Das ist kein Backup von OpenSpeak",
  "cannot keep the state before the restore":
    "Der bisherige Stand lässt sich nicht sichern, deshalb wurde nichts geändert",
  "somebody with rights of their own already has this name; one of them has to change it first":
    "Jemand mit eigenen Rechten heißt schon so. Einer von beiden muss zuerst den Namen ändern",
  "bots log in with a key, not with a password":
    "Bots melden sich mit einem Schlüssel an, nicht mit einem Passwort",
  "profiles log in with their key, not with a password":
    "Profile melden sich mit ihrem Schlüssel an, nicht mit einem Passwort",
  "a profile can only be handed over to another profile":
    "Ein Profil lässt sich nur an ein anderes Profil übergeben",
  "a ban lasts at least a minute, or forever without a time":
    "Ein Bann dauert mindestens eine Minute, oder ohne Zeitangabe für immer",
  "only bots have keys":
    "Nur Bots haben Schlüssel",
  "at most 1000 in 1 to 3600 seconds, or 0 for no limit":
    "Höchstens 1000 in 1 bis 3600 Sekunden, oder 0 für keine Grenze",
  "users arrive in the first channel, so it cannot be the AFK channel":
    "Im ersten Channel kommen alle an, deshalb kann er nicht der AFK-Channel sein",
  "you only get into this channel with its password, so you can move people there or away only in OpenSpeak itself":
    "In diesen Channel kommst du nur mit dem Passwort. Hinein- und herausziehen kannst du Leute deshalb nur in OpenSpeak selbst.",
  "users arrive in the first channel, so it cannot be restricted":
    "Im ersten Channel kommen alle an, deshalb lässt sich der Zugang nicht beschränken",
  "users arrive in the first channel, so it stays on the top level":
    "Im ersten Channel kommen alle an, deshalb bleibt er auf der obersten Ebene",
  "icons are PNG files of 64 x 64 pixels and at most 32 KB":
    "Icons sind PNG-Dateien mit 64 × 64 Pixeln und höchstens 32 KB",
  "this permission applies to the whole server, not to a channel":
    "Diese Berechtigung gilt für den ganzen Server, nicht für einen Channel",
  "the name is too long for a QR code":
    "Der Name ist zu lang für einen QR-Code",
} as const;

export type Text = keyof typeof de;

export const t = translator(de);

export function errorText(code: string, message: string): string {
  if (Object.hasOwn(de, message)) {
    const text = t(message as Text);
    return text.charAt(0).toUpperCase() + text.slice(1) + (/[.!?]$/.test(text) ? "" : ".");
  }
  if (code === "banned")
    return message
      ? t("You are banned from this server: {reason}", { reason: message })
      : t("You are banned from this server.");
  return message;
}

/// The two largest units, without those that are zero: "1 d 2 h", "1 h", "0 min".
export function durationText(seconds: number) {
  const minutes = Math.floor(seconds / 60);
  const days = Math.floor(minutes / 1440);
  const hours = Math.floor(minutes / 60) % 24;
  const parts = [
    days && t("{count} d", { count: days }),
    hours && t("{count} h", { count: hours }),
    !days && minutes % 60 && t("{count} min", { count: minutes % 60 }),
  ].filter(Boolean);
  return parts.join(" ") || t("{count} min", { count: 0 });
}

const alternatives = new Intl.ListFormat(locale, { type: "disjunction" });
/// "Clan, Guild, or password"
export const either = (names: string[]) => alternatives.format(names);

const dates = new Intl.DateTimeFormat(locale, { dateStyle: "medium", timeStyle: "short" });
export const dateText = (seconds: number) => dates.format(seconds * 1000);
