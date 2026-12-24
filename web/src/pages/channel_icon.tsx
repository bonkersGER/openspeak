// Choosing the icon of a channel or group: from a search, a file, or a picture copied elsewhere.

import { type DragEvent, type KeyboardEvent, type PointerEvent, useEffect, useRef, useState } from "react";
import { type Findings, type Found, type FoundSymbol, call, download, useData } from "../api";
import { type Cut, type Picture, draw, filling, iconOf, readPicture, within } from "../crop";
import { type Text, t } from "../i18n";
import { Dialog, ErrorNote, Field, Loaded, useAction } from "../ui";

interface Named {
  name: string;
  icon?: string | null;
}

/// In front of the name of a channel or group, which says everything to those who do not see it.
export const ChannelIcon = ({ icon }: { icon?: string | null }) =>
  icon ? <img className="channel-icon" src={`/api/v1/icons/${icon}`} alt="" /> : null;

/// Can be told apart from light and from dark backgrounds.
const COLOR = "#2a93a0";

const loadFound = async (found: Found | FoundSymbol) =>
  "svg" in found
    ? new Blob([found.svg], { type: "image/svg+xml" })
    : (await download("GET", `/icon-search/picture?url=${encodeURIComponent(found.url)}`)).blob;

export function IconDialog(props: { of: Named; path: string; onClose: () => void; onSaved: () => void }) {
  const { of, path } = props;
  const settings = useData<{ icon_search: boolean }>("/server");
  const [query, setQuery] = useState(of.name);
  const [findings, setFindings] = useState<Findings>();
  const [color, setColor] = useState(COLOR);
  const [file, setFile] = useState<Blob>();
  const [picture, setPicture] = useState<Picture>();
  const [cut, setCut] = useState<Cut>({ zoom: 0, x: 0, y: 0 });
  const search = useAction();
  const choose = useAction();
  const latest = useRef(0);

  // Reads the file again in another color, but keeps the cut.
  const shown = useRef<Blob>(undefined);
  useEffect(() => {
    if (!file) return;
    let current = true;
    readPicture(file, color).then(
      (next) => {
        if (!current) return next.release();
        setPicture(next);
        if (shown.current !== file)
          setCut({ zoom: file.type === "image/svg+xml" ? 0 : filling(next), x: 0, y: 0 });
        shown.current = file;
      },
      () => {
        if (!current) return;
        setPicture(undefined);
        void choose.run(() => Promise.reject(new Error(t("This file is no picture the browser can read."))));
      },
    );
    return () => {
      current = false;
    };
  }, [file, color]);
  useEffect(() => () => picture?.release(), [picture]);

  const take = (load: () => Promise<Blob>) => {
    const mine = ++latest.current;
    void choose.run(async () => {
      const blob = await load();
      // Whoever clicks on another one in the meantime wants that one.
      if (mine === latest.current) setFile(blob);
    });
  };
  const takeFrom = (files: FileList) => {
    const image = [...files].find((f) => f.type.startsWith("image/"));
    if (image) take(() => Promise.resolve(image));
    else take(() => Promise.reject(new Error(t("That is no picture. Copy the picture itself, not its address."))));
  };
  const paste = (event: ClipboardEvent) => {
    const files = event.clipboardData?.files;
    if (!files) return;
    const typing = event.target instanceof HTMLInputElement && event.target.type === "search";
    // Text goes into the search as usual.
    if (typing && files.length === 0) return;
    event.preventDefault();
    takeFrom(files);
  };
  // Wherever the focus is: somebody who comes back from another tab just presses Ctrl+V.
  const onPaste = useRef(paste);
  onPaste.current = paste;
  useEffect(() => {
    const listen = (event: ClipboardEvent) => onPaste.current(event);
    window.addEventListener("paste", listen);
    return () => window.removeEventListener("paste", listen);
  }, []);
  const drop = (event: DragEvent) => {
    event.preventDefault();
    takeFrom(event.dataTransfer.files);
  };

  const find = () => {
    const q = query.trim();
    if (q)
      void search.run(async () => {
        setFindings(await call<Findings>("GET", `/icon-search?q=${encodeURIComponent(q)}`));
      });
  };

  return (
    <Dialog
      title={t("Icon of {name}", { name: of.name })}
      action={t("Save")}
      wide
      onClose={props.onClose}
      onSubmit={async () => {
        if (!picture) throw new Error(t("Choose a picture first."));
        await call("PUT", path, { png: await iconOf(picture, cut) });
        props.onSaved();
      }}
    >
      <div className="icon-dialog" onDrop={drop} onDragOver={(e) => e.preventDefault()}>
        <section>
          <Loaded from={settings}>
            {({ icon_search }) => icon_search ? (
              <>
                <Field label={t("Search for pictures")}
                  hint={`${t("Symbols are found by their English names.")} ${t("The server sends what you search for to Iconify, Steam and Wikimedia Commons on the internet.")}`}>
                  {(a) => (
                    <div className="search">
                      <input {...a} type="search" value={query} maxLength={100} autoFocus autoComplete="off"
                        onChange={(e) => setQuery(e.target.value)}
                        onKeyDown={(e) => {
                          if (e.key !== "Enter") return;
                          e.preventDefault(); // Would save.
                          find();
                        }} />
                      <button type="button" onClick={find} disabled={search.busy}>
                        {t("Search")}
                      </button>
                    </div>
                  )}
                </Field>
                <ErrorNote>{search.error}</ErrorNote>
                {search.busy && <p className="quiet" role="status">{t("Searching…")}</p>}
                {findings && !search.busy && (
                  <div className="findings">
                    <Group title="Symbols" found={findings.symbols} color={color} onChoose={(file) => take(() => Promise.resolve(file))} />
                    <Group title="Games" found={findings.games} color={color} wide onChoose={(file) => take(() => Promise.resolve(file))} />
                    <Group title="Pictures" found={findings.pictures} color={color} onChoose={(file) => take(() => Promise.resolve(file))} />
                  </div>
                )}
                <p className="hint">
                  {t("Not there? Choose one in Google Images, copy the picture itself and paste it here with Ctrl+V.")}{" "}
                  <a target="_blank" rel="noreferrer"
                    href={`https://www.google.com/search?udm=2&q=${encodeURIComponent(query.trim())}`}>
                    {t("Search in Google Images")}
                  </a>
                </p>
              </>
            ) : (
              <p className="quiet">{t("Searching for pictures is turned off on this server.")}</p>
            )}
          </Loaded>
        </section>
        <section>
          <Field label={t("Own picture")} hint={t("Or drag it here, or paste it with Ctrl+V.")}>
            {(a) => (
              <input {...a} type="file" accept="image/*"
                onChange={(e) => e.target.files?.length && takeFrom(e.target.files)} />
            )}
          </Field>
          <ErrorNote>{choose.error}</ErrorNote>
          {picture ? (
            <>
              <Cutter picture={picture} cut={cut} onCut={(next) => setCut(within(picture, next))} />
              <Field label={t("Zoom")}>
                {(a) => (
                  <input {...a} type="range" min={0} max={1} step={0.01} value={cut.zoom}
                    onChange={(e) => setCut(within(picture, { ...cut, zoom: Number(e.target.value) }))} />
                )}
              </Field>
            </>
          ) : (
            <p className="quiet">{t("No picture chosen yet.")}</p>
          )}
          {(findings || file?.type === "image/svg+xml") && (
            <Field label={t("Color of symbols")} hint={t("Symbols that have colors of their own keep them.")}>
              {(a) => <input {...a} type="color" value={color} onChange={(e) => setColor(e.target.value)} />}
            </Field>
          )}
          {of.icon && (
            <button type="button" disabled={choose.busy}
              onClick={() =>
                void choose.run(async () => {
                  await call("DELETE", path);
                  props.onSaved();
                  props.onClose();
                })
              }>
              {t("Remove icon")}
            </button>
          )}
        </section>
      </div>
    </Dialog>
  );
}

function Group(props: {
  title: Text;
  found: (Found | FoundSymbol)[] | null;
  color: string;
  wide?: boolean;
  onChoose: (file: Blob) => void;
}) {
  const { found } = props;
  return (
    <fieldset>
      <legend>{t(props.title)}</legend>
      {found === null ? (
        <p className="quiet">{t("This service does not answer right now.")}</p>
      ) : found.length === 0 ? (
        <p className="quiet">{t("Nothing found.")}</p>
      ) : (
        <div className={props.wide ? "found wide" : "found"}>
          {found.map((f) => (
            <Choice key={"svg" in f ? f.svg : f.url} found={f} color={props.color} onChoose={props.onChoose} />
          ))}
        </div>
      )}
    </fieldset>
  );
}

/// One picture that was found. Disappears if it cannot be loaded.
function Choice({ found, color, onChoose }: { found: Found | FoundSymbol; color: string; onChoose: (file: Blob) => void }) {
  const [file, setFile] = useState<Blob>();
  const [failed, setFailed] = useState(false);
  const [picture, setPicture] = useState<Picture>();
  useEffect(() => {
    let current = true;
    loadFound(found).then(
      (blob) => current && setFile(blob),
      () => current && setFailed(true),
    );
    return () => {
      current = false;
    };
  }, [found]);
  useEffect(() => {
    if (!file) return;
    let current = true;
    readPicture(file, color).then(
      (next) => (current ? setPicture(next) : next.release()),
      () => current && setFailed(true),
    );
    return () => {
      current = false;
    };
  }, [file, color]);
  useEffect(() => () => picture?.release(), [picture]);
  if (failed) return null;
  return (
    <button type="button" title={found.title} aria-label={found.title} disabled={!file}
      onClick={() => file && onChoose(file)}>
      {picture && <img src={picture.image.src} alt="" />}
    </button>
  );
}

/// Shows what will be in the icon, and moves it with the mouse, a finger or the arrow keys.
function Cutter({ picture, cut, onCut }: { picture: Picture; cut: Cut; onCut: (cut: Cut) => void }) {
  const large = useRef<HTMLCanvasElement>(null);
  const small = useRef<HTMLCanvasElement>(null);
  useEffect(() => {
    for (const { current } of [large, small]) if (current) draw(current, picture, cut);
  }, [picture, cut]);

  const move = (event: PointerEvent<HTMLCanvasElement>) => {
    if (!event.currentTarget.hasPointerCapture(event.pointerId)) return;
    const side = event.currentTarget.clientWidth;
    onCut({ ...cut, x: cut.x + event.movementX / side, y: cut.y + event.movementY / side });
  };
  const key = (event: KeyboardEvent) => {
    const step = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[event.key];
    if (!step) return;
    event.preventDefault();
    onCut({ ...cut, x: cut.x + step[0]! / 50, y: cut.y + step[1]! / 50 });
  };
  return (
    <div className="cutter">
      <canvas ref={large} width={384} height={384} tabIndex={0} role="img"
        aria-label={t("What is in the icon. Move it with the mouse or the arrow keys.")}
        title={t("What is in the icon. Move it with the mouse or the arrow keys.")}
        onPointerDown={(e) => e.currentTarget.setPointerCapture(e.pointerId)}
        onPointerMove={move} onKeyDown={key} />
      <figure>
        <canvas ref={small} width={64} height={64} />
        <figcaption className="hint">{t("As in the list")}</figcaption>
      </figure>
    </div>
  );
}
