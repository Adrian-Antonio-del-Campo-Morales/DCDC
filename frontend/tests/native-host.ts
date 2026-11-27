// Launch the real engine host for the browser routes.
//
// Two things are easy to get wrong by hand, so the script owns them: the host needs the
// MSYS2 runtime directory on PATH to load libwebsockets.dll, and the native route leaves a
// run in progress, so the host is stopped and started again between runs.
//
//   npm run host:native                            # fixture floor, seed 1, port 8765
//   npm run host:native -- --scenario expedition --seed 8
import { spawn } from "node:child_process";
import { existsSync } from "node:fs";
import { delimiter } from "node:path";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("../..", import.meta.url));
const executable = process.env.DCDC_HOST_EXE ?? fileURLToPath(new URL(
  "../../build/host-agent/dcdc_host" + (process.platform === "win32" ? ".exe" : ""), import.meta.url));
const msys2Bin = "C:/msys64/mingw64/bin";
const fixture = ["--content", "data", "--scenario", "fixture", "--seed", "1", "--port", "8765"];

if (!existsSync(executable)) {
  console.error(`No host binary at ${executable}. Build it first; see engine/HOST.md.`);
  process.exit(1);
}

const args = process.argv.slice(2);
const host = spawn(executable, args.length > 0 ? args : fixture, {
  cwd: root,
  stdio: "inherit",
  env: { ...process.env, PATH: `${msys2Bin}${delimiter}${process.env.PATH ?? ""}` },
});

host.on("error", (error) => {
  console.error(`Could not start ${executable}: ${error.message}`);
  process.exit(1);
});

// Ctrl+C reaches the host through the inherited console; keep its exit status for the shell.
host.on("exit", (code, signal) => process.exit(signal ? 1 : code ?? 0));
