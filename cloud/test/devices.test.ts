// Devices (functions/src/devices.ts), the kill switch (versions.ts) and the abuse signal.
import assert from "node:assert/strict";
import { createPublicKey, verify } from "node:crypto";
import { call, createTeam, db, devPublicKeyB64, setUser, signIn, signUp, testDevice, uniq, TestUser } from "./helpers.ts";

const INSTALL = "install_devices-0123456789";

function issue(u: TestUser, device: ReturnType<typeof testDevice>, extra: Record<string, unknown> = {}, headers: Record<string, string> = {}) {
  return call("issueLicense", { installId: INSTALL, device, ...extra }, u.idToken, headers);
}

function decode(license: string) {
  const [payloadB64, sigB64] = license.split(".");
  const raw = Buffer.from(devPublicKeyB64(), "base64");
  const pub = createPublicKey({ key: { kty: "OKP", crv: "Ed25519", x: raw.toString("base64url") }, format: "jwk" });
  assert.ok(verify(null, Buffer.from(payloadB64, "ascii"), pub, Buffer.from(sigB64, "base64url")), "signed by the dev key");
  return JSON.parse(Buffer.from(payloadB64, "base64url").toString("utf8"));
}

async function proUser(): Promise<TestUser> {
  const u = await signUp();
  await setUser(u.uid, { email: u.email, plan: "pro", blocked: false, teamId: null });
  return u;
}

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

describe("devices", () => {
  it("records a device, binds the license to it and lists it", async () => {
    const u = await proUser();
    const d = testDevice(uniq("mac"), { name: "  Dana's\nMacBook  " });
    const r = await issue(u, d, {}, { "X-Country-Code": "br" });
    assert.equal(r.status, 200, JSON.stringify(r.error));
    const payload = decode(r.result.license);
    assert.equal(payload.deviceHash, d.hash);
    assert.deepEqual(r.result.devices, { limit: 3, active: 1, enforced: true });

    const doc = (await db.collection("devices").doc(u.uid).collection("items").doc(d.hash).get()).data()!;
    assert.equal(doc.name, "Dana's MacBook");
    assert.equal(doc.os, "macos");
    assert.equal(doc.version, "1.5.0");
    assert.equal(doc.lastIpCountry, "BR");
    assert.equal(doc.revoked, false);
    assert.ok(Math.abs(doc.firstSeen - Date.now()) < 60000 && doc.lastSeen >= doc.firstSeen);
    assert.equal(JSON.stringify(doc).includes(INSTALL), false, "only a hash of the install id is kept");

    const list = await call("listDevices", { deviceHash: d.hash }, u.idToken);
    assert.equal(list.status, 200, JSON.stringify(list.error));
    assert.equal(list.result.limit, 3);
    assert.equal(list.result.active, 1);
    assert.equal(list.result.enforced, true);
    assert.equal(list.result.devices.length, 1);
    assert.equal(list.result.devices[0].current, true);
    assert.equal(list.result.devices[0].name, "Dana's MacBook");
  });

  it("refuses the 4th device of a paid seat with the list, then lets it in after a revoke", async () => {
    const u = await proUser();
    const devices = [1, 2, 3].map((i) => testDevice(uniq(`d${i}`)));
    for (const d of devices) assert.equal((await issue(u, d)).status, 200);
    // the same devices again: still fine
    assert.equal((await issue(u, devices[0])).status, 200);

    const fourth = testDevice(uniq("d4"), { name: "New laptop", os: "windows" });
    const refused = await issue(u, fourth);
    assert.equal(refused.error?.status, "FAILED_PRECONDITION");
    assert.equal(refused.error?.details?.reason, "device_limit");
    assert.equal(refused.error?.details?.limit, 3);
    const listed = refused.error?.details?.devices as any[];
    assert.equal(listed.length, 3);
    assert.deepEqual(new Set(listed.map((d) => d.hash)), new Set(devices.map((d) => d.hash)));
    assert.ok(listed.every((d) => d.current === false && d.active === true && typeof d.lastSeen === "number"));
    // nothing was written for the refused device
    assert.equal((await db.collection("devices").doc(u.uid).collection("items").doc(fourth.hash).get()).exists, false);

    // revoke one from the new device, try again
    const rv = await call("revokeDevice", { deviceHash: devices[1].hash, currentHash: fourth.hash }, u.idToken);
    assert.equal(rv.status, 200, JSON.stringify(rv.error));
    assert.equal(rv.result.active, 2);
    assert.equal(rv.result.devices.find((d: any) => d.hash === devices[1].hash).revoked, true);
    const again = await issue(u, fourth);
    assert.equal(again.status, 200, JSON.stringify(again.error));
    assert.equal(decode(again.result.license).deviceHash, fourth.hash);
    assert.deepEqual(again.result.devices, { limit: 3, active: 3, enforced: true });
  });

  it("counts a team seat the same way and leaves free accounts unlimited", async () => {
    const admin = await signUp();
    await createTeam(uniq("dev-team"), { admins: [admin] });
    for (let i = 0; i < 3; i++) assert.equal((await issue(admin, testDevice(uniq("t")))).status, 200);
    assert.equal((await issue(admin, testDevice(uniq("t")))).error?.details?.reason, "device_limit");

    const free = await signUp();
    for (let i = 0; i < 5; i++) {
      const r = await issue(free, testDevice(uniq("f")));
      assert.equal(r.status, 200, JSON.stringify(r.error));
      assert.equal(r.result.devices.enforced, false);
    }
  });

  it("frees a device not seen for 30 days", async () => {
    const u = await proUser();
    const old = testDevice(uniq("old"));
    for (const d of [old, testDevice(uniq("a")), testDevice(uniq("b"))]) assert.equal((await issue(u, d)).status, 200);
    await db.collection("devices").doc(u.uid).collection("items").doc(old.hash).update({ lastSeen: Date.now() - 31 * 86400 * 1000 });
    const r = await issue(u, testDevice(uniq("c")));
    assert.equal(r.status, 200, JSON.stringify(r.error));
    // the old one coming back now counts as a 4th
    assert.equal((await issue(u, old)).error?.details?.reason, "device_limit");
  });

  it("refuses a revoked device until it signs in again", async () => {
    const u = await proUser();
    const a = testDevice(uniq("a"));
    const b = testDevice(uniq("b"));
    assert.equal((await issue(u, a)).status, 200);
    assert.equal((await issue(u, b)).status, 200);
    assert.equal((await call("revokeDevice", { deviceHash: a.hash }, u.idToken)).status, 200);

    const refused = await issue(u, a);
    assert.equal(refused.error?.status, "PERMISSION_DENIED");
    assert.equal(refused.error?.details?.reason, "device_revoked");
    // `reactivate` with a token from before the revocation: still refused
    assert.equal((await issue(u, a, { reactivate: true })).error?.details?.reason, "device_revoked");
    // a fresh sign-in on that device (auth_time after the revocation) brings it back
    await sleep(1100);
    const fresh = await signIn(u.email);
    const back = await issue(fresh, a, { reactivate: true });
    assert.equal(back.status, 200, JSON.stringify(back.error));
    const doc = (await db.collection("devices").doc(u.uid).collection("items").doc(a.hash).get()).data()!;
    assert.equal(doc.revoked, false);
  });

  it("refuses a device an operator blocked, even after a new sign-in", async () => {
    const u = await proUser();
    const d = testDevice(uniq("blk"));
    assert.equal((await issue(u, d)).status, 200);
    await db.collection("devices").doc(u.uid).collection("items").doc(d.hash).update({ revoked: true, blockedByAdmin: true, revokedAt: Date.now() });
    await sleep(1100);
    const fresh = await signIn(u.email);
    const r = await issue(fresh, d, { reactivate: true });
    assert.equal(r.error?.status, "PERMISSION_DENIED");
    assert.equal(r.error?.details?.reason, "device_blocked");
    const list = await call("listDevices", {}, u.idToken);
    assert.equal(list.result.devices[0].blocked, true);
  });

  it("refuses a blocked account and checks its arguments", async () => {
    const u = await signUp();
    assert.equal((await call("listDevices", { deviceHash: "nope" }, u.idToken)).error?.status, "INVALID_ARGUMENT");
    assert.equal((await call("revokeDevice", {}, u.idToken)).error?.status, "INVALID_ARGUMENT");
    assert.equal((await call("revokeDevice", { deviceHash: testDevice("none").hash }, u.idToken)).error?.status, "NOT_FOUND");
    assert.equal((await call("listDevices", {})).error?.status, "UNAUTHENTICATED");
    await setUser(u.uid, { email: u.email, plan: "pro", blocked: true, teamId: null });
    assert.equal((await call("listDevices", {}, u.idToken)).error?.details?.reason, "blocked");
    assert.equal((await issue(u, testDevice("x"))).error?.details?.reason, "blocked");
  });

  it("cannot revoke another account's device", async () => {
    const a = await proUser();
    const b = await proUser();
    const d = testDevice(uniq("own"));
    assert.equal((await issue(a, d)).status, 200);
    assert.equal((await call("revokeDevice", { deviceHash: d.hash }, b.idToken)).error?.status, "NOT_FOUND");
    const doc = (await db.collection("devices").doc(a.uid).collection("items").doc(d.hash).get()).data()!;
    assert.equal(doc.revoked, false);
  });
});

describe("kill switch", () => {
  const ref = db.collection("config").doc("app");
  afterEach(async () => {
    await ref.delete();
  });

  it("refuses a disabled version with a signed status license and no features", async () => {
    await ref.set({ disabledVersions: ["1.4.0"], message: "Odin 1.4.0 has a bug: update to 1.4.1." });
    const admin = await signUp();
    await createTeam(uniq("ks-team"), { admins: [admin] });
    const r = await issue(admin, testDevice(uniq("ks"), { version: "v1.4.0-2-gabcdef" }));
    assert.equal(r.error?.status, "FAILED_PRECONDITION");
    assert.equal(r.error?.message, "Odin 1.4.0 has a bug: update to 1.4.1.");
    assert.equal(r.error?.details?.reason, "version_unsupported");
    const status = decode(r.error?.details?.license);
    assert.equal(status.status, "version_unsupported");
    assert.equal(status.statusMessage, "Odin 1.4.0 has a bug: update to 1.4.1.");
    assert.deepEqual(status.features, []);
    assert.equal(status.plan, "team");
    // a supported version is fine
    assert.equal((await issue(admin, testDevice(uniq("ks"), { version: "1.4.1" }))).status, 200);
  });

  it("refuses versions under minVersionForPremium; unknown versions only when asked", async () => {
    await ref.set({ minVersionForPremium: "2.0.0" });
    const u = await proUser();
    const old = await issue(u, testDevice(uniq("m"), { version: "1.9.9" }));
    assert.equal(old.error?.details?.reason, "version_unsupported");
    assert.match(old.error?.message ?? "", /no longer supported/);
    assert.equal((await issue(u, testDevice(uniq("m"), { version: "2.0.0" }))).status, 200);
    assert.equal((await issue(u, testDevice(uniq("m"), { version: "dev" }))).status, 200);
    await ref.set({ minVersionForPremium: "2.0.0", blockUnknownVersions: true });
    assert.equal((await issue(u, testDevice(uniq("m"), { version: "dev" }))).error?.details?.reason, "version_unsupported");
  });
});

describe("abuse signal", () => {
  it("flags an account renewing from more than 3 countries in 24 hours, without blocking", async () => {
    const u = await proUser();
    const d = testDevice(uniq("travel"));
    for (const cc of ["BR", "US", "DE"]) {
      assert.equal((await issue(u, d, {}, { "X-Country-Code": cc, "X-Forwarded-For": "203.0.113.7, 10.0.0.1" })).status, 200);
    }
    assert.equal((await db.collection("adminFlags").doc(`${u.uid}__many_countries`).get()).exists, false);
    const r = await issue(u, d, {}, { "CF-IPCountry": "JP" });
    assert.equal(r.status, 200, "never blocked");
    const flag = (await db.collection("adminFlags").doc(`${u.uid}__many_countries`).get()).data()!;
    assert.equal(flag.kind, "many_countries");
    assert.equal(flag.resolved, false);
    assert.deepEqual(flag.countries, ["BR", "DE", "JP", "US"]);

    // the full IP only in the short-lived log, with its expiry
    const logs = await db.collection("ipLog").where("uid", "==", u.uid).get();
    assert.ok(logs.size >= 3);
    const withIp = logs.docs.map((x) => x.data()).find((x) => x.ip === "203.0.113.7");
    assert.ok(withIp, "first X-Forwarded-For hop logged");
    const ttlDays = (withIp.expireAt.toMillis() - withIp.at) / 86400000;
    assert.equal(Math.round(ttlDays), 7);
    const dev = (await db.collection("devices").doc(u.uid).collection("items").doc(d.hash).get()).data()!;
    assert.equal(dev.lastIpCountry, "JP");
    assert.equal(JSON.stringify(dev).includes("203.0.113.7"), false, "devices keep the country only");
  });
});
