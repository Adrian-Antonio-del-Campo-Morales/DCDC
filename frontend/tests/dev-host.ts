import { WebSocketServer, type WebSocket } from "ws";
import { HostSim, dispatch, type Outbound } from "./host-sim.ts";
import type { GameClientMessage } from "../src/game";

/** Local stand-in host for the excursion.
 *
 * It serves the same scripted simulation the browser tests use, on the default endpoint the
 * page expects. It is not the engine: walkability, combat and phases here are the test
 * double's rules. Run it with `npm run host:demo` and open the client with `npm run dev`.
 */

const port = Number(process.env.DCDC_PORT ?? 8765);
const sim = new HostSim();
let socket: WebSocket | null = null;

sim.send = (message: Outbound) => {
  if (socket && socket.readyState === 1) socket.send(JSON.stringify(message));
};

const server = new WebSocketServer({ host: "127.0.0.1", port });

server.on("connection", (ws) => {
  socket = ws;
  ws.on("message", (data) => {
    let message: GameClientMessage;
    try {
      message = JSON.parse(String(data)) as GameClientMessage;
    } catch {
      return;
    }
    if (dispatch(sim, message) === "unsupported") {
      ws.send(JSON.stringify({ type: "error", code: "unsupportedVersion" }));
      ws.close();
    }
  });
  ws.on("close", () => {
    if (socket === ws) socket = null;
  });
});

console.log(`DCDC stand-in host listening on ws://127.0.0.1:${port}/`);
console.log("Scripted simulation, not the engine. Serve the client with `npm run dev`.");
