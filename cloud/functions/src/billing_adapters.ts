// Provider-agnostic billing: signature check + adapters that turn a provider
// event into a normalized BillingUpdate. Pure (no Firebase imports) so tests can
// import it directly.
//
// TODO(lemonsqueezy): adapter for Lemon Squeezy webhooks (X-Signature header =
//   hex HMAC-SHA256(secret, rawBody), no timestamp; events subscription_created /
//   subscription_updated / subscription_cancelled; meta.custom_data.teamId/uid).
// TODO(paddle): adapter for Paddle Billing webhooks (Paddle-Signature header
//   "ts=<unix>;h1=<hex hmac_sha256(secret, ts + ':' + rawBody)>"; events
//   subscription.created / subscription.updated / subscription.canceled;
//   custom_data.teamId/uid, items[0].quantity).
import { createHmac, timingSafeEqual } from "node:crypto";

export type BillingStatus = "active" | "trialing" | "past_due" | "canceled" | "unpaid";
export type Plan = "free" | "pro" | "team";

export const SIGNATURE_TOLERANCE_SECONDS = 300;

export interface BillingUpdate {
  /** Idempotency key (provider event id, or a hash of the raw body). */
  eventId: string;
  provider: string;
  teamId?: string;
  uid?: string;
  plan?: Plan;
  seats?: number;
  status: BillingStatus;
  customerId?: string;
  subscriptionId?: string;
}

/** Parses "t=<unix>,v1=<hex>[,v1=<hex>...]" (Stripe-style). */
export function parseSignatureHeader(header: string): { t: number; v1: string[] } | null {
  let t = NaN;
  const v1: string[] = [];
  for (const part of header.split(",")) {
    const eq = part.indexOf("=");
    if (eq < 0) continue;
    const k = part.slice(0, eq).trim();
    const v = part.slice(eq + 1).trim();
    if (k === "t") t = /^\d+$/.test(v) ? Number(v) : NaN;
    else if (k === "v1" && /^[0-9a-fA-F]+$/.test(v)) v1.push(v.toLowerCase());
  }
  if (!Number.isFinite(t) || v1.length === 0) return null;
  return { t, v1 };
}

export function computeSignature(secret: string, t: number, rawBody: Buffer | string): string {
  return createHmac("sha256", secret)
    .update(`${t}.`)
    .update(typeof rawBody === "string" ? Buffer.from(rawBody, "utf8") : rawBody)
    .digest("hex");
}

/** Returns null when valid, else a short reason. Constant-time compare. */
export function verifySignature(
  header: string | undefined,
  secret: string,
  rawBody: Buffer,
  nowSeconds: number = Math.floor(Date.now() / 1000),
  tolerance: number = SIGNATURE_TOLERANCE_SECONDS,
): string | null {
  if (!header) return "missing signature";
  if (!secret) return "webhook secret not configured";
  const parsed = parseSignatureHeader(header);
  if (!parsed) return "malformed signature";
  if (Math.abs(nowSeconds - parsed.t) > tolerance) return "timestamp outside tolerance";
  const expected = Buffer.from(computeSignature(secret, parsed.t, rawBody), "hex");
  const ok = parsed.v1.some((sig) => {
    const got = Buffer.from(sig, "hex");
    return got.length === expected.length && timingSafeEqual(got, expected);
  });
  return ok ? null : "signature mismatch";
}

const PLANS: readonly Plan[] = ["free", "pro", "team"];
const STATUSES: readonly BillingStatus[] = ["active", "trialing", "past_due", "canceled", "unpaid"];

function asPlan(v: unknown): Plan | undefined {
  return typeof v === "string" && (PLANS as readonly string[]).includes(v) ? (v as Plan) : undefined;
}

function asSeats(v: unknown): number | undefined {
  return typeof v === "number" && Number.isInteger(v) && v >= 0 ? v : undefined;
}

function asId(v: unknown): string | undefined {
  return typeof v === "string" && /^[A-Za-z0-9_.@:-]{1,128}$/.test(v) ? v : undefined;
}

export class IgnoredEvent extends Error {}
export class BadEvent extends Error {}

/**
 * generic: { id?, type: "subscription.updated"|"subscription.canceled", teamId?, uid?,
 *            plan, seats, status, customerId?, subscriptionId? }
 */
export function adaptGeneric(body: Record<string, unknown>, fallbackId: string): BillingUpdate {
  const type = body.type;
  if (type !== "subscription.updated" && type !== "subscription.canceled") {
    throw new IgnoredEvent(`unhandled event type ${String(type)}`);
  }
  const teamId = asId(body.teamId);
  const uid = asId(body.uid);
  if (!teamId && !uid) throw new BadEvent("teamId or uid required");
  let status: BillingStatus;
  if (type === "subscription.canceled") status = "canceled";
  else if (typeof body.status === "string" && (STATUSES as readonly string[]).includes(body.status)) {
    status = body.status as BillingStatus;
  } else throw new BadEvent("invalid status");
  return {
    eventId: asId(body.id) ?? fallbackId,
    provider: "generic",
    teamId,
    uid,
    plan: asPlan(body.plan),
    seats: asSeats(body.seats),
    status,
    customerId: asId(body.customerId),
    subscriptionId: asId(body.subscriptionId),
  };
}

/** Stripe subscription.status -> our BillingStatus. */
export function mapStripeStatus(s: unknown): BillingStatus {
  switch (s) {
    case "active":
      return "active";
    case "trialing":
      return "trialing";
    case "past_due":
      return "past_due";
    case "unpaid":
      return "unpaid";
    case "incomplete":
      return "unpaid";
    default:
      // canceled, incomplete_expired, paused, unknown
      return "canceled";
  }
}

/** Stripe customer.subscription.created/updated/deleted. */
export function adaptStripe(body: Record<string, unknown>, fallbackId: string): BillingUpdate {
  const type = body.type;
  if (
    type !== "customer.subscription.created" &&
    type !== "customer.subscription.updated" &&
    type !== "customer.subscription.deleted"
  ) {
    throw new IgnoredEvent(`unhandled event type ${String(type)}`);
  }
  const sub = ((body.data as Record<string, unknown> | undefined)?.object ?? {}) as Record<string, unknown>;
  const meta = (sub.metadata ?? {}) as Record<string, unknown>;
  const teamId = asId(meta.teamId);
  const uid = asId(meta.uid);
  if (!teamId && !uid) throw new BadEvent("metadata.teamId or metadata.uid required");
  const items = ((sub.items as Record<string, unknown> | undefined)?.data ?? []) as Record<string, unknown>[];
  const status = type === "customer.subscription.deleted" ? "canceled" : mapStripeStatus(sub.status);
  return {
    eventId: asId(body.id) ?? fallbackId,
    provider: "stripe",
    teamId,
    uid,
    plan: asPlan(meta.plan),
    seats: asSeats(items[0]?.quantity),
    status,
    customerId: asId(sub.customer),
    subscriptionId: asId(sub.id),
  };
}

export function adapterFor(provider: string) {
  switch (provider) {
    case "stripe":
      return adaptStripe;
    case "generic":
      return adaptGeneric;
    default:
      return null;
  }
}

/** Header names accepted for a provider (lower-case, as Express exposes them). */
export function signatureHeaders(provider: string): string[] {
  return provider === "stripe" ? ["odin-signature", "stripe-signature"] : ["odin-signature"];
}
