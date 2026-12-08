import assert from "node:assert/strict";
import { createTeam, db, devSecret, postWebhook, signBilling, signUp, uniq } from "./helpers.ts";
import {
  adaptStripe,
  adaptGeneric,
  verifySignature,
  computeSignature,
  IgnoredEvent,
  BadEvent,
} from "../functions/src/billing_adapters.ts";

describe("billingWebhook (generic provider, emulator)", () => {
  const secret = devSecret("BILLING_WEBHOOK_SECRET");

  it("applies a correctly signed subscription update to a team", async () => {
    const admin = await signUp();
    const teamId = uniq("bill");
    await createTeam(teamId, { admins: [admin], billingStatus: "trialing", seats: 2 });
    const body = JSON.stringify({
      id: uniq("evt"),
      type: "subscription.updated",
      teamId,
      plan: "team",
      seats: 10,
      status: "past_due",
      customerId: "cus_123",
      subscriptionId: "sub_456",
    });
    const r = await postWebhook(body, { "Odin-Signature": signBilling(body, secret) });
    assert.equal(r.status, 200, JSON.stringify(r.body));
    assert.equal(r.body.duplicate, false);
    const t = (await db.collection("teams").doc(teamId).get()).data()!;
    assert.equal(t.billingStatus, "past_due");
    assert.equal(t.seats, 10);
    assert.equal(t.plan, "team");
    assert.deepEqual(t.billing, { provider: "generic", customerId: "cus_123", subscriptionId: "sub_456" });
    assert.ok(t.members[admin.uid], "members untouched");

    // Same event again: idempotent, no second effect.
    await db.collection("teams").doc(teamId).update({ seats: 3 });
    const again = await postWebhook(body, { "Odin-Signature": signBilling(body, secret) });
    assert.equal(again.status, 200);
    assert.equal(again.body.duplicate, true);
    assert.equal((await db.collection("teams").doc(teamId).get()).data()!.seats, 3);

    const cancel = JSON.stringify({ id: uniq("evt"), type: "subscription.canceled", teamId, plan: "team", seats: 10 });
    const rc = await postWebhook(cancel, { "Odin-Signature": signBilling(cancel, secret) });
    assert.equal(rc.status, 200);
    assert.equal((await db.collection("teams").doc(teamId).get()).data()!.billingStatus, "canceled");
  });

  it("updates users.plan for a uid subscription", async () => {
    const u = await signUp();
    const up = JSON.stringify({ id: uniq("evt"), type: "subscription.updated", uid: u.uid, plan: "pro", seats: 1, status: "active" });
    assert.equal((await postWebhook(up, { "Odin-Signature": signBilling(up, secret) })).status, 200);
    assert.equal((await db.collection("users").doc(u.uid).get()).data()!.plan, "pro");
    const cancel = JSON.stringify({ id: uniq("evt"), type: "subscription.canceled", uid: u.uid, plan: "pro" });
    assert.equal((await postWebhook(cancel, { "Odin-Signature": signBilling(cancel, secret) })).status, 200);
    assert.equal((await db.collection("users").doc(u.uid).get()).data()!.plan, "free");
  });

  it("rejects a bad signature with 400 and changes nothing", async () => {
    const teamId = uniq("bill-bad");
    const body = JSON.stringify({ id: uniq("evt"), type: "subscription.updated", teamId, plan: "team", seats: 9, status: "active" });
    const wrong = await postWebhook(body, { "Odin-Signature": signBilling(body, "not-the-secret") });
    assert.equal(wrong.status, 400);
    const missing = await postWebhook(body, {});
    assert.equal(missing.status, 400);
    const tamperedBody = body.replace('"seats":9', '"seats":99');
    const tampered = await postWebhook(tamperedBody, { "Odin-Signature": signBilling(body, secret) });
    assert.equal(tampered.status, 400);
    // Stripe-Signature is only honored when BILLING_PROVIDER=stripe.
    const stripeHeader = await postWebhook(body, { "Stripe-Signature": signBilling(body, secret) });
    assert.equal(stripeHeader.status, 400);
    assert.equal((await db.collection("teams").doc(teamId).get()).exists, false);
  });

  it("rejects replays outside the 300 s tolerance", async () => {
    const teamId = uniq("bill-old");
    const body = JSON.stringify({ id: uniq("evt"), type: "subscription.updated", teamId, plan: "team", seats: 1, status: "active" });
    const old = Math.floor(Date.now() / 1000) - 301;
    const r = await postWebhook(body, { "Odin-Signature": signBilling(body, secret, old) });
    assert.equal(r.status, 400);
    const future = Math.floor(Date.now() / 1000) + 301;
    assert.equal((await postWebhook(body, { "Odin-Signature": signBilling(body, secret, future) })).status, 400);
    assert.equal((await db.collection("teams").doc(teamId).get()).exists, false);
  });

  it("only accepts POST", async () => {
    const r = await postWebhook("", {}, "GET");
    assert.equal(r.status, 405);
  });

  it("acknowledges unknown event types without effect", async () => {
    const body = JSON.stringify({ id: uniq("evt"), type: "invoice.paid" });
    const r = await postWebhook(body, { "Odin-Signature": signBilling(body, secret) });
    assert.equal(r.status, 200);
    assert.equal(r.body.ignored, true);
  });
});

describe("billing adapters (unit)", () => {
  it("verifies Stripe-style signatures with multiple v1 values", () => {
    const raw = Buffer.from('{"a":1}');
    const t = 1_700_000_000;
    const good = computeSignature("s3cret", t, raw);
    assert.equal(verifySignature(`t=${t},v1=deadbeef,v1=${good}`, "s3cret", raw, t + 10), null);
    assert.equal(verifySignature(`t=${t},v1=${good}`, "s3cret", raw, t + 301), "timestamp outside tolerance");
    assert.equal(verifySignature(`t=${t},v1=${good}`, "other", raw, t), "signature mismatch");
    assert.equal(verifySignature(`v1=${good}`, "s3cret", raw, t), "malformed signature");
  });

  it("maps Stripe subscription events", () => {
    const evt = (type: string, status: string, metadata: Record<string, string>) => ({
      id: "evt_1",
      type,
      data: {
        object: {
          id: "sub_1",
          customer: "cus_1",
          status,
          metadata,
          items: { data: [{ quantity: 7 }] },
        },
      },
    });
    assert.deepEqual(adaptStripe(evt("customer.subscription.updated", "trialing", { teamId: "t1", plan: "team" }), "fb"), {
      eventId: "evt_1",
      provider: "stripe",
      teamId: "t1",
      uid: undefined,
      plan: "team",
      seats: 7,
      status: "trialing",
      customerId: "cus_1",
      subscriptionId: "sub_1",
    });
    assert.equal(adaptStripe(evt("customer.subscription.created", "incomplete_expired", { uid: "u1" }), "fb").status, "canceled");
    assert.equal(adaptStripe(evt("customer.subscription.deleted", "active", { uid: "u1", plan: "pro" }), "fb").status, "canceled");
    assert.throws(() => adaptStripe({ type: "invoice.paid" }, "fb"), IgnoredEvent);
    assert.throws(() => adaptStripe(evt("customer.subscription.updated", "active", {}), "fb"), BadEvent);
  });

  it("validates generic events", () => {
    assert.throws(() => adaptGeneric({ type: "subscription.updated", teamId: "t", status: "weird" }, "fb"), BadEvent);
    assert.throws(() => adaptGeneric({ type: "subscription.updated", status: "active" }, "fb"), BadEvent);
    assert.equal(adaptGeneric({ type: "subscription.updated", teamId: "t", status: "active" }, "fb").eventId, "fb");
  });
});
