// Devices: the computers an account uses the premium features on (docs/cloud.md, "Devices").
//
// The editor sends a one-way hash of the computer's id (SHA-256 of a constant salt and the OS's
// machine id; never the id itself), its install id, the OS, the CPU architecture, the editor's
// version and a name the user can edit. They are kept in devices/{uid}/items/{deviceHash}.
//
// A paid seat (a Team member, or a personal Pro plan) has at most DEVICE_LIMIT active devices.
// Active: not revoked and seen in the last DEVICE_ACTIVE_DAYS days (an older one has no usable
// license left anyway: 14 days + 3 days of grace). The 4th device is refused with the list of
// devices, so the editor can offer to sign one out (revokeDevice) and try again.
//
// A revoked device is refused at its next renewal (its license runs out after exp + grace). Signing
// in again on that device brings it back (the ID token's auth_time is newer than the revocation),
// unless an operator blocked it (blockedByAdmin).
//
// Abuse signal (never a block): one account renewing from more than ABUSE_COUNTRIES countries in
// 24 hours is flagged in adminFlags/{uid}__many_countries. The full IP address is kept only in
// ipLog (a TTL of IP_LOG_TTL_DAYS days on expireAt); devices keep the coarse country.
import { createHash } from "node:crypto";
import { onCall, HttpsError, CallableRequest } from "firebase-functions/v2/https";
import { Timestamp } from "firebase-admin/firestore";
import { CALLABLE_OPTS, db, enforceRateLimit, loadEntitlement, requireUid, blockedError, Entitlement } from "./common";

export const DEVICE_ACTIVE_DAYS = 30;
export const IP_LOG_TTL_DAYS = 7;
const DAY_MS = 86400 * 1000;
const DEVICE_HASH_RE = /^[a-f0-9]{64}$/;
const OSES = ["macos", "windows", "linux"];

/** 3 devices per seat; ODIN_DEVICE_LIMIT overrides it (an integer >= 1). */
export function deviceLimit(): number {
  const n = Number(process.env.ODIN_DEVICE_LIMIT || "3");
  return Number.isInteger(n) && n >= 1 ? n : 3;
}

/** More than this many countries in 24 hours flags the account; ODIN_ABUSE_COUNTRIES overrides it. */
export function abuseCountries(): number {
  const n = Number(process.env.ODIN_ABUSE_COUNTRIES || "3");
  return Number.isInteger(n) && n >= 1 ? n : 3;
}

export interface DeviceInput {
  hash: string;
  name: string;
  os: string;
  arch: string;
  version: string;
}

export interface DeviceDoc {
  name?: string;
  os?: string;
  arch?: string;
  version?: string;
  installIdHash?: string;
  firstSeen?: number;
  lastSeen?: number;
  lastIpCountry?: string;
  revoked?: boolean;
  revokedAt?: number;
  revokedBy?: string;
  blockedByAdmin?: boolean;
}

function cleanText(v: unknown, max: number): string {
  if (typeof v !== "string") return "";
  // control characters out, whitespace collapsed, at most `max` characters
  return Array.from(v.replace(/[\u0000-\u001f\u007f]/g, " ").replace(/\s+/g, " ").trim()).slice(0, max).join("");
}

/** The request's `device`, checked; throws invalid-argument. */
export function parseDevice(raw: unknown): DeviceInput {
  if (!raw || typeof raw !== "object") {
    throw new HttpsError("invalid-argument", "device is required: update Odin", { reason: "device_required" });
  }
  const o = raw as Record<string, unknown>;
  if (typeof o.hash !== "string" || !DEVICE_HASH_RE.test(o.hash)) {
    throw new HttpsError("invalid-argument", "device.hash must be 64 lowercase hex characters");
  }
  const os = cleanText(o.os, 16).toLowerCase();
  return {
    hash: o.hash,
    name: cleanText(o.name, 64) || "Computer",
    os: OSES.includes(os) ? os : "other",
    arch: cleanText(o.arch, 16).toLowerCase() || "unknown",
    version: cleanText(o.version, 64) || "unknown",
  };
}

function header(req: CallableRequest<unknown>, name: string): string {
  const v = req.rawRequest?.headers?.[name];
  return (Array.isArray(v) ? v[0] : v ?? "").toString().trim();
}

/**
 * The caller's country (ISO 3166 alpha-2, upper case) from the headers a front end adds:
 * X-Country-Code (a custom header of an HTTPS load balancer: `{client_region}`),
 * X-Client-Geo-Location's region, CF-IPCountry (Cloudflare), X-AppEngine-Country.
 * "" when none is there (Cloud Functions alone adds none): the abuse check then does nothing.
 */
export function requestCountry(req: CallableRequest<unknown>): string {
  for (const name of ["x-country-code", "x-client-geo-location", "cf-ipcountry", "x-appengine-country"]) {
    let v = header(req, name);
    if (name === "x-client-geo-location") v = v.split(",")[0] ?? "";
    v = v.trim().toUpperCase();
    if (/^[A-Z]{2}$/.test(v) && v !== "XX" && v !== "ZZ") return v;
  }
  return "";
}

/** The caller's IP address (the first X-Forwarded-For hop, else the socket's). */
export function requestIp(req: CallableRequest<unknown>): string {
  const xff = header(req, "x-forwarded-for");
  const ip = xff ? xff.split(",")[0].trim() : (req.rawRequest?.ip ?? "");
  return ip.slice(0, 64);
}

export function devicesCol(uid: string) {
  return db.collection("devices").doc(uid).collection("items");
}

export function isActive(d: DeviceDoc, nowMs: number): boolean {
  return d.revoked !== true && typeof d.lastSeen === "number" && nowMs - d.lastSeen < DEVICE_ACTIVE_DAYS * DAY_MS;
}

export interface PublicDevice {
  hash: string;
  name: string;
  os: string;
  arch: string;
  version: string;
  firstSeen: number;
  lastSeen: number;
  lastIpCountry: string;
  revoked: boolean;
  blocked: boolean;
  active: boolean;
  current: boolean;
}

export function publicDevice(hash: string, d: DeviceDoc, nowMs: number, currentHash: string): PublicDevice {
  return {
    hash,
    name: d.name ?? "Computer",
    os: d.os ?? "other",
    arch: d.arch ?? "",
    version: d.version ?? "",
    firstSeen: d.firstSeen ?? 0,
    lastSeen: d.lastSeen ?? 0,
    lastIpCountry: d.lastIpCountry ?? "",
    revoked: d.revoked === true,
    blocked: d.blockedByAdmin === true,
    active: isActive(d, nowMs),
    current: hash === currentHash,
  };
}

/** Whether the device limit applies to this account (a paid seat: Team member or personal Pro). */
export function limitApplies(ent: Entitlement): boolean {
  return !ent.blocked && ent.effectivePlan !== "free";
}

export interface DeviceSummary {
  limit: number;
  active: number;
  enforced: boolean;
}

/**
 * Records this device for the account (issueLicense), enforcing the limit for a paid seat.
 * Throws permission-denied (device_blocked, device_revoked) or failed-precondition (device_limit,
 * with the account's devices in the details).
 */
export async function registerDevice(
  uid: string,
  ent: Entitlement,
  device: DeviceInput,
  installId: string,
  country: string,
  reactivate: boolean,
  authTimeSeconds: number,
): Promise<DeviceSummary> {
  const limit = deviceLimit();
  const enforced = limitApplies(ent);
  const col = devicesCol(uid);
  const ref = col.doc(device.hash);
  return db.runTransaction(async (tx) => {
    const snap = await tx.get(col);
    const nowMs = Date.now();
    const docs = new Map<string, DeviceDoc>();
    for (const d of snap.docs) docs.set(d.id, d.data() as DeviceDoc);
    const existing = docs.get(device.hash);

    if (existing?.blockedByAdmin === true) {
      throw new HttpsError("permission-denied", "this device was blocked", { reason: "device_blocked" });
    }
    // signed out of this account from another device: only a sign-in made here after that brings it back
    if (existing?.revoked === true) {
      const signedInAfter = authTimeSeconds * 1000 > (existing.revokedAt ?? 0);
      if (!reactivate || !signedInAfter) {
        throw new HttpsError("permission-denied", "this device was signed out of the account from another device", {
          reason: "device_revoked",
        });
      }
    }
    const others = [...docs.entries()].filter(([h, d]) => h !== device.hash && isActive(d, nowMs));
    const activeHere = existing !== undefined && existing.revoked !== true && isActive(existing, nowMs);
    if (enforced && !activeHere && others.length >= limit) {
      const devices = others
        .map(([h, d]) => publicDevice(h, d, nowMs, device.hash))
        .sort((a, b) => b.lastSeen - a.lastSeen);
      throw new HttpsError("failed-precondition", `device limit reached (${limit} devices): sign out another device`, {
        reason: "device_limit",
        limit,
        devices,
      });
    }
    const data: DeviceDoc = {
      name: device.name,
      os: device.os,
      arch: device.arch,
      version: device.version,
      installIdHash: createHash("sha256").update(installId).digest("hex"),
      lastSeen: nowMs,
      lastIpCountry: country || existing?.lastIpCountry || "",
      revoked: false,
      blockedByAdmin: false,
    };
    if (!existing) data.firstSeen = nowMs;
    tx.set(ref, data, { merge: true });
    return { limit, active: others.length + 1, enforced };
  });
}

/**
 * The abuse signal: the full IP into ipLog (deleted by Firestore's TTL after IP_LOG_TTL_DAYS days),
 * the country into usage/{uid}; more than abuseCountries() countries in 24 hours writes
 * adminFlags/{uid}__many_countries for an operator to look at. Never blocks anything.
 */
export async function recordUse(uid: string, ip: string, country: string): Promise<void> {
  const nowMs = Date.now();
  if (ip) {
    await db.collection("ipLog").add({
      uid,
      ip,
      country,
      at: nowMs,
      expireAt: Timestamp.fromMillis(nowMs + IP_LOG_TTL_DAYS * DAY_MS),
    });
  }
  if (!country) return;
  const ref = db.collection("usage").doc(uid);
  const countries = await db.runTransaction(async (tx) => {
    const snap = await tx.get(ref);
    const seen = ((snap.data()?.countries ?? {}) as Record<string, number>) || {};
    const recent: Record<string, number> = {};
    for (const [cc, at] of Object.entries(seen)) if (typeof at === "number" && nowMs - at < DAY_MS) recent[cc] = at;
    recent[country] = nowMs;
    tx.set(ref, { countries: recent, updatedAt: nowMs });
    return Object.keys(recent).sort();
  });
  if (countries.length > abuseCountries()) {
    await db
      .collection("adminFlags")
      .doc(`${uid}__many_countries`)
      .set(
        {
          uid,
          kind: "many_countries",
          detail: `license renewed from ${countries.length} countries in 24 hours`,
          countries,
          count: countries.length,
          at: nowMs,
          resolved: false,
        },
        { merge: true },
      );
  }
}

/** The account's devices, newest first, with the limit. */
export async function deviceList(uid: string, currentHash: string, ent: Entitlement) {
  const snap = await devicesCol(uid).get();
  const nowMs = Date.now();
  const devices = snap.docs
    .map((d) => publicDevice(d.id, d.data() as DeviceDoc, nowMs, currentHash))
    .sort((a, b) => Number(b.current) - Number(a.current) || b.lastSeen - a.lastSeen);
  return {
    limit: deviceLimit(),
    enforced: limitApplies(ent),
    active: devices.filter((d) => d.active).length,
    devices,
  };
}

function optionalHash(v: unknown): string {
  if (v === undefined || v === null || v === "") return "";
  if (typeof v !== "string" || !DEVICE_HASH_RE.test(v)) {
    throw new HttpsError("invalid-argument", "deviceHash must be 64 lowercase hex characters");
  }
  return v;
}

/** listDevices({deviceHash?}): the account's devices (`current` marks deviceHash). */
export const listDevices = onCall(CALLABLE_OPTS, async (req) => {
  const uid = requireUid(req);
  const current = optionalHash((req.data as { deviceHash?: unknown } | null)?.deviceHash);
  await enforceRateLimit(uid, "listDevices");
  const ent = await loadEntitlement(uid);
  if (ent.blocked) throw blockedError();
  return deviceList(uid, current, ent);
});

/** revokeDevice({deviceHash, currentHash?}): signs a device out of the premium features. */
export const revokeDevice = onCall(CALLABLE_OPTS, async (req) => {
  const uid = requireUid(req);
  const data = (req.data ?? {}) as { deviceHash?: unknown; currentHash?: unknown };
  const hash = optionalHash(data.deviceHash);
  if (!hash) throw new HttpsError("invalid-argument", "deviceHash is required");
  const current = optionalHash(data.currentHash);
  await enforceRateLimit(uid, "revokeDevice");
  const ent = await loadEntitlement(uid);
  if (ent.blocked) throw blockedError();
  const ref = devicesCol(uid).doc(hash);
  const snap = await ref.get();
  if (!snap.exists) throw new HttpsError("not-found", "no such device on this account");
  await ref.update({ revoked: true, revokedAt: Date.now(), revokedBy: uid });
  return deviceList(uid, current, ent);
});
