import { defineConfig, devices } from "@playwright/test";

/** Browser checks run against the Vite dev server on loopback; each test starts its own
 *  scripted WebSocket peer, so no native host is required.
 */
export default defineConfig({
  testDir: "./tests",
  testMatch: ["game.spec.ts", "expedition.spec.ts"],
  timeout: 30_000,
  expect: { timeout: 5_000 },
  fullyParallel: false,
  workers: 1,
  reporter: [["list"]],
  use: {
    baseURL: "http://127.0.0.1:5173",
    trace: "off",
    video: "off",
  },
  projects: [
    { name: "chromium", use: { ...devices["Desktop Chrome"] } },
  ],
  webServer: {
    command: "npm run dev -- --port 5173 --strictPort",
    url: "http://127.0.0.1:5173",
    reuseExistingServer: false,
    timeout: 60_000,
  },
});
