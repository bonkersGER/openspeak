// The texts of the web client, apart from those of the administration, which it does not need.

import { translator } from "../language";

const de = {
  // Entrance
  "Talk along in the browser, without installing anything.":
    "Sprich im Browser mit, ohne etwas zu installieren.",
  "Your name": "Dein Name",
  "Server password": "Serverpasswort",
  Join: "Beitreten",
  "Joining…": "Du trittst bei…",
  "Your browser will ask for the microphone. If you do not allow it, you can only listen.":
    "Dein Browser fragt gleich nach dem Mikrofon. Ohne Erlaubnis kannst du nur zuhören.",
  "OpenSpeak for Windows": "OpenSpeak für Windows",
  "also shares screens and webcams, and talks at the press of a key during games.":
    "kann auch Bildschirme und Webcams teilen und in Spielen auf Tastendruck senden.",

  "Manage this server": "Diesen Server verwalten",

  // Room
  Leave: "Verlassen",
  Channels: "Channels",
  Settings: "Einstellungen",
  "Mute microphone": "Mikrofon stummschalten",
  "Mute sound": "Ton stummschalten",
  "needs a password": "braucht ein Passwort",
  "Write to {name}": "{name} schreiben",
  you: "du",
  speaking: "spricht",
  muted: "stumm",
  "sound off": "Ton aus",
  "muted by a moderator": "von einem Moderator stummgeschaltet",
  away: "abwesend",
  "The connection is lost. Trying to get back in…":
    "Die Verbindung ist abgebrochen. Es wird neu verbunden…",
  "Voice is being connected…": "Die Sprachverbindung wird aufgebaut…",
  "A moderator has muted you. Nobody hears you.":
    "Ein Moderator hat dich stummgeschaltet. Niemand hört dich.",
  "You are not allowed to speak in this channel.": "In diesem Channel darfst du nicht sprechen.",
  "Your browser does not allow the microphone, so you can only listen. Allow it next to the address of this page, then try again.":
    "Dein Browser erlaubt das Mikrofon nicht, deshalb kannst du nur zuhören. Erlaube es neben der Adresse dieser Seite und versuche es noch einmal.",
  "No microphone was found, so you can only listen.":
    "Es wurde kein Mikrofon gefunden, deshalb kannst du nur zuhören.",
  "The microphone cannot be used, so you can only listen. Maybe another program is using it.":
    "Das Mikrofon lässt sich nicht verwenden, deshalb kannst du nur zuhören. Vielleicht benutzt es ein anderes Programm.",
  "Your browser has not started the sound, so nobody hears you. Are headphones or loudspeakers connected?":
    "Dein Browser hat den Ton nicht gestartet, deshalb hört dich niemand. Sind Kopfhörer oder Lautsprecher angeschlossen?",
  "Try again": "Noch einmal versuchen",
  "Password for {channel}": "Passwort für {channel}",
  Password: "Passwort",
  Enter: "Betreten",
  Cancel: "Abbrechen",

  // Chat
  Chat: "Chat",
  Channel: "Channel",
  "{count} new": "{count} neu",
  "Close the conversation with {name}": "Gespräch mit {name} schließen",
  Message: "Nachricht",
  Send: "Senden",
  announcement: "Durchsage",
  "In {channel}": "In {channel}",
  "Nobody has written anything yet.": "Hier hat noch niemand geschrieben.",
  "{name} is not here any more.": "{name} ist nicht mehr da.",
  "You are not allowed to write here.": "Hier darfst du nicht schreiben.",

  // Settings
  Microphone: "Mikrofon",
  "Chosen by the browser": "Wählt der Browser",
  "I am heard": "Ich werde gehört",
  "when I speak": "wenn ich spreche",
  "while I hold a key": "solange ich eine Taste halte",
  Sensitivity: "Empfindlichkeit",
  "Set the slider so that the bar passes it when you speak, and stays left of it otherwise.":
    "Stelle den Regler so ein, dass der Balken beim Sprechen darüber hinausgeht und sonst links davon bleibt.",
  "Your microphone is muted.": "Dein Mikrofon ist stummgeschaltet.",
  Key: "Taste",
  "Space bar": "Leertaste",
  "Press a key…": "Drücke eine Taste…",
  "The browser only notices the key while this page is in front. During a game, choose “when I speak”.":
    "Der Browser bemerkt die Taste nur, solange diese Seite im Vordergrund ist. Wähle beim Spielen „wenn ich spreche“.",
  "Volume of the others": "Lautstärke der anderen",
  Close: "Schließen",

  // Why something does not work
  "This browser is too old to join. Use a newer one, or OpenSpeak for Windows.":
    "Dieser Browser ist zu alt zum Beitreten. Nimm einen neueren oder OpenSpeak für Windows.",
  "This server needs a password.": "Dieser Server braucht ein Passwort.",
  "The password is wrong.": "Das Passwort ist falsch.",
  "The server only lets in people with OpenSpeak for Windows.":
    "Der Server lässt nur Leute mit OpenSpeak für Windows herein.",
  "The server has a new version. Load this page again.":
    "Der Server hat eine neue Version. Lade diese Seite neu.",
  "The server answers, but voice does not get through. Its UDP port may be blocked by a firewall.":
    "Der Server antwortet, aber die Sprache kommt nicht durch. Vielleicht sperrt eine Firewall seinen UDP-Port.",
  "The server cannot be reached.": "Der Server ist nicht erreichbar.",
  "Somebody here already uses this name. Choose another one.":
    "Diesen Namen benutzt hier schon jemand. Wähle einen anderen.",
  "This name belongs to somebody else here. Choose another one.":
    "Dieser Name gehört hier jemand anderem. Wähle einen anderen.",
  "The server does not accept this name. Use 1 to 32 characters.":
    "Der Server nimmt diesen Namen nicht an. Nimm 1 bis 32 Zeichen.",
  "The server is full.": "Der Server ist voll.",
  "Too many people are connected from your address already.":
    "Von deiner Adresse sind schon zu viele Leute verbunden.",
  "You are connected too many times already, with other names.":
    "Du bist schon zu oft verbunden, unter anderen Namen.",
  "Too many attempts. Wait a minute.": "Zu viele Versuche. Warte eine Minute.",
  "You have joined again with this browser, maybe in another tab. That ended this connection.":
    "Du bist mit diesem Browser noch einmal beigetreten, vielleicht in einem anderen Tab. Das hat diese Verbindung beendet.",
  "You were removed from the server.": "Du wurdest vom Server entfernt.",
  "You were removed from the server: {reason}": "Du wurdest vom Server entfernt: {reason}",
  "You are banned from this server.": "Du bist auf diesem Server gesperrt.",
  "You are banned from this server: {reason}": "Du bist auf diesem Server gesperrt: {reason}",
  "The server disconnected you because far too much came from you in a short time.":
    "Der Server hat dich getrennt, weil in kurzer Zeit viel zu viel von dir kam.",
  "You are writing too quickly. Your last message was not sent.":
    "Du schreibst zu schnell. Deine letzte Nachricht wurde nicht gesendet.",
  "You are changing channels too quickly. Wait a moment.":
    "Du wechselst zu schnell den Channel. Warte einen Moment.",
  "You are not allowed to do this.": "Das darfst du nicht.",
  "This does not exist any more.": "Das gibt es nicht mehr.",
  "The server cannot do this right now.": "Der Server kann das gerade nicht.",
} as const;

export const t = translator(de);
