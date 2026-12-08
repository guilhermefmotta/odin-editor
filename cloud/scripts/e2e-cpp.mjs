#!/usr/bin/env node
// Runs inside `firebase emulators:exec` (npm run test:e2e:cpp): seeds the emulators,
// then runs $ODIN_CPP_E2E with ODIN_CLOUD=emulator and ODIN_LICENSE_PUBLIC_KEY
// (from functions/.dev-public-key). Exit code = the C++ binary's exit code.
import { spawnSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const bin = process.env.ODIN_CPP_E2E;
if (!bin) {
  console.error("test:e2e:cpp: set ODIN_CPP_E2E to the path of the C++ e2e test binary");
  process.exit(2);
}
const seed = spawnSync(process.execPath, [resolve(here, "e2e-seed.mjs")], { stdio: "inherit" });
if (seed.status !== 0) process.exit(seed.status ?? 1);

const publicKey = readFileSync(resolve(here, "..", "functions", ".dev-public-key"), "utf8").trim();
const run = spawnSync(bin, process.argv.slice(2), {
  stdio: "inherit",
  env: { ...process.env, ODIN_CLOUD: "emulator", ODIN_LICENSE_PUBLIC_KEY: publicKey },
});
if (run.error) {
  console.error(`test:e2e:cpp: cannot run ${bin}: ${run.error.message}`);
  process.exit(1);
}
process.exit(run.status ?? 1);
