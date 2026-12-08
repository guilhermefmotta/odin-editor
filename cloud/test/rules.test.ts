import { readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import {
  initializeTestEnvironment,
  assertFails,
  assertSucceeds,
  RulesTestEnvironment,
} from "@firebase/rules-unit-testing";
import { doc, getDoc, setDoc, collection, getDocs } from "firebase/firestore";
import { PROJECT, uniq } from "./helpers.ts";

const here = dirname(fileURLToPath(import.meta.url));

describe("firestore.rules", () => {
  let env: RulesTestEnvironment;
  const alice = uniq("alice");
  const bob = uniq("bob");
  const teamId = uniq("rules-team");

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
    });
  });

  after(async () => {
    // Do not clearFirestore(): the functions tests share this emulator project.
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
    await assertFails(getDoc(doc(db, "users", alice)));
    const notAdmin = env.authenticatedContext(uniq("op2"), { odinAdmin: "true" }).firestore();
    await assertFails(setDoc(doc(notAdmin, "users", bob), { plan: "team" }, { merge: true }));
  });
});
