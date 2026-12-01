// This process accepts one request. The guest gets only Bashkit's in-memory
// filesystem and builtins. Never attach host filesystem or command callbacks.
import { Bash, initBashkit } from "@everruns/bashkit-wasm";
import moduleBytes from "@everruns/bashkit-wasm/bashkit_wasm_bg.wasm";

const chunks = [];
let size = 0;
for await (const chunk of process.stdin) {
  size += chunk.length;
  if (size > 60000) throw new Error("Request too large");
  chunks.push(chunk);
}
const { command, workdir, timeoutSec } = JSON.parse(Buffer.concat(chunks));
await initBashkit(moduleBytes);
const shell = new Bash({
  profile: "hardened",
  hostname: "crossdesk-sandbox",
  cwd: workdir,
  maxMemory: 16 * 1024 * 1024,
  maxCommands: 10000,
  maxLoopIterations: 10000,
  timeoutMs: timeoutSec * 1000,
});
if (!shell.exists(workdir)) shell.mkdir(workdir);
const result = await shell.execute(command);
let remaining = 8192;
let truncated = result.stdoutTruncated || result.stderrTruncated;
function clip(bytes) {
  const count = Math.min(remaining, bytes.length);
  remaining -= count;
  truncated ||= count < bytes.length;
  return new TextDecoder().decode(bytes.subarray(0, count));
}
const stdout = clip(result.stdoutBytes);
const stderr = clip(result.stderrBytes);
process.stdout.write(JSON.stringify({ stdout, stderr, exitCode: result.exitCode, truncated }));
