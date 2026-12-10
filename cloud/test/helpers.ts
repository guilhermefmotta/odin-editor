// Shared helpers for the emulator end-to-end tests (run under `firebase emulators:exec`).
import { readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { createHash, createHmac, randomBytes } from "node:crypto";
import { initializeApp, getApps } from "firebase-admin/app";
import { getFirestore, FieldValue } from "firebase-admin/firestore";

export const PROJECT = "demo-odin-editor-app";
process.env.GCLOUD_PROJECT ??= PROJECT;
process.env.FIRESTORE_EMULATOR_HOST ??= "127.0.0.1:8080";
process.env.FIREBASE_AUTH_EMULATOR_HOST ??= "127.0.0.1:9099";

export const FUNCTIONS_BASE = `http://127.0.0.1:5001/${PROJECT}/us-central1`;
export const AUTH_BASE = `http://${process.env.FIREBASE_AUTH_EMULATOR_HOST}/identitytoolkit.googleapis.com/v1`;

const here = dirname(fileURLToPath(import.meta.url));
export const functionsDir = resolve(here, "..", "functions");

if (getApps().length === 0) initializeApp({ projectId: PROJECT });
export const db = getFirestore();
export { FieldValue };

export function devPublicKeyB64(): string {
  return readFileSync(resolve(functionsDir, ".dev-public-key"), "utf8").trim();
}

export function devSecret(name: string): string {
  const text = readFileSync(resolve(functionsDir, ".secret.local"), "utf8");
  const m = new RegExp(`^${name}="(.*)"$`, "m").exec(text);
  if (!m) throw new Error(`${name} missing from .secret.local`);
  return m[1].replace(/\\n/g, "\n").replace(/\\"/g, '"').replace(/\\\\/g, "\\");
}

export function uniq(prefix: string): string {
  return `${prefix}-${randomBytes(5).toString("hex")}`;
}

export interface TestUser {
  uid: string;
  email: string;
  idToken: string;
}

export async function signUp(email = `${uniq("u")}@odin.test`): Promise<TestUser> {
  const r = await fetch(`${AUTH_BASE}/accounts:signUp?key=fake`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ email, password: "test-password-1", returnSecureToken: true }),
  });
  const j = (await r.json()) as { localId: string; idToken: string };
  if (!r.ok) throw new Error(`signUp failed: ${JSON.stringify(j)}`);
  return { uid: j.localId, email, idToken: j.idToken };
}

export async function signIn(email: string): Promise<TestUser> {
  const r = await fetch(`${AUTH_BASE}/accounts:signInWithPassword?key=fake`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ email, password: "test-password-1", returnSecureToken: true }),
  });
  const j = (await r.json()) as { localId: string; idToken: string };
  if (!r.ok) throw new Error(`signIn failed: ${JSON.stringify(j)}`);
  return { uid: j.localId, email, idToken: j.idToken };
}

/** A device as the editor sends it: hash = sha256("odin-device-id-v1:" + id). */
export function testDevice(id: string, extra: Record<string, unknown> = {}) {
  return {
    hash: createHash("sha256").update(`odin-device-id-v1:${id}`).digest("hex"),
    name: `Computer ${id}`,
    os: "macos",
    arch: "arm64",
    version: "1.5.0",
    ...extra,
  };
}

export interface CallResult {
  status: number;
  result?: any;
  error?: { status: string; message: string; details?: any };
}

export async function call(
  name: string,
  data: unknown,
  idToken?: string,
  extraHeaders: Record<string, string> = {},
): Promise<CallResult> {
  const headers: Record<string, string> = { "Content-Type": "application/json", ...extraHeaders };
  if (idToken) headers.Authorization = `Bearer ${idToken}`;
  const r = await fetch(`${FUNCTIONS_BASE}/${name}`, {
    method: "POST",
    headers,
    body: JSON.stringify({ data }),
  });
  const j = (await r.json()) as any;
  return { status: r.status, result: j.result, error: j.error };
}

export async function setUser(uid: string, fields: Record<string, unknown>): Promise<void> {
  await db.collection("users").doc(uid).set({ updatedAt: FieldValue.serverTimestamp(), ...fields }, { merge: true });
}

export async function createTeam(
  teamId: string,
  opts: {
    admins?: TestUser[];
    members?: TestUser[];
    billingStatus?: string;
    plan?: string;
    seats?: number;
  },
): Promise<void> {
  const members: Record<string, unknown> = {};
  for (const u of opts.admins ?? []) members[u.uid] = { role: "admin", email: u.email, addedAt: Date.now() };
  for (const u of opts.members ?? []) members[u.uid] = { role: "member", email: u.email, addedAt: Date.now() };
  await db.collection("teams").doc(teamId).set({
    name: `Team ${teamId}`,
    plan: opts.plan ?? "team",
    seats: opts.seats ?? 5,
    billingStatus: opts.billingStatus ?? "active",
    members,
    createdAt: FieldValue.serverTimestamp(),
    updatedAt: FieldValue.serverTimestamp(),
  });
  for (const u of [...(opts.admins ?? []), ...(opts.members ?? [])]) {
    await setUser(u.uid, { email: u.email, plan: "team", blocked: false, teamId });
  }
}

export function signBilling(rawBody: string, secret: string, t = Math.floor(Date.now() / 1000)): string {
  const v1 = createHmac("sha256", secret).update(`${t}.${rawBody}`).digest("hex");
  return `t=${t},v1=${v1}`;
}

export async function postWebhook(
  rawBody: string,
  headers: Record<string, string>,
  method = "POST",
): Promise<{ status: number; body: any }> {
  const r = await fetch(`${FUNCTIONS_BASE}/billingWebhook`, {
    method,
    headers: { "Content-Type": "application/json", ...headers },
    body: method === "GET" ? undefined : rawBody,
  });
  const text = await r.text();
  let body: any = text;
  try {
    body = JSON.parse(text);
  } catch {
    /* not JSON */
  }
  return { status: r.status, body };
}
