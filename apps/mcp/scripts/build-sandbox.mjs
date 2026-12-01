import { copyFile } from "node:fs/promises";
import { build } from "esbuild";

await build({
  entryPoints: ["scripts/sandbox-runner.mjs"],
  outfile: "dist/sandbox-runner.mjs",
  bundle: true,
  format: "esm",
  platform: "node",
  target: "node22",
  loader: { ".wasm": "binary" },
});
await copyFile("scripts/BASHKIT-LICENSE.txt", "dist/BASHKIT-LICENSE.txt");
