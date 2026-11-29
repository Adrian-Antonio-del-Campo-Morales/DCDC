import { defineConfig, devices } from "@playwright/test";

/** Expedition against the real engine, two floors by default and five with `--floors 5`. The
 *  spec starts `dcdc_host.exe` on its own port, so only the Vite dev server has to exist; an
 *  already running one is reused.
 *
 *  Run with `npm run test:expedition`.
 */
export default defineConfig({
  testDir: "./tests",
  testMatch: "expedition-native.spec.ts",
  timeout: 180_000,
  // The walker presses keys on a wall clock; a fresh host per attempt keeps the seed fixed.
  // The suite runs each route once, so a failure is a failure instead of a retry statistic.
  retries: 0,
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
    { name: "chromium-expedition", use: { ...devices["Desktop Chrome"] } },
  ],
  webServer: {
    command: "npm run dev -- --port 5173 --strictPort",
    url: "http://127.0.0.1:5173",
    reuseExistingServer: true,
    timeout: 60_000,
  },
});
