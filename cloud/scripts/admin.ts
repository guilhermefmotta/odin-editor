#!/usr/bin/env -S npx tsx
// Odin cloud operator CLI.
//
//   cd cloud && npm run admin -- <command> [args] [--project <id>]
//   (or: npx tsx scripts/admin.ts <command> ...)
//
// Credentials: Application Default Credentials (`gcloud auth application-default login`
// or GOOGLE_APPLICATION_CREDENTIALS=<service account json>). Against the emulators set
// FIRESTORE_EMULATOR_HOST=127.0.0.1:8080 FIREBASE_AUTH_EMULATOR_HOST=127.0.0.1:9099
// and pass --project demo-odin-editor-app. --project defaults to odin-editor-app.
//
// Commands:
//   show <email|uid>
//   block <email|uid>                      also revokes refresh tokens
//   unblock <email|uid>
//   set-plan <email|uid> free|pro|team
//   create-team <teamId> --name "<name>" --seats N --admin <email|uid> [--billing <status>]
//   add-member <teamId> <email|uid> [--role admin|member]
//   remove-member <teamId> <email|uid>
//   set-billing <teamId> active|trialing|past_due|canceled|unpaid
//   set-seats <teamId> N [--force]
//   grant-admin-claim <email|uid>          sets the odinAdmin custom claim (the admin page, cloud/admin/)
//   revoke-admin-claim <email|uid>
//   devices <email|uid>                    the account's devices (devices/{uid}/items)
//   revoke-device <email|uid> <hash-prefix>   signs it out (a new sign-in on it brings it back)
//   block-device <email|uid> <hash-prefix>    revoked for good (until unblock-device)
//   unblock-device <email|uid> <hash-prefix>
//   kill-switch [show]                     config/app
//   kill-switch disable <version> | enable <version>
//   kill-switch min <version|none>         minVersionForPremium
//   kill-switch unknown on|off             refuse unparsable versions ("dev") too
//   kill-switch message "<text>"|none      what the editor shows
//   flags [--all]                          abuse signals (adminFlags), unresolved unless --all
//   resolve-flag <flagId>
import { initializeApp, applicationDefault } from "firebase-admin/app";
import { getAuth, UserRecord } from "firebase-admin/auth";
import { getFirestore, FieldValue, Transaction } from "firebase-admin/firestore";

const PLANS = ["free", "pro", "team"] as const;
const STATUSES = ["active", "trialing", "past_due", "canceled", "unpaid"] as const;
const ENTITLED = ["active", "trialing", "past_due"];
const TEAM_ID_RE = /^[A-Za-z0-9][A-Za-z0-9_-]{0,63}$/;

// ---- argument parsing -------------------------------------------------------
const argv = process.argv.slice(2);
const positional: string[] = [];
const opts: Record<string, string | boolean> = {};
for (let i = 0; i < argv.length; i++) {
  const a = argv[i];
  if (a.startsWith("--")) {
    const key = a.slice(2);
    const next = argv[i + 1];
    if (next !== undefined && !next.startsWith("--") && key !== "force") {
      opts[key] = next;
      i++;
    } else opts[key] = true;
  } else positional.push(a);
}

function die(msg: string): never {
  console.error(`error: ${msg}`);
  process.exit(1);
}
function usage(): never {
  const text = (globalThis as any).__usage ?? "";
  console.error(text || "see the header of scripts/admin.ts for usage");
  process.exit(2);
}
function str(name: string, required = true): string | undefined {
  const v = opts[name];
  if (v === undefined || v === true) {
    if (required) die(`--${name} <value> is required`);
    return undefined;
  }
  return String(v);
}
function int(v: string | undefined, what: string): number {
  const n = Number(v);
  if (!Number.isInteger(n) || n < 0) die(`${what} must be a non-negative integer`);
  return n;
}

const projectId = (opts.project as string) || process.env.GCLOUD_PROJECT || "odin-editor-app";
const usingEmulator = !!process.env.FIRESTORE_EMULATOR_HOST;
initializeApp(usingEmulator ? { projectId } : { projectId, credential: applicationDefault() });
const db = getFirestore();
const auth = getAuth();

// ---- helpers ----------------------------------------------------------------
interface Who {
  uid: string;
  email: string;
  record: UserRecord | null;
}

async function resolveUser(idOrEmail: string | undefined): Promise<Who> {
  if (!idOrEmail) usage();
  try {
    const record = idOrEmail.includes("@")
      ? await auth.getUserByEmail(idOrEmail.trim().toLowerCase())
      : await auth.getUser(idOrEmail);
    return { uid: record.uid, email: record.email ?? "", record };
  } catch (e: any) {
    if (e?.code !== "auth/user-not-found") throw e;
    if (idOrEmail.includes("@")) die(`no Firebase Auth user with email ${idOrEmail}`);
    console.warn(`warning: ${idOrEmail} is not a Firebase Auth user; using it as a raw uid`);
    const doc = await db.collection("users").doc(idOrEmail).get();
    return { uid: idOrEmail, email: (doc.data()?.email as string) ?? "", record: null };
  }
}

const userRef = (uid: string) => db.collection("users").doc(uid);
const teamRef = (teamId: string) => {
  if (!TEAM_ID_RE.test(teamId)) die(`invalid teamId ${JSON.stringify(teamId)}`);
  return db.collection("teams").doc(teamId);
};
const now = () => FieldValue.serverTimestamp();

const touched = new Set<string>();

/** Fills the users/{uid} fields the client expects (plan, blocked, teamId) when missing. */
async function ensureUserDefaults() {
  for (const uid of touched) {
    const snap = await userRef(uid).get();
    const d = snap.data() ?? {};
    const patch: Record<string, unknown> = {};
    if (d.plan === undefined) patch.plan = "free";
    if (d.blocked === undefined) patch.blocked = false;
    if (d.teamId === undefined) patch.teamId = null;
    if (Object.keys(patch).length) await userRef(uid).set(patch, { merge: true });
  }
}

async function setUserFields(who: Who, fields: Record<string, unknown>, tx?: Transaction) {
  touched.add(who.uid);
  const data: Record<string, unknown> = { ...fields, updatedAt: now() };
  if (who.email) data.email = who.email;
  if (tx) tx.set(userRef(who.uid), data, { merge: true });
  else await userRef(who.uid).set(data, { merge: true });
}

function print(obj: unknown) {
  console.log(JSON.stringify(obj, (_k, v) => (v && typeof v === "object" && "_seconds" in v ? new Date(v._seconds * 1000).toISOString() : v), 2));
}

// ---- commands ---------------------------------------------------------------
async function show(id?: string) {
  const who = await resolveUser(id);
  const user = (await userRef(who.uid).get()).data() ?? null;
  let team: any = null;
  let entitled = false;
  if (user?.teamId) {
    const t = (await db.collection("teams").doc(user.teamId).get()).data();
    if (t) {
      const member = t.members?.[who.uid] ?? null;
      entitled = !user.blocked && t.plan === "team" && ENTITLED.includes(t.billingStatus) && !!member;
      team = { id: user.teamId, name: t.name, plan: t.plan, seats: t.seats, seatsUsed: Object.keys(t.members ?? {}).length, billingStatus: t.billingStatus, role: member?.role ?? null };
    } else team = { id: user.teamId, missing: true };
  }
  print({
    project: projectId,
    uid: who.uid,
    email: who.email,
    auth: who.record ? { disabled: who.record.disabled, emailVerified: who.record.emailVerified, customClaims: who.record.customClaims ?? {}, providers: who.record.providerData.map((p) => p.providerId), lastSignIn: who.record.metadata.lastSignInTime } : null,
    user: user ?? "(no users doc: free, not blocked)",
    team,
    teamEntitled: entitled,
    effectivePlan: user?.blocked ? "blocked" : entitled ? "team" : user?.plan === "pro" ? "pro" : "free",
    devices: (await listDevicesOf(who.uid)).map((d) => deviceRow(d.id, d.data)),
    flags: (await db.collection("adminFlags").where("uid", "==", who.uid).get()).docs.map((d) => ({ id: d.id, ...d.data() })),
  });
}

async function block(id: string | undefined, blocked: boolean) {
  const who = await resolveUser(id);
  await setUserFields(who, { blocked });
  if (blocked && who.record) await auth.revokeRefreshTokens(who.uid);
  console.log(`${blocked ? "blocked" : "unblocked"} ${who.email || who.uid}${blocked ? " (refresh tokens revoked; issued licenses stay valid until exp)" : ""}`);
}

async function setPlan(id: string | undefined, plan: string | undefined) {
  if (!plan || !(PLANS as readonly string[]).includes(plan)) die(`plan must be one of ${PLANS.join("|")}`);
  const who = await resolveUser(id);
  await setUserFields(who, { plan });
  console.log(`plan of ${who.email || who.uid} = ${plan}${plan === "team" ? " (team features still require team membership + billing)" : ""}`);
}

async function createTeam(teamId: string | undefined) {
  if (!teamId) usage();
  const name = str("name")!;
  const seats = int(str("seats"), "--seats");
  if (seats < 1) die("--seats must be >= 1");
  const billingStatus = str("billing", false) ?? "active";
  if (!(STATUSES as readonly string[]).includes(billingStatus)) die(`--billing must be one of ${STATUSES.join("|")}`);
  const admin = await resolveUser(str("admin"));
  const ref = teamRef(teamId);
  await db.runTransaction(async (tx) => {
    const [t, u] = await Promise.all([tx.get(ref), tx.get(userRef(admin.uid))]);
    if (t.exists) die(`team ${teamId} already exists`);
    const current = u.data()?.teamId;
    if (current && current !== teamId) die(`${admin.email || admin.uid} already belongs to team ${current}; remove them first`);
    tx.create(ref, {
      name,
      plan: "team",
      seats,
      billingStatus,
      members: { [admin.uid]: { role: "admin", email: admin.email, addedAt: Date.now() } },
      createdAt: now(),
      updatedAt: now(),
    });
    await setUserFields(admin, { teamId }, tx);
  });
  console.log(`created team ${teamId} (${name}, ${seats} seats, ${billingStatus}) with admin ${admin.email || admin.uid}`);
}

async function addMember(teamId: string | undefined, id: string | undefined) {
  if (!teamId) usage();
  const role = (str("role", false) ?? "member") as string;
  if (role !== "admin" && role !== "member") die("--role must be admin|member");
  const who = await resolveUser(id);
  const ref = teamRef(teamId);
  await db.runTransaction(async (tx) => {
    const [t, u] = await Promise.all([tx.get(ref), tx.get(userRef(who.uid))]);
    if (!t.exists) die(`team ${teamId} does not exist`);
    const team = t.data()!;
    const members = team.members ?? {};
    const current = u.data()?.teamId;
    if (current && current !== teamId) die(`${who.email || who.uid} already belongs to team ${current}; remove them first`);
    const already = !!members[who.uid];
    if (!already && Object.keys(members).length >= (team.seats ?? 0)) {
      die(`team ${teamId} has no free seat (${Object.keys(members).length}/${team.seats}); use set-seats first`);
    }
    tx.update(ref, {
      [`members.${who.uid}`]: { role, email: who.email, addedAt: already ? (members[who.uid].addedAt ?? Date.now()) : Date.now() },
      updatedAt: now(),
    });
    await setUserFields(who, { teamId }, tx);
  });
  console.log(`${who.email || who.uid} is now ${role} of ${teamId}`);
}

async function removeMember(teamId: string | undefined, id: string | undefined) {
  if (!teamId) usage();
  const who = await resolveUser(id);
  const ref = teamRef(teamId);
  await db.runTransaction(async (tx) => {
    const [t, u] = await Promise.all([tx.get(ref), tx.get(userRef(who.uid))]);
    if (!t.exists) die(`team ${teamId} does not exist`);
    const members = t.data()!.members ?? {};
    if (!members[who.uid]) console.warn(`warning: ${who.email || who.uid} was not a member of ${teamId}`);
    const admins = Object.entries(members).filter(([uid, m]: [string, any]) => m?.role === "admin" && uid !== who.uid);
    if (members[who.uid]?.role === "admin" && admins.length === 0 && !opts.force) {
      die(`${who.email || who.uid} is the last admin of ${teamId}; pass --force to remove anyway`);
    }
    tx.update(ref, { [`members.${who.uid}`]: FieldValue.delete(), updatedAt: now() });
    if (u.data()?.teamId === teamId) await setUserFields(who, { teamId: null }, tx);
  });
  console.log(`removed ${who.email || who.uid} from ${teamId}`);
}

async function setBilling(teamId: string | undefined, status: string | undefined) {
  if (!teamId) usage();
  if (!status || !(STATUSES as readonly string[]).includes(status)) die(`status must be one of ${STATUSES.join("|")}`);
  const ref = teamRef(teamId);
  if (!(await ref.get()).exists) die(`team ${teamId} does not exist`);
  await ref.update({ billingStatus: status, updatedAt: now() });
  console.log(`billingStatus of ${teamId} = ${status}`);
}

async function setSeats(teamId: string | undefined, n: string | undefined) {
  if (!teamId) usage();
  const seats = int(n, "seats");
  const ref = teamRef(teamId);
  const t = await ref.get();
  if (!t.exists) die(`team ${teamId} does not exist`);
  const used = Object.keys(t.data()!.members ?? {}).length;
  if (seats < used && !opts.force) die(`${used} members already; pass --force to set seats below that`);
  await ref.update({ seats, updatedAt: now() });
  console.log(`seats of ${teamId} = ${seats} (${used} used)`);
}

// ---- devices ------------------------------------------------------------------
const devicesCol = (uid: string) => db.collection("devices").doc(uid).collection("items");
const DAY_MS = 86400 * 1000;

function deviceRow(hash: string, d: any) {
  const active = d.revoked !== true && typeof d.lastSeen === "number" && Date.now() - d.lastSeen < 30 * DAY_MS;
  return {
    hash: hash.slice(0, 12),
    name: d.name,
    os: `${d.os ?? "?"}/${d.arch ?? "?"}`,
    version: d.version,
    firstSeen: d.firstSeen ? new Date(d.firstSeen).toISOString() : null,
    lastSeen: d.lastSeen ? new Date(d.lastSeen).toISOString() : null,
    country: d.lastIpCountry || "",
    state: d.blockedByAdmin ? "blocked" : d.revoked ? "revoked" : active ? "active" : "inactive",
  };
}

async function listDevicesOf(uid: string) {
  const snap = await devicesCol(uid).get();
  return snap.docs
    .map((d) => ({ id: d.id, data: d.data() }))
    .sort((a, b) => (b.data.lastSeen ?? 0) - (a.data.lastSeen ?? 0));
}

async function devices(id?: string) {
  const who = await resolveUser(id);
  const list = await listDevicesOf(who.uid);
  if (list.length === 0) console.log(`${who.email || who.uid}: no devices`);
  else console.table(list.map((d) => deviceRow(d.id, d.data)));
}

async function findDevice(uid: string, prefix: string | undefined) {
  if (!prefix || !/^[a-f0-9]{4,64}$/.test(prefix)) die("give the device hash or its first 4+ hex characters (see: devices <email|uid>)");
  const matches = (await listDevicesOf(uid)).filter((d) => d.id.startsWith(prefix));
  if (matches.length === 0) die(`no device ${prefix}… on this account`);
  if (matches.length > 1) die(`${prefix}… matches ${matches.length} devices; give more characters`);
  return matches[0];
}

async function setDeviceState(id: string | undefined, prefix: string | undefined, what: "revoke" | "block" | "unblock") {
  const who = await resolveUser(id);
  const d = await findDevice(who.uid, prefix);
  const ref = devicesCol(who.uid).doc(d.id);
  if (what === "unblock") await ref.update({ revoked: false, blockedByAdmin: false });
  else await ref.update({ revoked: true, revokedAt: Date.now(), revokedBy: "admin-cli", blockedByAdmin: what === "block" });
  const verb = what === "revoke" ? "revoked" : what === "block" ? "blocked" : "unblocked";
  console.log(`${verb} device ${d.id.slice(0, 12)} (${d.data.name ?? "?"}) of ${who.email || who.uid}` +
    (what === "revoke" ? " (its license is not renewed; a new sign-in on it brings it back)" : what === "block" ? " (refused until unblock-device)" : ""));
}

// ---- kill switch ----------------------------------------------------------------
async function killSwitch(sub: string | undefined, value: string | undefined) {
  const ref = db.collection("config").doc("app");
  const current = (await ref.get()).data() ?? {};
  switch (sub ?? "show") {
    case "show":
      break;
    case "disable":
      if (!value) usage();
      await ref.set({ disabledVersions: FieldValue.arrayUnion(value), updatedAt: now() }, { merge: true });
      break;
    case "enable":
      if (!value) usage();
      await ref.set({ disabledVersions: FieldValue.arrayRemove(value), updatedAt: now() }, { merge: true });
      break;
    case "min":
      if (!value) usage();
      if (value !== "none" && !/^v?\d+\.\d+(\.\d+)?$/.test(value)) die("min wants X.Y.Z or none");
      await ref.set({ minVersionForPremium: value === "none" ? "" : value.replace(/^v/, ""), updatedAt: now() }, { merge: true });
      break;
    case "unknown":
      if (value !== "on" && value !== "off") die("unknown on|off");
      await ref.set({ blockUnknownVersions: value === "on", updatedAt: now() }, { merge: true });
      break;
    case "message":
      if (!value) usage();
      await ref.set({ message: value === "none" ? "" : value, updatedAt: now() }, { merge: true });
      break;
    default:
      usage();
  }
  const after = sub && sub !== "show" ? ((await ref.get()).data() ?? {}) : current;
  print({ "config/app": { disabledVersions: after.disabledVersions ?? [], minVersionForPremium: after.minVersionForPremium ?? "", blockUnknownVersions: after.blockUnknownVersions === true, message: after.message ?? "" } });
}

// ---- abuse flags ------------------------------------------------------------------
async function flags() {
  let q: FirebaseFirestore.Query = db.collection("adminFlags");
  if (!opts.all) q = q.where("resolved", "==", false);
  const snap = await q.get();
  if (snap.empty) {
    console.log(opts.all ? "no flags" : "no unresolved flags");
    return;
  }
  const rows = snap.docs.map((d) => {
    const f = d.data();
    return { id: d.id, uid: f.uid, kind: f.kind, detail: f.detail ?? "", at: f.at ? new Date(f.at).toISOString() : "", resolved: f.resolved === true };
  });
  console.table(rows.sort((a, b) => b.at.localeCompare(a.at)));
}

async function resolveFlag(id: string | undefined) {
  if (!id) usage();
  const ref = db.collection("adminFlags").doc(id);
  if (!(await ref.get()).exists) die(`no flag ${id}`);
  await ref.update({ resolved: true, resolvedAt: Date.now(), resolvedBy: "admin-cli" });
  console.log(`resolved ${id}`);
}

async function adminClaim(id: string | undefined, grant: boolean) {
  const who = await resolveUser(id);
  if (!who.record) die("custom claims need a Firebase Auth user");
  const claims = { ...(who.record.customClaims ?? {}) };
  if (grant) claims.odinAdmin = true;
  else delete claims.odinAdmin;
  await auth.setCustomUserClaims(who.uid, claims);
  console.log(`odinAdmin ${grant ? "granted to" : "revoked from"} ${who.email || who.uid} (effective on next ID token refresh)`);
}

(globalThis as any).__usage = `usage: npm run admin -- <command> [args] [--project <id>]
  show <email|uid>
  block <email|uid> | unblock <email|uid>
  set-plan <email|uid> free|pro|team
  create-team <teamId> --name "<name>" --seats N --admin <email|uid> [--billing <status>]
  add-member <teamId> <email|uid> [--role admin|member]
  remove-member <teamId> <email|uid> [--force]
  set-billing <teamId> active|trialing|past_due|canceled|unpaid
  set-seats <teamId> N [--force]
  grant-admin-claim <email|uid> | revoke-admin-claim <email|uid>
  devices <email|uid>
  revoke-device | block-device | unblock-device <email|uid> <hash-prefix>
  kill-switch [show] | disable <version> | enable <version> | min <version|none> | unknown on|off | message "<text>"|none
  flags [--all] | resolve-flag <flagId>`;

async function main() {
  const [cmd, a, b] = positional;
  console.error(`[odin-admin] project=${projectId}${usingEmulator ? " (emulator)" : ""}`);
  switch (cmd) {
    case "show": return show(a);
    case "block": return block(a, true);
    case "unblock": return block(a, false);
    case "set-plan": return setPlan(a, b);
    case "create-team": return createTeam(a);
    case "add-member": return addMember(a, b);
    case "remove-member": return removeMember(a, b);
    case "set-billing": return setBilling(a, b);
    case "set-seats": return setSeats(a, b);
    case "grant-admin-claim": return adminClaim(a, true);
    case "revoke-admin-claim": return adminClaim(a, false);
    case "devices": return devices(a);
    case "revoke-device": return setDeviceState(a, b, "revoke");
    case "block-device": return setDeviceState(a, b, "block");
    case "unblock-device": return setDeviceState(a, b, "unblock");
    case "kill-switch": return killSwitch(a, b);
    case "flags": return flags();
    case "resolve-flag": return resolveFlag(a);
    default: usage();
  }
}

main().then(ensureUserDefaults).then(
  () => process.exit(0),
  (e) => {
    console.error(`error: ${e?.message ?? e}`);
    process.exit(1);
  },
);
