// issueLicense: an Ed25519-signed, offline-verifiable entitlement token.
//
// license = base64url(payloadJSON) + "." + base64url(Ed25519(ascii(base64url(payloadJSON))))
// (no padding; the signature covers the ASCII bytes of the first segment, not the JSON).
import { createHash, createPrivateKey, createPublicKey, sign, KeyObject } from "node:crypto";
import { onCall, HttpsError } from "firebase-functions/v2/https";
import { defineSecret } from "firebase-functions/params";
import { CALLABLE_OPTS, db, enforceRateLimit, loadEntitlement, requireUid, blockedError } from "./common";
import { parseDevice, registerDevice, recordUse, requestCountry, requestIp } from "./devices";
import { loadAppConfig, unsupportedReason } from "./versions";

export const ODIN_LICENSE_KEY = defineSecret("ODIN_LICENSE_KEY");

export const LICENSE_TTL_SECONDS = 14 * 86400;
const INSTALL_ID_RE = /^[A-Za-z0-9_-]{16,128}$/;

export interface LicensePayload {
  v: 1;
  kid: string;
  uid: string;
  emailHash: string;
  plan: "free" | "pro" | "team";
  teamId: string;
  role: "admin" | "member" | "";
  features: string[];
  blocked: false;
  iat: number;
  exp: number;
  installId: string;
  /** SHA-256 of the salt and the computer's id (devices.ts): the license works on that device only. */
  deviceHash: string;
  /** "ok", or "version_unsupported" (the kill switch: no features, `statusMessage` for the banner). */
  status: "ok" | "version_unsupported";
  statusMessage: string;
}

export function sha256Hex(data: string | Buffer): string {
  return createHash("sha256").update(data).digest("hex");
}

export function b64url(buf: Buffer): string {
  return buf.toString("base64").replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

interface SigningKey {
  privateKey: KeyObject;
  rawPublicKey: Buffer;
  kid: string;
}

let cachedPem: string | null = null;
let cachedKey: SigningKey | null = null;

/** Raw 32-byte Ed25519 public key of a public/private KeyObject. */
export function rawEd25519Public(key: KeyObject): Buffer {
  const pub = key.type === "private" ? createPublicKey(key) : key;
  const jwk = pub.export({ format: "jwk" }) as { x?: string };
  if (!jwk.x) throw new Error("not an Ed25519 key");
  return Buffer.from(jwk.x, "base64url");
}

/** kid = first 16 hex chars of sha256(raw 32-byte public key). */
export function keyIdFor(rawPublicKey: Buffer): string {
  return sha256Hex(rawPublicKey).slice(0, 16);
}

function signingKey(): SigningKey {
  let pem = ODIN_LICENSE_KEY.value() || "";
  // Tolerate a PEM stored with literal "\n" escapes.
  if (!pem.includes("\n") && pem.includes("\\n")) pem = pem.replace(/\\n/g, "\n");
  if (!pem.trim()) throw new HttpsError("internal", "license signing key is not configured");
  if (cachedKey && cachedPem === pem) return cachedKey;
  const privateKey = createPrivateKey({ key: pem, format: "pem" });
  if (privateKey.asymmetricKeyType !== "ed25519") {
    throw new HttpsError("internal", "license signing key must be Ed25519");
  }
  const rawPublicKey = rawEd25519Public(privateKey);
  cachedPem = pem;
  cachedKey = { privateKey, rawPublicKey, kid: keyIdFor(rawPublicKey) };
  return cachedKey;
}

function signLicense(payload: LicensePayload, key: SigningKey): string {
  const payloadB64 = b64url(Buffer.from(JSON.stringify(payload), "utf8"));
  const sig = sign(null, Buffer.from(payloadB64, "ascii"), key.privateKey);
  return `${payloadB64}.${b64url(sig)}`;
}

// issueLicense({installId, device: {hash, name, os, arch, version}, reactivate?})
//   -> {license, payload, publicKeyId, devices: {limit, active, enforced}}
// Refusals (HttpsError details.reason): blocked, version_unsupported (with a signed status
// license in details.license), device_blocked, device_revoked, device_limit (details.devices).
export const issueLicense = onCall(
  { ...CALLABLE_OPTS, secrets: [ODIN_LICENSE_KEY] },
  async (req) => {
    const uid = requireUid(req);
    const data = (req.data ?? {}) as { installId?: unknown; device?: unknown; reactivate?: unknown };
    const installId = data.installId;
    if (typeof installId !== "string" || !INSTALL_ID_RE.test(installId)) {
      throw new HttpsError("invalid-argument", "installId must match ^[A-Za-z0-9_-]{16,128}$");
    }
    const device = parseDevice(data.device);
    await enforceRateLimit(uid, "issueLicense");

    const ent = await loadEntitlement(uid);
    if (ent.blocked) throw blockedError();

    const key = signingKey();
    const email = (
      (req.auth?.token?.email as string | undefined) ??
      ent.user.email ??
      ""
    )
      .trim()
      .toLowerCase();
    const iat = Math.floor(Date.now() / 1000);
    const payload: LicensePayload = {
      v: 1,
      kid: key.kid,
      uid,
      emailHash: email ? sha256Hex(email) : "",
      plan: ent.effectivePlan,
      teamId: ent.teamEntitled && ent.teamId ? ent.teamId : "",
      role: ent.teamEntitled && ent.member ? ent.member.role : "",
      features: ent.features,
      blocked: false,
      iat,
      exp: iat + LICENSE_TTL_SECONDS,
      installId,
      deviceHash: device.hash,
      status: "ok",
      statusMessage: "",
    };

    // the kill switch: this version gets no premium features, and a signed word of it
    const unsupported = unsupportedReason(device.version, await loadAppConfig());
    if (unsupported) {
      const status: LicensePayload = { ...payload, features: [], status: "version_unsupported", statusMessage: unsupported };
      throw new HttpsError("failed-precondition", unsupported, {
        reason: "version_unsupported",
        license: signLicense(status, key),
      });
    }

    const country = requestCountry(req);
    const authTime = Number(req.auth?.token?.auth_time ?? 0);
    const devices = await registerDevice(uid, ent, device, installId, country, data.reactivate === true, authTime);
    await recordUse(uid, requestIp(req), country);

    const license = signLicense(payload, key);
    await db.collection("licenses").add({
      uid,
      plan: payload.plan,
      teamId: payload.teamId,
      installIdHash: sha256Hex(installId),
      deviceHash: device.hash,
      iat,
      exp: payload.exp,
      kid: key.kid,
    });

    return { license, payload, publicKeyId: key.kid, devices };
  },
);
