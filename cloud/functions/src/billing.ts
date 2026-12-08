// billingWebhook: provider-agnostic subscription webhook (POST only).
import { createHash } from "node:crypto";
import { onRequest } from "firebase-functions/v2/https";
import { defineSecret, defineString } from "firebase-functions/params";
import { logger } from "firebase-functions/v2";
import { db, FieldValue, REGION, ENTITLED_BILLING } from "./common";
import {
  adapterFor,
  signatureHeaders,
  verifySignature,
  BadEvent,
  IgnoredEvent,
  BillingUpdate,
} from "./billing_adapters";

export const BILLING_WEBHOOK_SECRET = defineSecret("BILLING_WEBHOOK_SECRET");
export const BILLING_PROVIDER = defineString("BILLING_PROVIDER", {
  default: "generic",
  description: "Billing webhook adapter: generic | stripe",
});

async function applyUpdate(u: BillingUpdate): Promise<"applied" | "duplicate"> {
  const eventRef = db.collection("billingEvents").doc(u.eventId);
  return db.runTransaction(async (tx) => {
    const ev = await tx.get(eventRef);
    if (ev.exists) return "duplicate";
    const teamRef = u.teamId ? db.collection("teams").doc(u.teamId) : null;
    const userRef = u.uid ? db.collection("users").doc(u.uid) : null;
    const teamSnap = teamRef ? await tx.get(teamRef) : null;

    if (teamRef && teamSnap) {
      const billing: Record<string, string> = { provider: u.provider };
      if (u.customerId) billing.customerId = u.customerId;
      if (u.subscriptionId) billing.subscriptionId = u.subscriptionId;
      const patch: Record<string, unknown> = {
        billingStatus: u.status,
        billing,
        updatedAt: FieldValue.serverTimestamp(),
      };
      patch.plan = u.plan ?? "team";
      if (u.seats !== undefined) patch.seats = u.seats;
      if (!teamSnap.exists) {
        patch.name = u.teamId;
        patch.members = {};
        patch.seats = u.seats ?? 0;
        patch.createdAt = FieldValue.serverTimestamp();
      }
      tx.set(teamRef, patch, { merge: true });
    }
    if (userRef) {
      const plan = ENTITLED_BILLING.includes(u.status) ? (u.plan ?? "pro") : "free";
      tx.set(userRef, { plan, updatedAt: FieldValue.serverTimestamp() }, { merge: true });
    }
    tx.create(eventRef, {
      provider: u.provider,
      teamId: u.teamId ?? null,
      uid: u.uid ?? null,
      status: u.status,
      processedAt: FieldValue.serverTimestamp(),
    });
    return "applied";
  });
}

export const billingWebhook = onRequest(
  {
    region: REGION,
    maxInstances: 10,
    minInstances: 0,
    secrets: [BILLING_WEBHOOK_SECRET],
    invoker: "public",
  },
  async (req, res) => {
    if (req.method !== "POST") {
      res.set("Allow", "POST").status(405).json({ error: "method not allowed" });
      return;
    }
    const provider = BILLING_PROVIDER.value() || "generic";
    const adapt = adapterFor(provider);
    if (!adapt) {
      logger.error("unknown BILLING_PROVIDER", { provider });
      res.status(500).json({ error: "billing provider not configured" });
      return;
    }
    const rawBody: Buffer = req.rawBody ?? Buffer.from("");
    let header: string | undefined;
    for (const h of signatureHeaders(provider)) {
      const v = req.get(h);
      if (v) {
        header = v;
        break;
      }
    }
    const bad = verifySignature(header, BILLING_WEBHOOK_SECRET.value() || "", rawBody);
    if (bad) {
      logger.warn("billing webhook rejected", { reason: bad });
      res.status(400).json({ error: "invalid signature" });
      return;
    }
    let body: Record<string, unknown>;
    try {
      body = JSON.parse(rawBody.toString("utf8"));
      if (!body || typeof body !== "object" || Array.isArray(body)) throw new Error("not an object");
    } catch {
      res.status(400).json({ error: "invalid JSON" });
      return;
    }
    const fallbackId = "body_" + createHash("sha256").update(rawBody).digest("hex");
    let update: BillingUpdate;
    try {
      update = adapt(body, fallbackId);
    } catch (e) {
      if (e instanceof IgnoredEvent) {
        res.status(200).json({ ok: true, ignored: true });
        return;
      }
      if (e instanceof BadEvent) {
        res.status(400).json({ error: e.message });
        return;
      }
      throw e;
    }
    const result = await applyUpdate(update);
    logger.info("billing event", { eventId: update.eventId, result, teamId: update.teamId, uid: update.uid });
    res.status(200).json({ ok: true, duplicate: result === "duplicate" });
  },
);
