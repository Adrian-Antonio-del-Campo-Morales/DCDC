import type { Intent, ServerMessage } from "./protocol";

/** Decode and validate untrusted socket data; reject malformed messages before dispatch. */
export declare function decodeServerMessage(text: string): ServerMessage;
/** One active browser socket. Bind outbound commands to its session and sequence. */
export declare class GameConnection {
  /** Install callbacks for decoded messages and connection status. */
  constructor(onMessage: (message: ServerMessage) => void, onStatus: (status: string) => void);
  /** Open a socket, supersede the old one and start the v1 handshake. */
  connect(url: string): void;
  /** Send an intent for the current run after a session baseline has arrived. */
  sendIntent(runId: number | null, intent: Intent): void;
  /** Ask the host for a replacement snapshot in the active session. */
  requestResync(): void;
  /** Release the socket and invalidate its outstanding callbacks. */
  close(): void;
}
