import assert from "node:assert/strict";
import { createHash, createPublicKey, verify } from "node:crypto";
import { call, createTeam, db, devPublicKeyB64, setUser, signUp, testDevice, uniq } from "./helpers.ts";

const INSTALL_ID = "install_ABCDEF-0123456789";
const DEVICE = testDevice("license-tests");

function verifyLicense(license: string) {
  const [payloadB64, sigB64, extra] = license.split(".");
  assert.equal(extra, undefined, "license has exactly two segments");
  assert.match(payloadB64, /^[A-Za-z0-9_-]+$/, "payload is unpadded base64url");
  assert.match(sigB64, /^[A-Za-z0-9_-]+$/, "signature is unpadded base64url");
  const raw = Buffer.from(devPublicKeyB64(), "base64");
  assert.equal(raw.length, 32);
  const pub = createPublicKey({ key: { kty: "OKP", crv: "Ed25519", x: raw.toString("base64url") }, format: "jwk" });
  const sig = Buffer.from(sigB64, "base64url");
  assert.equal(sig.length, 64);
  assert.ok(verify(null, Buffer.from(payloadB64, "ascii"), pub, sig), "signature verifies over payloadB64 ASCII");
  const tampered = payloadB64.slice(0, -1) + (payloadB64.endsWith("A") ? "B" : "A");
  assert.ok(!verify(null, Buffer.from(tampered, "ascii"), pub, sig), "tampered payload rejected");
  const kid = createHash("sha256").update(raw).digest("hex").slice(0, 16);
  return { payload: JSON.parse(Buffer.from(payloadB64, "base64url").toString("utf8")), kid };
}

describe("issueLicense", () => {
  it("issues a signed free license with the exact payload shape", async () => {
    const u = await signUp(`  ${uniq("Mixed")}@Odin.Test`.trim());
    const r = await call("issueLicense", { installId: INSTALL_ID, device: DEVICE }, u.idToken);
    assert.equal(r.status, 200, JSON.stringify(r.error));
    const { license, payload, publicKeyId } = r.result;
    const { payload: decoded, kid } = verifyLicense(license);
    assert.deepEqual(decoded, payload, "returned payload equals the signed one");
    assert.equal(publicKeyId, kid);
    assert.deepEqual(Object.keys(decoded), [
      "v", "kid", "uid", "emailHash", "plan", "teamId", "role", "features", "blocked", "iat", "exp", "installId",
      "deviceHash", "status", "statusMessage",
    ]);
    assert.equal(decoded.deviceHash, DEVICE.hash);
    assert.equal(decoded.status, "ok");
    assert.equal(decoded.statusMessage, "");
    assert.deepEqual(r.result.devices, { limit: 3, active: 1, enforced: false });
    assert.equal(decoded.v, 1);
    assert.equal(decoded.kid, kid);
    assert.equal(decoded.uid, u.uid);
    assert.equal(decoded.emailHash, createHash("sha256").update(u.email.trim().toLowerCase()).digest("hex"));
    assert.equal(decoded.plan, "free");
    assert.equal(decoded.teamId, "");
    assert.equal(decoded.role, "");
    assert.deepEqual(decoded.features, []);
    assert.equal(decoded.blocked, false);
    assert.equal(decoded.installId, INSTALL_ID);
    assert.ok(Math.abs(decoded.iat - Date.now() / 1000) < 120);
    assert.equal(decoded.exp, decoded.iat + 14 * 86400);

    const audit = await db.collection("licenses").where("uid", "==", u.uid).get();
    assert.equal(audit.size, 1);
    const a = audit.docs[0].data();
    assert.equal(a.kid, kid);
    assert.equal(a.plan, "free");
    assert.equal(a.installIdHash, createHash("sha256").update(INSTALL_ID).digest("hex"));
    assert.equal(a.exp, decoded.exp);
    assert.equal(a.deviceHash, DEVICE.hash);
  });

  it("reports pro for users.plan == pro", async () => {
    const u = await signUp();
    await setUser(u.uid, { email: u.email, plan: "pro", blocked: false, teamId: null });
    const r = await call("issueLicense", { installId: INSTALL_ID, device: DEVICE }, u.idToken);
    const { payload } = verifyLicense(r.result.license);
    assert.equal(payload.plan, "pro");
    assert.deepEqual(payload.features, []);
  });

  it("rejects a bad installId", async () => {
    const u = await signUp();
    for (const installId of [undefined, "", "short", "has space in it ok?", "x".repeat(129), 1234567890123456789]) {
      const r = await call("issueLicense", { installId, device: DEVICE }, u.idToken);
      assert.equal(r.error?.status, "INVALID_ARGUMENT", `installId=${String(installId)}`);
    }
  });

  it("requires a device with a well-formed hash", async () => {
    const u = await signUp();
    const missing = await call("issueLicense", { installId: INSTALL_ID }, u.idToken);
    assert.equal(missing.error?.status, "INVALID_ARGUMENT");
    assert.equal(missing.error?.details?.reason, "device_required");
    for (const hash of ["", "abc", "A".repeat(64), "g".repeat(64), 42]) {
      const r = await call("issueLicense", { installId: INSTALL_ID, device: { ...DEVICE, hash } }, u.idToken);
      assert.equal(r.error?.status, "INVALID_ARGUMENT", `hash=${String(hash)}`);
    }
  });

  it("requires authentication", async () => {
    const r = await call("issueLicense", { installId: INSTALL_ID, device: DEVICE });
    assert.equal(r.error?.status, "UNAUTHENTICATED");
    assert.equal(r.status, 401);
  });

  it("refuses a blocked user with reason blocked", async () => {
    const u = await signUp();
    await setUser(u.uid, { email: u.email, plan: "pro", blocked: true, teamId: null });
    const r = await call("issueLicense", { installId: INSTALL_ID, device: DEVICE }, u.idToken);
    assert.equal(r.status, 403);
    assert.equal(r.error?.status, "PERMISSION_DENIED");
    assert.equal(r.error?.message, "account blocked");
    assert.deepEqual(r.error?.details, { reason: "blocked" });
  });

  it("grants team_workspace to a team-entitled member", async () => {
    const admin = await signUp();
    const member = await signUp();
    const teamId = uniq("lic-team");
    await createTeam(teamId, { admins: [admin], members: [member], billingStatus: "past_due" });
    const r = await call("issueLicense", { installId: INSTALL_ID, device: DEVICE }, member.idToken);
    const { payload } = verifyLicense(r.result.license);
    assert.equal(payload.plan, "team");
    assert.equal(payload.teamId, teamId);
    assert.equal(payload.role, "member");
    assert.deepEqual(payload.features, ["team_workspace"]);
    const ra = await call("issueLicense", { installId: INSTALL_ID, device: DEVICE }, admin.idToken);
    assert.equal(ra.result.payload.role, "admin");
  });

  it("falls back to free when the team's billing is canceled", async () => {
    const admin = await signUp();
    const teamId = uniq("lic-canceled");
    await createTeam(teamId, { admins: [admin], billingStatus: "canceled" });
    const r = await call("issueLicense", { installId: INSTALL_ID, device: DEVICE }, admin.idToken);
    const { payload } = verifyLicense(r.result.license);
    assert.equal(payload.plan, "free");
    assert.equal(payload.teamId, "");
    assert.equal(payload.role, "");
    assert.deepEqual(payload.features, []);
  });

  it("rate limits at 30 per hour", async () => {
    const u = await signUp();
    const statuses: number[] = [];
    for (let i = 0; i < 30; i++) statuses.push((await call("issueLicense", { installId: INSTALL_ID, device: DEVICE }, u.idToken)).status);
    assert.deepEqual(statuses, new Array(30).fill(200));
    const r = await call("issueLicense", { installId: INSTALL_ID, device: DEVICE }, u.idToken);
    assert.equal(r.error?.status, "RESOURCE_EXHAUSTED");
    assert.equal(r.status, 429);
  });
});
