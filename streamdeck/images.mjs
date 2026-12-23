// Draws the pictures of the keys from the symbols of the client, so that both look alike.
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";

const symbol = (name) =>
  readFileSync(new URL(`../client/app/icons/${name}.svg`, import.meta.url), "utf8").match(/<svg[^>]*>([\s\S]*)<\/svg>/)[1].trim();

const microphone = symbol("microphone");
const headphones = symbol("headphones");
const camera = symbol("camera");
const screen = symbol("screen");
const share =
  '<path d="M12.5 4H4.5A1.5 1.5 0 0 0 3 5.5V14.5A1.5 1.5 0 0 0 4.5 16H19.5A1.5 1.5 0 0 0 21 14.5V12M8 20H16M12 16V20M11.5 11.5L20 3.5M14.8 3H20.5V8.7"/>';
const stop = `${screen}<rect x="9.5" y="7.5" width="5" height="5" rx="0.8" fill="#fff"/>`;
const swap =
  '<g transform="rotate(-45 12 12)"><path d="M4 11.5V10A3 3 0 0 1 7 7H20M16 3L20 7L16 11M20 12.5V14A3 3 0 0 1 17 17H4M8 13L4 17L8 21"/></g>';
const eye = '<path d="M2 12C4.5 7.5 8 5.500 12 5.500S19.500 7.500 22 12C19.500 16.500 16 18.500 12 18.500S4.500 16.500 2 12Z"/><circle cx="12" cy="12" r="2.500" fill="#fff"/>';

const usual = "#1f6f78";
const off = "#d13b36";
const live = "#1c8a55";
const already = "#d97706";
const none = "#3b4445";

// In the corner of an answer, as green and red look alike to some.
const tick = "M-5 0.5L-1.5 4L5 -3.5";
const cross = "M-4 -4L4 4M4 -4L-4 4";

const pictures = {
  "microphone-on": [usual, microphone],
  "microphone-off": [off, microphone, true],
  "microphone-none": [none, microphone],
  "sound-on": [usual, headphones],
  "sound-off": [off, headphones, true],
  "sound-none": [none, headphones],
  "camera-off": [usual, camera, true],
  "camera-on": [live, camera],
  "camera-none": [none, camera, true],
  "screen-off": [usual, share],
  "screen-on": [live, stop],
  "screen-none": [none, share],
  "switch-on": [usual, swap],
  "switch-none": [none, swap],
  // For a moment, after the key was pressed.
  "switch-same": [already, eye],
  "switch-done": [live, swap, false, tick],
  "switch-failed": [off, swap, false, cross],
  "camera-off-failed": [off, camera, true, cross],
  "camera-on-failed": [off, camera, false, cross],
  "screen-off-failed": [off, share, false, cross],
  "screen-on-failed": [off, stop, false, cross],
};

const stroke = 'fill="none" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"';

function key([colour, drawing, slash, sign]) {
  const line = colour === none ? "#8a9091" : "#ffffff";
  // The logo behind the symbol, faintly. Its waves are cut out of it.
  const logo =
    '<g transform="translate(-13 18) scale(1.42)"><path d="M14 18H50V42H32L22 52V42H14Z" fill="#000000" fill-opacity="0.2"/>' +
    `<path d="M23 27V33M29 24V36M35 26V34M41 28V32" fill="none" stroke="${colour}" stroke-width="3.5" stroke-linecap="round"/></g>`;
  const cut = slash ? `<path d="M3 3L21 21" stroke="${colour}" stroke-width="6"/><path d="M3 3L21 21"/>` : "";
  const corner = sign
    ? `<g transform="translate(81 15)"><circle r="11" fill="#ffffff"/><path d="${sign}" stroke="${colour}" fill="none" stroke-width="3.5" stroke-linecap="round" stroke-linejoin="round"/></g>`
    : "";
  return (
    `<svg xmlns="http://www.w3.org/2000/svg" width="144" height="144" viewBox="0 0 96 96"><rect width="96" height="96" fill="${colour}"/>${logo}` +
    `<g transform="translate(18 18) scale(2.5)" stroke="${line}" ${stroke}>${drawing.replaceAll("#fff", line)}${cut}</g>${corner}</svg>\n`
  );
}

/** For the list of actions: white on nothing, as Elgato asks for. */
function listed(drawing, size) {
  return `<svg xmlns="http://www.w3.org/2000/svg" width="${size}" height="${size}" viewBox="0 0 24 24" stroke="#FFFFFF" ${stroke}>${drawing}</svg>\n`;
}

export function draw(folder) {
  for (const part of ["keys", "list"]) mkdirSync(`${folder}/${part}`, { recursive: true });
  for (const [name, picture] of Object.entries(pictures)) writeFileSync(`${folder}/keys/${name}.svg`, key(picture));
  for (const [name, drawing] of Object.entries({ microphone, sound: headphones, camera, screen: share, switch: swap }))
    writeFileSync(`${folder}/list/${name}.svg`, listed(drawing, 20));
  writeFileSync(`${folder}/category.svg`, listed('<path d="M3 5H21V16H12L7.500 20.500V16H3ZM8 9V12M12 8V13M16 9.500V11.500"/>', 28));
}
