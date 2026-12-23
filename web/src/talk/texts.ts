// The texts of the web client, apart from those of the administration, which it does not need.

import { translator } from "../language";

const de = {
  "Talk along in the browser, without installing anything.":
    "Sprich im Browser mit, ohne etwas zu installieren.",
  "Your name": "Dein Name",
  "Server password": "Serverpasswort",
  Join: "Beitreten",
  "Joining…": "Du trittst bei…",
  Leave: "Verlassen",
  Channels: "Channels",
  "Mute microphone": "Mikrofon stummschalten",
  "Mute sound": "Ton stummschalten",
  you: "du",
  speaking: "spricht",
  muted: "stumm",
  "sound off": "Ton aus",
  "muted by a moderator": "von einem Moderator stummgeschaltet",
  away: "abwesend",
  "Without a microphone you can only listen.": "Ohne Mikrofon kannst du nur zuhören.",
  "This browser is too old to join. Use a newer one, or OpenSpeak for Windows.":
    "Dieser Browser ist zu alt zum Beitreten. Nimm einen neueren oder OpenSpeak für Windows.",
  "This server needs a password.": "Dieser Server braucht ein Passwort.",
  "The server only lets in people with OpenSpeak for Windows.":
    "Der Server lässt nur Leute mit OpenSpeak für Windows herein.",
  "The voice connection failed. Maybe the network does not let it through.":
    "Die Sprachverbindung ist fehlgeschlagen. Vielleicht lässt das Netzwerk sie nicht durch.",
  "The connection to the server has ended.": "Die Verbindung zum Server ist beendet.",
  "The server cannot be reached.": "Der Server ist nicht erreichbar.",
  "You were thrown out.": "Du wurdest hinausgeworfen.",
  "You are banned from this server.": "Du bist auf diesem Server gesperrt.",
} as const;

export const t = translator(de);
