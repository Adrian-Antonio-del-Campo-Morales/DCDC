import { defineConfig, devices } from "@playwright/test";

/** Native-host checks. They speak to the real host WebSocket, so nothing here starts a
 *  test peer. The page is still served over HTTP by the Vite dev server.
 *
 *  Run with `npm run test:native`. Without a listening host the suite reports a clear
 *  skip instead of failing on a timeout.
 */
export default defineConfig({
  testDir: "./tests",
  testMatch: "native.spec.ts",
  timeout: 120_000,
  expect: { timeout: 10_000 },
  fullyParallel: false,
  workers: 1,
  reporter: [["list"]],
  use: {
    baseURL: "http://127.0.0.1:5173",
    trace: "off",
    video: "off",
  },
  projects: [
    { name: "chromium-native", use: { ...devices["Desktop Chrome"] } },
  ],
  webServer: {
    command: "npm run dev -- --port 5173 --strictPort",
    url: "http://127.0.0.1:5173",
    reuseExistingServer: true,
    timeout: 60_000,
  },
});
