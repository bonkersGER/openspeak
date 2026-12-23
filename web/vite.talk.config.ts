import react from "@vitejs/plugin-react";
import { defineConfig } from "vite";

// The web client. Apart from the administration, so that neither loads the code of the other. It goes
// into the same folder, which the server embeds, so build it after that.
export default defineConfig({
  base: "/talk/",
  plugins: [react()],
  build: {
    outDir: "dist/talk",
    // Embedded data would be refused by the content security policy of the server.
    assetsInlineLimit: 0,
    rolldownOptions: { input: "talk.html" },
  },
  // For `npm run dev:talk` next to a running server.
  server: { proxy: { "/ws": { target: "ws://127.0.0.1:9870", ws: true } } },
});
