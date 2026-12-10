// Shared helpers: Admin SDK, auth guard, rate limiting and the entitlement rule.
import { initializeApp, getApps } from "firebase-admin/app";
import { getFirestore, Firestore, FieldValue } from "firebase-admin/firestore";
import { HttpsError, CallableRequest } from "firebase-functions/v2/https";

if (getApps().length === 0) initializeApp();

export const db: Firestore = getFirestore();
export { FieldValue };

export const REGION = "us-central1";

/** Options shared by every client-facing callable. */
export const CALLABLE_OPTS = {
  region: REGION,
  cors: true,
  enforceAppCheck: false,
  maxInstances: 10,
  minInstances: 0,
} as const;

export type Plan = "free" | "pro" | "team";
export type Role = "admin" | "member";
export type BillingStatus = "active" | "trialing" | "past_due" | "canceled" | "unpaid";

export const PLANS: readonly Plan[] = ["free", "pro", "team"];
export const BILLING_STATUSES: readonly BillingStatus[] = [
  "active",
  "trialing",
  "past_due",
  "canceled",
  "unpaid",
];
/** Billing states that still grant the team workspace (past_due = grace period). */
export const ENTITLED_BILLING: readonly BillingStatus[] = ["active", "trialing", "past_due"];

/** Feature flags granted per effective plan. "team" is only granted when team-entitled. */
export const FEATURES_BY_PLAN: Record<Plan, string[]> = {
  free: [],
  pro: [],
  team: ["team_workspace"],
};

export interface UserDoc {
  email?: string;
  plan?: Plan;
  blocked?: boolean;
  teamId?: string | null;
}

export interface TeamMember {
  role: Role;
  email?: string;
  addedAt?: unknown;
}

export interface TeamDoc {
  name?: string;
  plan?: string;
  seats?: number;
  billingStatus?: BillingStatus;
  members?: Record<string, TeamMember>;
  billing?: { provider?: string; customerId?: string; subscriptionId?: string };
}

/** Returns the caller's uid or throws "unauthenticated". */
export function requireUid(req: CallableRequest<unknown>): string {
  const uid = req.auth?.uid;
  if (!uid) throw new HttpsError("unauthenticated", "sign in required");
  return uid;
}

/** Hourly limits per function; ODIN_RATE_LIMIT_SCALE (float) scales all of them. */
export const RATE_LIMITS: Record<string, number> = {
  issueLicense: 30,
  teamInfo: 120,
  teamPull: 120,
  teamPush: 30,
  listDevices: 120,
  revokeDevice: 30,
};
const WINDOW_MS = 60 * 60 * 1000;

export function limitFor(fn: string): number {
  const scale = Number(process.env.ODIN_RATE_LIMIT_SCALE || "1");
  const base = RATE_LIMITS[fn] ?? 60;
  return Math.max(1, Math.floor(base * (Number.isFinite(scale) && scale > 0 ? scale : 1)));
}

/** Fixed one-hour window counter in rateLimits/{uid}__{fn}; throws "resource-exhausted". */
export async function enforceRateLimit(uid: string, fn: string): Promise<void> {
  const limit = limitFor(fn);
  const ref = db.collection("rateLimits").doc(`${uid}__${fn}`);
  const allowed = await db.runTransaction(async (tx) => {
    const snap = await tx.get(ref);
    const now = Date.now();
    const data = snap.data() as { windowStart?: number; count?: number } | undefined;
    if (!data || typeof data.windowStart !== "number" || now - data.windowStart >= WINDOW_MS) {
      tx.set(ref, { windowStart: now, count: 1 });
      return true;
    }
    const count = data.count ?? 0;
    if (count >= limit) return false;
    tx.update(ref, { count: count + 1 });
    return true;
  });
  if (!allowed) {
    throw new HttpsError("resource-exhausted", "rate limit exceeded, try again later", {
      reason: "rate_limited",
      limit,
      windowSeconds: WINDOW_MS / 1000,
    });
  }
}

export interface Entitlement {
  uid: string;
  user: UserDoc;
  blocked: boolean;
  /** users/{uid}.teamId (may point to a team the user is no longer part of). */
  teamId: string | null;
  team: TeamDoc | null;
  /** Membership in team.members, or null when not a member. */
  member: TeamMember | null;
  /** The single rule for the team workspace. */
  teamEntitled: boolean;
  effectivePlan: Plan;
  features: string[];
}

/** Loads users/{uid} (+ its team) and applies the entitlement rule. */
export async function loadEntitlement(uid: string): Promise<Entitlement> {
  const userSnap = await db.collection("users").doc(uid).get();
  const user = (userSnap.data() as UserDoc | undefined) ?? {};
  const blocked = user.blocked === true;
  const teamId = typeof user.teamId === "string" && user.teamId.length > 0 ? user.teamId : null;

  let team: TeamDoc | null = null;
  if (teamId) {
    const teamSnap = await db.collection("teams").doc(teamId).get();
    team = teamSnap.exists ? ((teamSnap.data() as TeamDoc) ?? {}) : null;
  }
  const member = team?.members?.[uid] ?? null;
  const teamEntitled =
    !blocked &&
    teamId !== null &&
    team !== null &&
    team.plan === "team" &&
    ENTITLED_BILLING.includes(team.billingStatus as BillingStatus) &&
    member !== null;

  let effectivePlan: Plan = "free";
  if (teamEntitled) effectivePlan = "team";
  else if (!blocked && user.plan === "pro") effectivePlan = "pro";

  const features = blocked ? [] : [...FEATURES_BY_PLAN[effectivePlan]];
  return { uid, user, blocked, teamId, team, member, teamEntitled, effectivePlan, features };
}

export function blockedError(): HttpsError {
  return new HttpsError("permission-denied", "account blocked", { reason: "blocked" });
}

/** Throws unless the caller is team-entitled. */
export function requireTeamEntitled(ent: Entitlement): asserts ent is Entitlement & {
  teamId: string;
  team: TeamDoc;
  member: TeamMember;
} {
  if (ent.blocked) throw blockedError();
  if (!ent.teamEntitled) {
    throw new HttpsError("permission-denied", "team workspace not available for this account", {
      reason: "not_entitled",
    });
  }
}
