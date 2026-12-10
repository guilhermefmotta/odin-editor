import { readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import {
  initializeTestEnvironment,
  assertFails,
  assertSucceeds,
  RulesTestEnvironment,
} from "@firebase/rules-unit-testing";
import { doc, getDoc, setDoc, updateDoc, deleteDoc, collection, getDocs, query, where } from "firebase/firestore";
import { PROJECT, uniq } from "./helpers.ts";

const here = dirname(fileURLToPath(import.meta.url));

describe("firestore.rules", () => {
  let env: RulesTestEnvironment;
  const alice = uniq("alice");
  const bob = uniq("bob");
  const teamId = uniq("rules-team");
  const hash = "a".repeat(64);

  before(async () => {
    const [host, port] = (process.env.FIRESTORE_EMULATOR_HOST ?? "127.0.0.1:8080").split(":");
    env = await initializeTestEnvironment({
      projectId: PROJECT,
      firestore: { rules: readFileSync(resolve(here, "..", "firestore.rules"), "utf8"), host, port: Number(port) },
    });
    await env.withSecurityRulesDisabled(async (ctx) => {
      const db = ctx.firestore();
      await setDoc(doc(db, "users", alice), { email: "a@odin.test", plan: "pro", blocked: false, teamId });
      await setDoc(doc(db, "users", bob), { email: "b@odin.test", plan: "free", blocked: false, teamId: null });
      await setDoc(doc(db, "teams", teamId), { name: "T", plan: "team", members: { [alice]: { role: "admin" } } });
      await setDoc(doc(db, "teams", teamId, "assets", "skill__x"), { content: "secret" });
      await setDoc(doc(db, "licenses", uniq("lic")), { uid: alice });
      await setDoc(doc(db, "rateLimits", `${alice}__issueLicense`), { count: 1 });
      await setDoc(doc(db, "devices", alice, "items", hash), { name: "Mac", os: "macos", lastSeen: 1, revoked: false, blockedByAdmin: false });
      await setDoc(doc(db, "adminFlags", `${alice}__many_countries`), { uid: alice, kind: "many_countries", resolved: false });
      await setDoc(doc(db, "config", "app"), { disabledVersions: [] });
      await setDoc(doc(db, "ipLog", uniq("ip")), { uid: alice, ip: "203.0.113.1" });
      await setDoc(doc(db, "usage", alice), { countries: { BR: 1 } });
    });
  });

  after(async () => {
    // Do not clearFirestore(): the functions tests share this emulator project.
    await env?.withSecurityRulesDisabled(async (ctx) => {
      await deleteDoc(doc(ctx.firestore(), "config", "app")); // the kill switch back off
    });
    await env?.cleanup();
  });

  it("lets a user read only their own users doc", async () => {
    const db = env.authenticatedContext(alice).firestore();
    await assertSucceeds(getDoc(doc(db, "users", alice)));
    await assertFails(getDoc(doc(db, "users", bob)));
    await assertFails(getDocs(collection(db, "users")));
  });

  it("denies unauthenticated reads", async () => {
    const db = env.unauthenticatedContext().firestore();
    await assertFails(getDoc(doc(db, "users", alice)));
  });

  it("denies teams, assets, licenses and rate limits to clients", async () => {
    const db = env.authenticatedContext(alice).firestore();
    await assertFails(getDoc(doc(db, "teams", teamId)));
    await assertFails(getDoc(doc(db, "teams", teamId, "assets", "skill__x")));
    await assertFails(getDocs(collection(db, "licenses")));
    await assertFails(getDoc(doc(db, "rateLimits", `${alice}__issueLicense`)));
  });

  it("denies client writes, including to the user's own doc", async () => {
    const db = env.authenticatedContext(alice).firestore();
    await assertFails(setDoc(doc(db, "users", alice), { plan: "team" }, { merge: true }));
    await assertFails(setDoc(doc(db, "users", bob), { plan: "team" }));
    await assertFails(setDoc(doc(db, "teams", teamId), { seats: 999 }, { merge: true }));
    await assertFails(setDoc(doc(db, "licenses", "x"), { uid: alice }));
  });

  it("lets odinAdmin write users and teams but not the rest", async () => {
    const db = env.authenticatedContext(uniq("op"), { odinAdmin: true }).firestore();
    await assertSucceeds(setDoc(doc(db, "users", bob), { plan: "pro" }, { merge: true }));
    await assertSucceeds(setDoc(doc(db, "teams", teamId), { seats: 7 }, { merge: true }));
    await assertFails(setDoc(doc(db, "teams", teamId, "assets", "skill__y"), { content: "x" }));
    await assertFails(setDoc(doc(db, "licenses", "y"), { uid: bob }));
    const notAdmin = env.authenticatedContext(uniq("op2"), { odinAdmin: "true" }).firestore();
    await assertFails(setDoc(doc(notAdmin, "users", bob), { plan: "team" }, { merge: true }));
  });

  it("lets odinAdmin read what the admin page shows", async () => {
    const db = env.authenticatedContext(uniq("op"), { odinAdmin: true }).firestore();
    await assertSucceeds(getDoc(doc(db, "users", alice)));
    await assertSucceeds(getDocs(query(collection(db, "users"), where("email", ">=", "a"), where("email", "<=", "a\uf8ff"))));
    await assertSucceeds(getDoc(doc(db, "teams", teamId)));
    await assertSucceeds(getDocs(collection(db, "devices", alice, "items")));
    await assertSucceeds(getDocs(query(collection(db, "adminFlags"), where("resolved", "==", false))));
    await assertSucceeds(getDoc(doc(db, "config", "app")));
    // never the IP log, the usage counters, licenses or team assets
    await assertFails(getDocs(collection(db, "ipLog")));
    await assertFails(getDoc(doc(db, "usage", alice)));
    await assertFails(getDocs(collection(db, "licenses")));
    await assertFails(getDoc(doc(db, "teams", teamId, "assets", "skill__x")));
  });

  it("lets odinAdmin revoke / block a device and resolve a flag, nothing else on them", async () => {
    const db = env.authenticatedContext(uniq("op"), { odinAdmin: true }).firestore();
    const dev = doc(db, "devices", alice, "items", hash);
    await assertSucceeds(updateDoc(dev, { revoked: true, revokedAt: 5, revokedBy: "admin:op@odin.dev" }));
    await assertSucceeds(updateDoc(dev, { blockedByAdmin: true }));
    await assertSucceeds(updateDoc(dev, { revoked: false, blockedByAdmin: false }));
    await assertFails(updateDoc(dev, { name: "renamed" }));
    await assertFails(updateDoc(dev, { lastSeen: 999 }));
    await assertFails(setDoc(doc(db, "devices", alice, "items", "b".repeat(64)), { name: "new" }));
    const flag = doc(db, "adminFlags", `${alice}__many_countries`);
    await assertSucceeds(updateDoc(flag, { resolved: true, resolvedAt: 1, resolvedBy: "op" }));
    await assertFails(updateDoc(flag, { kind: "other" }));
    await assertSucceeds(setDoc(doc(db, "config", "app"), { disabledVersions: ["1.0.0"] }, { merge: true }));
    await assertFails(setDoc(doc(db, "ipLog", "x"), { ip: "1.1.1.1" }));
  });

  it("denies devices, flags, the config and the IP log to signed-in users", async () => {
    const db = env.authenticatedContext(alice).firestore();
    await assertFails(getDocs(collection(db, "devices", alice, "items")));
    await assertFails(getDoc(doc(db, "devices", alice, "items", hash)));
    await assertFails(updateDoc(doc(db, "devices", alice, "items", hash), { revoked: false }));
    await assertFails(getDoc(doc(db, "adminFlags", `${alice}__many_countries`)));
    await assertFails(getDoc(doc(db, "config", "app")));
    await assertFails(setDoc(doc(db, "config", "app"), { disabledVersions: [] }));
    await assertFails(getDoc(doc(db, "usage", alice)));
    const notAdmin = env.authenticatedContext(uniq("op3"), { odinAdmin: "true" }).firestore();
    await assertFails(getDoc(doc(notAdmin, "config", "app")));
    await assertFails(getDocs(collection(notAdmin, "devices", alice, "items")));
  });
});
