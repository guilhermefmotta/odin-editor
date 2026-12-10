// The kill switch (docs/cloud.md, "Kill switch"): config/app turns the premium features off for
// versions of the editor that must not use them any more. The free editor is never affected.
//
//   config/app = {
//     disabledVersions: ["1.4.0", "v1.4.1-3-gabc"],  // exact, or the same X.Y.Z
//     minVersionForPremium: "1.5.0",                 // older X.Y.Z refused ("" none)
//     blockUnknownVersions: false,                   // "dev" and other unparsable versions refused too
//     message: "…"                                  // what the editor shows ("" a default)
//   }
//
// issueLicense refuses such a version (failed-precondition, reason version_unsupported) and sends a
// signed license without features whose status is "version_unsupported": the editor turns the
// premium features off at once and shows the message.
import { db } from "./common";

export const DEFAULT_UNSUPPORTED_MESSAGE =
  "This version of Odin is no longer supported for premium features: update Odin. The editor itself keeps working.";

export interface AppConfig {
  disabledVersions?: string[];
  minVersionForPremium?: string;
  blockUnknownVersions?: boolean;
  message?: string;
}

/** "v1.2.3-4-gabc-dirty" -> [1, 2, 3]; "1.2" -> [1, 2, 0]; null when it is not a version. */
export function parseVersion(v: string): [number, number, number] | null {
  const m = /^v?(\d+)\.(\d+)(?:\.(\d+))?/.exec(v.trim());
  if (!m) return null;
  return [Number(m[1]), Number(m[2]), Number(m[3] ?? "0")];
}

export function compareVersions(a: [number, number, number], b: [number, number, number]): number {
  for (let i = 0; i < 3; i++) if (a[i] !== b[i]) return a[i] < b[i] ? -1 : 1;
  return 0;
}

/** null: supported; else the message for the user. */
export function unsupportedReason(version: string, config: AppConfig): string | null {
  const message = (config.message ?? "").trim() || DEFAULT_UNSUPPORTED_MESSAGE;
  const parsed = parseVersion(version);
  for (const entry of config.disabledVersions ?? []) {
    if (typeof entry !== "string" || !entry.trim()) continue;
    if (entry.trim() === version) return message;
    const e = parseVersion(entry);
    if (e && parsed && /^v?\d+\.\d+\.\d+$/.test(entry.trim()) && compareVersions(e, parsed) === 0) return message;
  }
  const min = typeof config.minVersionForPremium === "string" ? parseVersion(config.minVersionForPremium) : null;
  if (parsed) {
    if (min && compareVersions(parsed, min) < 0) return message;
  } else if (config.blockUnknownVersions === true) {
    return message;
  }
  return null;
}

export async function loadAppConfig(): Promise<AppConfig> {
  const snap = await db.collection("config").doc("app").get();
  return (snap.data() as AppConfig | undefined) ?? {};
}
