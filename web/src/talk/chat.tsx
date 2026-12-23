// Text in the channel and with single people. Nothing of it is stored, neither here nor by the server.

import { useLayoutEffect, useRef, useState } from "react";
import { locale } from "../language";
import { CHANNEL, type Line, type Room, channelOf, closeConversation, may, partner, select, write } from "./talk";
import { t } from "./texts";

const MAX_LENGTH = 2000;
const clock = new Intl.DateTimeFormat(locale, { hour: "2-digit", minute: "2-digit" });
/// As in the desktop client: no punctuation at the end, which belongs to the sentence.
const LINK = /(\bhttps?:\/\/[^\s<>"]*[^\s<>".,;:!?')\]])/;

/// Always as text, never as HTML: it comes from others.
function Text({ text }: { text: string }) {
  return text.split(LINK).map((part, i) =>
    i % 2 ? <a key={i} href={part} target="_blank" rel="noopener noreferrer">{part}</a> : part);
}

function Said({ line }: { line: Line }) {
  if (!line.from) return <li className="place">{t("In {channel}", { channel: line.text })}</li>;
  return (
    <li className={line.announcement ? "announcement" : undefined}>
      <time dateTime={line.at.toISOString()}>{clock.format(line.at)}</time>{" "}
      <b className={line.mine ? "mine" : undefined}>{line.from}</b>{" "}
      {line.announcement && <span className="tag">{t("announcement")}</span>}
      <p><Text text={line.text} /></p>
    </li>
  );
}

export function Chat({ room }: { room: Room }) {
  const { conversations, selected } = room;
  const shown = conversations.find((c) => c.key === selected)!;
  const [drafts, setDrafts] = useState<Record<string, string>>({});
  const draft = drafts[selected] ?? "";
  const setDraft = (text: string) => setDrafts({ ...drafts, [selected]: text });

  // Follows what is new, unless one is reading further up.
  const log = useRef<HTMLOListElement>(null);
  const atEnd = useRef(true);
  useLayoutEffect(() => {
    atEnd.current = true;
  }, [selected]);
  useLayoutEffect(() => {
    if (atEnd.current) log.current!.scrollTop = log.current!.scrollHeight;
  }, [selected, shown.lines]);

  const gone = selected !== CHANNEL && !partner(room, selected);
  const allowed = may(room, "write", selected === CHANNEL ? channelOf(room) : undefined);
  const obstacle = room.line === "lost" ? undefined
    : gone ? t("{name} is not here any more.", { name: shown.name })
    : !allowed ? t("You are not allowed to write here.") : undefined;
  const send = () => {
    if (!draft.trim() || gone || !allowed || room.line === "lost") return;
    atEnd.current = true;
    write(draft);
    setDraft("");
  };
  return (
    <section className="chat" aria-label={t("Chat")}>
      <div className="tabs">
        {conversations.map((c) => (
          <span key={c.key} className="tab" data-selected={c.key === selected || undefined}>
            <button type="button" aria-pressed={c.key === selected} onClick={() => select(c.key)}>
              {c.key === CHANNEL ? t("Channel") : c.name}{" "}
              {c.unread > 0 && <span className="unread">{t("{count} new", { count: c.unread })}</span>}
            </button>
            {c.key !== CHANNEL && (
              <button type="button" className="close" onClick={() => closeConversation(c.key)}
                aria-label={t("Close the conversation with {name}", { name: c.name })}>×</button>
            )}
          </span>
        ))}
      </div>
      <ol ref={log} role="log" tabIndex={0} aria-label={shown.name || t("Channel")} onScroll={() => {
        const { scrollTop, clientHeight, scrollHeight } = log.current!;
        atEnd.current = scrollHeight - scrollTop - clientHeight < 40;
      }}>
        {shown.lines.map((line) => <Said key={line.id} line={line} />)}
        {!shown.lines.some((l) => l.from) && <li className="quiet">{t("Nobody has written anything yet.")}</li>}
      </ol>
      <form onSubmit={(event) => {
        event.preventDefault();
        send();
      }}>
        <textarea rows={2} maxLength={MAX_LENGTH} aria-label={t("Message")} disabled={!!obstacle}
          placeholder={obstacle ?? t("Message")} value={draft} onChange={(e) => setDraft(e.target.value)}
          onKeyDown={(event) => {
            // Not the Enter that ends the input of a Japanese word, for example.
            if (event.key !== "Enter" || event.shiftKey || event.nativeEvent.isComposing) return;
            event.preventDefault();
            send();
          }} />
        <button className="primary" disabled={!!obstacle || room.line === "lost" || !draft.trim()}>{t("Send")}</button>
      </form>
    </section>
  );
}
