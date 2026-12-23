// The key by which servers recognize this browser, see "Profiles" in docs/protocol.md. Unlike the desktop
// client, the browser needs no secret to derive one from for every server: pages of another server
// cannot see what this one stores.

const STORE = "keys";
const KEY = "profile";

const base64 = (bytes: ArrayBuffer) => btoa(String.fromCharCode(...new Uint8Array(bytes)));

function done<T>(request: IDBRequest<T>): Promise<T> {
  return new Promise((resolve, reject) => {
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
  });
}

async function openStore(mode: IDBTransactionMode) {
  const opening = indexedDB.open("openspeak", 1);
  opening.onupgradeneeded = () => opening.result.createObjectStore(STORE);
  return (await done(opening)).transaction(STORE, mode).objectStore(STORE);
}

let profile: Promise<CryptoKeyPair> | undefined;

async function load(): Promise<CryptoKeyPair> {
  // Some browsers keep nothing, or no keys, in private windows. The profile then lasts as long as the
  // page.
  const known = await openStore("readonly").then((s) => done(s.get(KEY)), () => undefined);
  if (known) return known as CryptoKeyPair;
  // The page itself cannot read the private key either, only sign with it.
  const made = await crypto.subtle.generateKey("Ed25519", false, ["sign", "verify"]);
  await openStore("readwrite").then((s) => done(s.put(made, KEY)), () => undefined);
  return made as CryptoKeyPair;
}

/// Proves to the server that we hold the key. Fails in browsers that do not know Ed25519.
export async function sign(challenge: { nonce: string; server_id: string }) {
  const { publicKey, privateKey } = await (profile ??= load());
  // Browsers do not tell a page which certificate they see, so this cannot say for which server it is.
  const text = `openspeak login v1\n${challenge.nonce}\n${challenge.server_id}`;
  return {
    public_key: base64(await crypto.subtle.exportKey("raw", publicKey)),
    signature: base64(await crypto.subtle.sign("Ed25519", privateKey, new TextEncoder().encode(text))),
  };
}
