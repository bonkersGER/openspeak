// Client for the HTTP API of the server, see docs/api.md.

import { useCallback, useEffect, useRef, useState } from "react";
import { errorText, t } from "./i18n";

export const permissions = [
  "join",
  "speak",
  "whisper",
  "write",
  "share_screen",
  "webcam",
  "send_files",
  "priority_speaker",
  "manage_channels",
  "move_users",
  "create_temporary_channels",
  "kick",
  "ban",
  "manage_accounts",
  "manage_permissions",
  "view_audit_log",
  "mute_users",
  "manage_server",
] as const;
export type Permission = (typeof permissions)[number];
/// The others apply to the whole server only.
export const channelPermissions: readonly Permission[] = permissions.slice(0, 10);

export type Subject =
  | { kind: "everyone" }
  | { kind: "group"; id: number }
  | { kind: "account"; id: number };
export interface Rule {
  subject: Subject;
  channel_id: number | null;
  permission: Permission;
  allow: boolean;
}
export interface Me {
  id: number;
  name: string;
  permissions: Permission[];
  /// Logs in with a code from an authenticator app after the password.
  two_factor: boolean;
  /// Channels where something else is allowed than on the whole server.
  channels: { channel_id: number; permissions: Permission[] }[];
}
/// A new secret for an authenticator app, not stored until a code confirms it.
export interface TwoFactorSetup {
  /// Base32, for typing it in.
  secret: string;
  uri: string;
  /// Rows of the QR code of `uri`, true for dark, without the white border.
  qr: boolean[][];
}
export interface Account {
  id: number;
  name: string;
  disabled: boolean;
  groups: number[];
  /// Logs in with a key instead of a password, and is listed under bots.
  bot: boolean;
  /// Of a profile's key, like 7F3A-91C2-4B5D-0E11; missing for password accounts and bots.
  fingerprint: string | null;
  /// When the profile last came, in seconds since 1970.
  last_seen: number | null;
  /// What its screens may use in kbit/s, instead of what its groups or the server allow.
  screen_kbps: number | null;
  /// Logs in with a code from an authenticator app as well.
  two_factor: boolean;
}
export interface Group {
  id: number;
  name: string;
  /// What the screens of its members may use in kbit/s, instead of the server's limit.
  screen_kbps: number | null;
  /// Names its picture at `/icons/{hash}`.
  icon: string | null;
}
export interface Channel {
  id: number;
  name: string;
  inherit: boolean;
  /// Only those with a rule to join this very channel get in, and administrators.
  restricted: boolean;
  /// Whether everybody else gets into the restricted channel with a password.
  password: boolean;
  parent_id: number | null;
  /// Where people who are away are moved to. At most one channel.
  afk: boolean;
  /// Names its picture at `/icons/{hash}`.
  icon: string | null;
  /// Whether we may rename it, delete it and create channels in it.
  manageable: boolean;
}
export interface Found {
  title: string;
  /// For `/icon-search/picture`.
  url: string;
}
export interface FoundSymbol {
  title: string;
  svg: string;
}
/// Pictures for icons, null from services that do not answer.
export interface Findings {
  symbols: FoundSymbol[] | null;
  games: Found[] | null;
  pictures: Found[] | null;
}
export interface Ban {
  id: number;
  name: string;
  account_id: number | null;
  ip: string | null;
  reason: string;
  expires_at: number | null;
}
export interface AuditEntry {
  id: number;
  at: number;
  actor_id: number | null;
  actor: string;
  action: string;
  target: string;
  details: Record<string, unknown>;
}
export interface StatsSample {
  /// Seconds since 1970; about the interval before.
  time: number;
  people: number;
  bots: number;
  voice_in_per_second: number;
  voice_out_per_second: number;
  voice_lost_per_second: number;
  forward_p99_ms: number | null;
  screen_kbps: number;
  relay_kbps: number;
  failed_logins: number;
  /// Of the server's process, in percent of all cores.
  cpu_percent: number;
  /// Of the whole machine; null at first.
  machine_cpu_percent: number | null;
  memory_mb: number;
  machine_memory_used_mb: number;
  machine_memory_total_mb: number;
  network_in_mbps: number;
  network_out_mbps: number;
}
export interface Stats {
  /// Seconds between samples.
  interval: number;
  samples: StatsSample[];
}
export interface Status {
  name: string;
  version: string;
  uptime: number;
  max_users: number;
  slowest_forward_micros: number;
  /// Of the certificate the server made for itself; none for others or without encryption.
  fingerprint?: string | null;
  /// Whether people can join in the browser.
  web_client: boolean;
  channels: {
    id: number;
    name: string;
    temporary: boolean;
    parent_id: number | null;
    afk: boolean;
    icon?: string;
    /// Whether a password leads into it, its own or that of the channel around it.
    password?: boolean;
  }[];
  users: {
    session_id: number;
    nickname: string;
    account_id: number | null;
    fingerprint: string | null;
    channel_id: number;
    muted: boolean;
    deafened: boolean;
    away: boolean;
    bot: boolean;
    /// Muted by a moderator.
    silenced: boolean;
    admin: boolean;
    /// Groups that have a picture; `admin` if it makes administrators.
    badges?: { name: string; icon: string; admin: boolean }[];
  }[];
}
export interface Explanation {
  permission: Permission;
  allowed: boolean;
  rule: Rule | null;
}

export class ApiError extends Error {
  constructor(
    readonly code: string,
    message: string,
  ) {
    super(message);
  }
}

// Forgotten with the browser tab. The page loads no foreign code that could read it.
const TOKEN = "openspeak-token";
let onLogout = () => {};

export const loggedIn = () => sessionStorage.getItem(TOKEN) !== null;
export const whenLoggedOut = (handler: () => void) => {
  onLogout = handler;
};
export const forgetLogin = () => {
  sessionStorage.removeItem(TOKEN);
  onLogout();
};

/// The answer of the server, or an [ApiError] in the language of the browser.
async function request(method: string, path: string, body?: unknown): Promise<Response> {
  const headers: Record<string, string> = {};
  const token = sessionStorage.getItem(TOKEN);
  if (token) headers.Authorization = `Bearer ${token}`;
  if (body !== undefined) headers["Content-Type"] = "application/json";
  let answer: Response;
  try {
    answer = await fetch(`/api/v1${path}`, { method, headers, body: JSON.stringify(body) });
  } catch {
    throw new ApiError("unreachable", t("The server cannot be reached."));
  }
  if (answer.ok) return answer;
  const { error } = (await answer.json().catch(() => ({}))) as {
    error?: { code: string; message: string };
  };
  const code = error?.code ?? "unknown";
  if (token && (code === "not_authenticated" || code === "banned")) forgetLogin();
  // Something in between may answer instead of the server, without words.
  const said = error ? errorText(code, error.message)
    : t("The server answers with error {status}.", { status: answer.status });
  throw new ApiError(code, said);
}

export async function call<T>(method: string, path: string, body?: unknown): Promise<T> {
  const answer = await request(method, path, body);
  return answer.status === 204 ? (undefined as T) : ((await answer.json()) as T);
}

/// A file to save, such as a backup, with the name the server suggests.
export async function download(
  method: string,
  path: string,
  body?: unknown,
): Promise<{ blob: Blob; name: string }> {
  const answer = await request(method, path, body);
  const name = /filename="([^"]+)"/.exec(answer.headers.get("Content-Disposition") ?? "")?.[1];
  return { blob: await answer.blob(), name: name ?? "openspeak-backup.json" };
}

/// Fails with the code "two_factor_required" if the account also needs `code`.
export async function login(name: string, password: string, code?: string) {
  sessionStorage.removeItem(TOKEN);
  const { token } = await call<{ token: string }>("POST", "/login", { name, password, code });
  sessionStorage.setItem(TOKEN, token);
}

export function logout() {
  // Not waiting for the answer: whoever leaves wants to be out at once.
  void call("DELETE", "/login").catch(() => {});
  forgetLogin();
}

/// How long to wait for an answer before asking again, in milliseconds.
const PATIENCE = 30_000;

/// Loads `path`, again when it changes, on `reload`, and every `seconds` if given.
/// With `null`, nothing is loaded.
export function useData<T>(path: string | null, seconds?: number) {
  type State = { path: string | null; data?: T; error?: string };
  const [state, setState] = useState<State>({ path });
  const [round, setRound] = useState(0);
  // Since when an answer is awaited. Asking again before it is there would throw it away, and on a
  // slow line nothing would ever be shown.
  const asked = useRef<number | null>(null);
  useEffect(() => {
    if (path === null) return;
    let current = true;
    asked.current = Date.now();
    const answered = (next: (before: State) => State) => {
      if (!current) return;
      asked.current = null;
      setState(next);
    };
    call<T>("GET", path).then(
      (data) => answered(() => ({ path, data })),
      // What was there before stays, unless it belongs to another path.
      (e: Error) => answered((s) => ({ data: s.path === path ? s.data : undefined, path, error: e.message })),
    );
    return () => {
      current = false;
    };
  }, [path, round]);
  useEffect(() => {
    if (!seconds) return;
    const timer = setInterval(() => {
      const waiting = asked.current !== null && Date.now() - asked.current < PATIENCE;
      if (!document.hidden && !waiting) setRound((r) => r + 1);
    }, seconds * 1000);
    return () => clearInterval(timer);
  }, [seconds]);
  const reload = useCallback(() => setRound((r) => r + 1), []);
  // Data of another path would be shown under the wrong heading.
  const { data, error } = state.path === path ? state : { data: undefined, error: undefined };
  return { data, error, reload };
}
