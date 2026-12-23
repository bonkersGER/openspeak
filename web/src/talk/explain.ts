// What the server refuses, in words for people. The desktop client says the same, see `describe` in
// client/app/connection.cpp.

import { t } from "./texts";

export const tooOld = t("This browser is too old to join. Use a newer one, or OpenSpeak for Windows.");
export const unreachable = t("The server cannot be reached.");

/// `message` is what the server says itself: in English, or the reason somebody gave.
export function explain(code: string, message: string): string {
  switch (code) {
    case "nickname_in_use":
      return t("Somebody here already uses this name. Choose another one.");
    case "account_required":
      return t("This name belongs to somebody else here. Choose another one.");
    case "invalid_nickname":
      return t("The server does not accept this name. Use 1 to 32 characters.");
    case "server_full":
      if (message.includes("from your address")) return t("Too many people are connected from your address already.");
      if (message.includes("too many times")) return t("You are connected too many times already, with other names.");
      return t("The server is full.");
    case "too_many_attempts":
      return t("Too many attempts. Wait a minute.");
    case "unsupported_version":
      return t("The server only lets in people with OpenSpeak for Windows.");
    case "media_failed":
      return tooOld;
    case "kicked":
      if (message.startsWith("you have connected again"))
        return t("You have joined again with this browser, maybe in another tab. That ended this connection.");
      return message ? t("You were removed from the server: {reason}", { reason: message })
        : t("You were removed from the server.");
    case "banned":
      return message ? t("You are banned from this server: {reason}", { reason: message })
        : t("You are banned from this server.");
    case "flooding":
      return t("The server disconnected you because far too much came from you in a short time.");
    case "too_many_messages":
      return t("You are writing too quickly. Your last message was not sent.");
    case "too_many_channel_changes":
      return t("You are changing channels too quickly. Wait a moment.");
    case "channel_password":
      return t("The password is wrong.");
    case "permission_denied":
      return t("You are not allowed to do this.");
    case "not_found":
    case "unknown_channel":
      return t("This does not exist any more.");
    case "unavailable":
      return t("The server cannot do this right now.");
    default:
      return message;
  }
}
