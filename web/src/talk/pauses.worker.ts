// Keeps back the packets of pauses, as the gate says. Everybody would see us speak all the time if
// silence was sent as well. Switching the sender off and on instead makes every word begin distorted, as the
// encoder forgets what it has sent.

// Not among the types of TypeScript for pages, as it only exists in here.
interface TransformEvent extends Event {
  readonly transformer: {
    readonly readable: ReadableStream;
    readonly writable: WritableStream;
    readonly options: { gate: MessagePort };
  };
}

self.addEventListener("rtctransform", (event) => {
  const { readable, writable, options } = (event as TransformEvent).transformer;
  let open = false;
  options.gate.onmessage = ({ data }) => {
    open = data as boolean;
  };
  const pauses = new TransformStream({
    transform(packet, onwards) {
      if (open) onwards.enqueue(packet);
    },
  });
  // Ends with the connection.
  readable.pipeThrough(pauses).pipeTo(writable).catch(() => {});
});
