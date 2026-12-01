import { createServer, type Socket } from "node:net";
import { Failure } from "./common.js";

const operations = new Map([
  ["host:version", "adb_wire_version"],
  ["host:devices", "adb_wire_devices"],
  ["host:devices-l", "adb_wire_long"],
]);

// Preserve the ADB smart-socket response from the selected host, including FAIL.
// The listener is tied to one existing session and only accepts inventory queries.
export class AdbPort {
  private sockets = new Set<Socket>();
  private server = createServer(socket => this.accept(socket));
  private closed = false;
  readonly ready: Promise<void>;
  constructor(readonly session: string, readonly name: string, readonly port: number,
              private readonly query: (operation: string) => Promise<string>) {
    this.ready = new Promise((resolve, reject) => {
      this.server.once("error", () => reject(new Failure("PORT_BIND_FAILED")));
      this.server.listen({ host: "127.0.0.1", port, exclusive: true }, () => {
        if (this.closed) { this.server.close(); reject(new Failure("SESSION_CLOSED")); }
        else resolve();
      });
    });
  }
  describe() {
    return { name: this.name, localPort: 5037, remotePort: this.port, direction: "remoteToLocal",
             session_id: this.session, protocol: "adb-inventory", persist: false };
  }
  close() {
    this.closed = true;
    if (this.server.listening) this.server.close();
    for (const socket of this.sockets) socket.destroy();
  }
  private accept(socket: Socket) {
    if (this.closed || this.sockets.size >= 8) { socket.destroy(); return; }
    this.sockets.add(socket);
    socket.once("close", () => this.sockets.delete(socket));
    socket.on("error", () => socket.destroy());
    socket.setTimeout(7000, () => socket.destroy());
    const fail = (message: string) => socket.end("FAIL" + message.length.toString(16).padStart(4, "0") + message);
    let buffer = Buffer.alloc(0);
    socket.on("data", async (bytes: Buffer) => {
      if (buffer.length + bytes.length > 18) { socket.pause(); fail("Unsupported ADB query"); return; }
      buffer = Buffer.concat([buffer, bytes]);
      if (buffer.length < 4) return;
      const size = buffer.subarray(0,4).toString("latin1");
      if (!/^[a-fA-F0-9]{4}$/.test(size) || parseInt(size, 16) > 14) {
        socket.pause(); fail("Unsupported ADB query"); return;
      }
      if (buffer.length < 4 + parseInt(size, 16)) return;
      socket.pause();
      const op = operations.get(buffer.subarray(4).toString("latin1"));
      if (!op || buffer.length !== 4 + parseInt(size, 16)) { fail("Unsupported ADB query"); return; }
      try {
        const hex = await this.query(op);
        if (!/^(?:[a-f0-9]{2}){8,8200}$/.test(hex)) throw new Error();
        if (!this.closed && !socket.destroyed) socket.end(Buffer.from(hex, "hex"));
      } catch { if (!socket.destroyed) fail("Remote ADB inventory unavailable"); }
    });
  }
}
