// Channels are in other channels. The server sends them as a list.

import type { CSSProperties } from "react";

interface Nested {
  id: number;
  name: string;
  parent_id: number | null;
}
export type Placed<T> = { channel: T; depth: number };

/// The same channels, each followed by what is in it.
export function nested<T extends Nested>(channels: T[]): Placed<T>[] {
  const placed: Placed<T>[] = [];
  const add = (parent: number | null, depth: number) => {
    for (const channel of channels)
      if (channel.parent_id === parent) {
        placed.push({ channel, depth });
        add(channel.id, depth + 1);
      }
  };
  add(null, 0);
  return placed;
}

/// The channel and everything in it.
export function subtree(channels: Nested[], id: number): number[] {
  const inside = channels.filter((c) => c.parent_id === id).flatMap((c) => subtree(channels, c.id));
  return [id, ...inside];
}

/// The channel that says who gets into this one: itself, or the innermost one around it that does not
/// let everybody in. None if nothing is limited.
export function limiting<T extends Nested & { inherit: boolean; restricted: boolean }>(
  channels: T[],
  id: number | null,
): T | undefined {
  const channel = channels.find((c) => c.id === id);
  if (!channel || !channel.inherit || channel.restricted) return channel;
  return limiting(channels, channel.parent_id);
}

/// "Games / Chess"
export function pathOf(channels: Nested[], id: number): string {
  const channel = channels.find((c) => c.id === id);
  if (!channel) return "";
  return channel.parent_id === null
    ? channel.name
    : `${pathOf(channels, channel.parent_id)} / ${channel.name}`;
}

/// Moves something to the right, for the CSS class "nested".
export const indent = (depth: number) => ({ "--depth": depth }) as CSSProperties;
