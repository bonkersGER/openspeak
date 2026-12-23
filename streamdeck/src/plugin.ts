import streamDeck, { SingletonAction, type KeyAction, type KeyDownEvent, type WillAppearEvent, type WillDisappearEvent } from "@elgato/streamdeck";
import type { JsonObject } from "@elgato/utils";

import { alreadyShared, keys, type Key, type Look } from "./keys.ts";
import { OpenSpeak, pipePath } from "./openspeak.ts";

const uuid = "io.github.bonkersger.openspeak";
/** About as long as the Stream Deck shows its own signs. */
const answerMs = 1500;

interface Shown {
  action: KeyAction<JsonObject>;
  image?: string;
  /** Runs while an answer is on show. */
  answer?: NodeJS.Timeout | undefined;
}

class OpenSpeakKey extends SingletonAction {
  override readonly manifestId: string;
  readonly #key: Key;
  /** The keys on show, of which there may be several, and what each shows. */
  readonly #shown = new Map<string, Shown>();

  constructor(key: Key) {
    super();
    this.manifestId = `${uuid}.${key.name}`;
    this.#key = key;
  }

  get visible(): boolean {
    return this.#shown.size > 0;
  }

  override onWillAppear(ev: WillAppearEvent): void {
    if (!ev.action.isKey()) return;
    this.#shown.set(ev.action.id, { action: ev.action });
    follow();
    this.show();
  }

  override onWillDisappear(ev: WillDisappearEvent): void {
    this.#shown.delete(ev.action.id);
    follow();
  }

  override async onKeyDown(ev: KeyDownEvent): Promise<void> {
    const wanted = ev.payload.isInMultiAction ? ev.payload.userDesiredState : undefined;
    const problem = await openspeak.send(this.#key.command(wanted));
    if (problem !== undefined) streamDeck.logger.warn(`${this.#key.name}: ${problem}`);
    // Nobody sees the pictures of what is inside a multi action.
    const image = ev.payload.isInMultiAction ? undefined : this.#key.answer(problem, openspeak.state);
    this.#answer(ev.action.id, image);
    if (!image && problem !== undefined && problem !== alreadyShared) await ev.action.showAlert();
  }

  /** Shows `image` for a moment. Without one, an earlier answer ends, as it no longer holds. */
  #answer(id: string, image: string | undefined): void {
    const shown = this.#shown.get(id);
    if (!shown) return;
    clearTimeout(shown.answer);
    shown.answer = undefined;
    const look = this.#key.look(openspeak.state);
    draw(shown, image ? { ...look, image } : look);
    if (!image) return;
    shown.answer = setTimeout(() => {
      shown.answer = undefined;
      this.show();
    }, answerMs);
  }

  show(): void {
    const look = this.#key.look(openspeak.state);
    for (const shown of this.#shown.values()) if (!shown.answer) draw(shown, look);
  }
}

function draw(shown: Shown, look: Look): void {
  if (shown.image === look.image) return;
  shown.image = look.image;
  // The Stream Deck closing is no reason to end with an error.
  void Promise.all([shown.action.setState(look.state), shown.action.setImage(`imgs/keys/${look.image}.svg`)]).catch(() => {});
}

const actions = keys.map((key) => new OpenSpeakKey(key));
// The test runs beside a real OpenSpeak, which it must not control.
const openspeak = new OpenSpeak(process.env["OPENSPEAK_TEST_PIPE"] ?? pipePath(), () => {
  for (const action of actions) action.show();
});

function follow(): void {
  openspeak.follow(actions.some((action) => action.visible));
}

for (const action of actions) streamDeck.actions.registerAction(action);
await streamDeck.connect();
