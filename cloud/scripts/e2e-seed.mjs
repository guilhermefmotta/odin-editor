#!/usr/bin/env node
// Seeds the emulators for the C++ end-to-end test:
//   Auth user e2e@odin.test / e2e-password-1, admin of team "e2e-team" (team plan, 5 seats, active).
// Emulator-only: refuses to run without FIRESTORE_EMULATOR_HOST and FIREBASE_AUTH_EMULATOR_HOST.
import { initializeApp } from "firebase-admin/app";
import { getAuth } from "firebase-admin/auth";
import { getFirestore, FieldValue } from "firebase-admin/firestore";

if (!process.env.FIRESTORE_EMULATOR_HOST || !process.env.FIREBASE_AUTH_EMULATOR_HOST) {
  console.error("e2e-seed: emulator env not set (run under firebase emulators:exec)");
  process.exit(1);
}
const projectId = process.env.GCLOUD_PROJECT || "demo-odin-editor-app";
if (!projectId.startsWith("demo-")) {
  console.error(`e2e-seed: refusing to seed non-demo project ${projectId}`);
  process.exit(1);
}
initializeApp({ projectId });
const auth = getAuth();
const db = getFirestore();

const EMAIL = "e2e@odin.test";
const PASSWORD = "e2e-password-1";
const TEAM_ID = "e2e-team";

let user;
try {
  user = await auth.getUserByEmail(EMAIL);
  await auth.updateUser(user.uid, { password: PASSWORD });
} catch (e) {
  if (e?.code !== "auth/user-not-found") throw e;
  user = await auth.createUser({ email: EMAIL, password: PASSWORD });
}

await db.collection("teams").doc(TEAM_ID).set({
  name: "E2E Team",
  plan: "team",
  seats: 5,
  billingStatus: "active",
  members: { [user.uid]: { role: "admin", email: EMAIL, addedAt: Date.now() } },
  createdAt: FieldValue.serverTimestamp(),
  updatedAt: FieldValue.serverTimestamp(),
});
await db.collection("users").doc(user.uid).set({
  email: EMAIL,
  plan: "team",
  blocked: false,
  teamId: TEAM_ID,
  updatedAt: FieldValue.serverTimestamp(),
});
console.log(`e2e-seed: ${EMAIL} is admin of ${TEAM_ID} (project ${projectId})`);
