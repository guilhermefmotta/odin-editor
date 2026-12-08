import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { call, createTeam, db, setUser, signUp, uniq, TestUser } from "./helpers.ts";

function sha(content: string, files: Record<string, string> = {}): string {
  const h = createHash("sha256").update(content, "utf8");
  for (const p of Object.keys(files).sort()) {
    h.update(Buffer.from([0])).update(p, "utf8").update(Buffer.from([0])).update(files[p], "utf8");
  }
  return h.digest("hex");
}

describe("team workspace", () => {
  let admin: TestUser;
  let member: TestUser;
  let teamId: string;

  before(async () => {
    admin = await signUp();
    member = await signUp();
    teamId = uniq("team");
    await createTeam(teamId, { admins: [admin], members: [member], seats: 3 });
  });

  describe("teamInfo", () => {
    it("returns {team:null} for a user without a team", async () => {
      const u = await signUp();
      const r = await call("teamInfo", {}, u.idToken);
      assert.equal(r.status, 200);
      assert.deepEqual(r.result, { team: null });
    });

    it("requires authentication", async () => {
      const r = await call("teamInfo", {});
      assert.equal(r.error?.status, "UNAUTHENTICATED");
    });

    it("shows the member list to admins only", async () => {
      const ra = await call("teamInfo", {}, admin.idToken);
      assert.equal(ra.status, 200, JSON.stringify(ra.error));
      assert.deepEqual(ra.result.team, {
        id: teamId,
        name: `Team ${teamId}`,
        plan: "team",
        seats: 3,
        seatsUsed: 2,
        billingStatus: "active",
        role: "admin",
        entitled: true,
      });
      assert.equal(ra.result.members.length, 2);
      const byUid = Object.fromEntries(ra.result.members.map((m: any) => [m.uid, m]));
      assert.deepEqual(byUid[admin.uid], { uid: admin.uid, email: admin.email, role: "admin" });
      assert.deepEqual(byUid[member.uid], { uid: member.uid, email: member.email, role: "member" });
      assert.ok(Array.isArray(ra.result.assets));

      const rm = await call("teamInfo", {}, member.idToken);
      assert.equal(rm.result.team.role, "member");
      assert.equal(rm.result.team.entitled, true);
      assert.deepEqual(rm.result.members, []);
    });

    it("refuses a blocked user", async () => {
      const u = await signUp();
      const t = uniq("blocked-team");
      await createTeam(t, { admins: [u] });
      await setUser(u.uid, { blocked: true });
      const r = await call("teamInfo", {}, u.idToken);
      assert.equal(r.error?.status, "PERMISSION_DENIED");
      assert.deepEqual(r.error?.details, { reason: "blocked" });
    });

    it("hides assets when the team is not entitled", async () => {
      const u = await signUp();
      const t = uniq("lapsed-team");
      await createTeam(t, { admins: [u], billingStatus: "unpaid" });
      await db.collection("teams").doc(t).collection("assets").doc("skill__x").set({
        kind: "skill", name: "x", version: 1, content: "c", files: {}, sha256: sha("c"), deleted: false,
        updatedAt: Date.now(), updatedBy: u.uid,
      });
      const r = await call("teamInfo", {}, u.idToken);
      assert.equal(r.result.team.entitled, false);
      assert.equal(r.result.team.billingStatus, "unpaid");
      assert.deepEqual(r.result.assets, []);
    });
  });

  describe("teamPush / teamPull", () => {
    it("pushes, versions, keeps history, skips unchanged", async () => {
      const files = { "scripts/run.sh": "echo hi\n", "README.md": "# r\n" };
      const r1 = await call(
        "teamPush",
        {
          assets: [
            { kind: "skill", name: "deploy", content: "skill body", files },
            { kind: "teammate", name: "reviewer.v2", content: "you review" },
          ],
        },
        admin.idToken,
      );
      assert.equal(r1.status, 200, JSON.stringify(r1.error));
      assert.deepEqual(r1.result, {
        pushed: [
          { kind: "skill", name: "deploy", version: 1 },
          { kind: "teammate", name: "reviewer.v2", version: 1 },
        ],
        skipped: [],
      });

      const r2 = await call(
        "teamPush",
        {
          assets: [
            { kind: "skill", name: "deploy", content: "skill body", files, baseVersion: 1 },
            { kind: "teammate", name: "reviewer.v2", content: "you review carefully", baseVersion: 1 },
          ],
        },
        admin.idToken,
      );
      assert.deepEqual(r2.result, {
        pushed: [{ kind: "teammate", name: "reviewer.v2", version: 2 }],
        skipped: [{ kind: "skill", name: "deploy", version: 1 }],
      });

      const ref = db.collection("teams").doc(teamId).collection("assets").doc("teammate__reviewer.v2");
      const cur = (await ref.get()).data()!;
      assert.equal(cur.version, 2);
      assert.equal(cur.content, "you review carefully");
      assert.equal(cur.sha256, sha("you review carefully"));
      assert.equal(cur.updatedBy, admin.uid);
      assert.equal(typeof cur.updatedAt, "number");
      const history = await ref.collection("versions").get();
      assert.deepEqual(history.docs.map((d) => d.id).sort(), ["1", "2"]);
      assert.equal((await ref.collection("versions").doc("1").get()).data()!.content, "you review");

      const skill = (await db.collection("teams").doc(teamId).collection("assets").doc("skill__deploy").get()).data()!;
      assert.equal(skill.sha256, sha("skill body", files));
      assert.deepEqual(skill.files, files);
    });

    it("rejects a stale baseVersion and writes nothing", async () => {
      const before = await call("teamPull", {}, admin.idToken);
      const r = await call(
        "teamPush",
        {
          assets: [
            { kind: "routine", name: "nightly", content: "new", baseVersion: 0 },
            { kind: "teammate", name: "reviewer.v2", content: "stale edit", baseVersion: 1 },
          ],
        },
        admin.idToken,
      );
      assert.equal(r.error?.status, "FAILED_PRECONDITION");
      assert.deepEqual(r.error?.details, { conflicts: [{ kind: "teammate", name: "reviewer.v2", version: 2 }] });
      const after = await call("teamPull", {}, admin.idToken);
      assert.deepEqual(after.result, before.result, "nothing written");
      assert.ok(!after.result.assets.some((a: any) => a.name === "nightly"));
    });

    it("refuses members with reason not_admin", async () => {
      const r = await call("teamPush", { assets: [{ kind: "skill", name: "m", content: "x" }] }, member.idToken);
      assert.equal(r.error?.status, "PERMISSION_DENIED");
      assert.deepEqual(r.error?.details, { reason: "not_admin" });
    });

    it("validates names, kinds, sizes, files and counts", async () => {
      const bad: unknown[] = [
        { assets: [] },
        { assets: "nope" },
        { assets: new Array(51).fill(0).map((_, i) => ({ kind: "skill", name: `n${i}`, content: "x" })) },
        { assets: [{ kind: "plugin", name: "ok", content: "x" }] },
        { assets: [{ kind: "skill", name: "-starts-with-dash", content: "x" }] },
        { assets: [{ kind: "skill", name: "has space", content: "x" }] },
        { assets: [{ kind: "skill", name: "a".repeat(65), content: "x" }] },
        { assets: [{ kind: "skill", name: "nocontent" }] },
        { assets: [{ kind: "skill", name: "big", content: "x".repeat(512 * 1024 + 1) }] },
        { assets: [{ kind: "skill", name: "bigf", content: "x".repeat(512 * 1024 - 10), files: { "a.txt": "y".repeat(10) } }] },
        { assets: [{ kind: "skill", name: "dots", content: "x", files: { "../etc/passwd": "x" } }] },
        { assets: [{ kind: "skill", name: "abs", content: "x", files: { "/etc/passwd": "x" } }] },
        { assets: [{ kind: "skill", name: "bs", content: "x", files: { "a\\b": "x" } }] },
        { assets: [{ kind: "skill", name: "many", content: "x", files: Object.fromEntries(new Array(65).fill(0).map((_, i) => [`f${i}`, "x"])) }] },
        { assets: [{ kind: "skill", name: "dup", content: "x" }, { kind: "skill", name: "dup", content: "y" }] },
      ];
      for (const data of bad) {
        const r = await call("teamPush", data, admin.idToken);
        assert.equal(r.error?.status, "INVALID_ARGUMENT", JSON.stringify(data).slice(0, 120));
      }
      const ok = await call(
        "teamPush",
        { assets: [{ kind: "approval_rules", name: "A.b_c-9", content: "x".repeat(512 * 1024) }] },
        admin.idToken,
      );
      assert.equal(ok.status, 200, JSON.stringify(ok.error));
    });

    it("pulls everything, or only what changed since a timestamp, including tombstones", async () => {
      const all = await call("teamPull", {}, member.idToken);
      assert.equal(all.status, 200, JSON.stringify(all.error));
      assert.equal(all.result.teamId, teamId);
      const deploy = all.result.assets.find((a: any) => a.kind === "skill" && a.name === "deploy");
      assert.deepEqual(Object.keys(deploy).sort(), [
        "content", "deleted", "files", "kind", "name", "sha256", "updatedAt", "version",
      ]);
      assert.equal(deploy.content, "skill body");
      assert.equal(deploy.deleted, false);
      const reviewer = all.result.assets.find((a: any) => a.name === "reviewer.v2");
      assert.deepEqual(reviewer.files, {});

      const since = Math.max(...all.result.assets.map((a: any) => a.updatedAt));
      await new Promise((r) => setTimeout(r, 5));
      const del = await call(
        "teamPush",
        { assets: [{ kind: "skill", name: "deploy", deleted: true, baseVersion: 1 }] },
        admin.idToken,
      );
      assert.deepEqual(del.result.pushed, [{ kind: "skill", name: "deploy", version: 2 }]);
      const delAgain = await call("teamPush", { assets: [{ kind: "skill", name: "deploy", deleted: true }] }, admin.idToken);
      assert.deepEqual(delAgain.result.skipped, [{ kind: "skill", name: "deploy", version: 2 }]);

      const delta = await call("teamPull", { since }, member.idToken);
      assert.equal(delta.result.assets.length, 1);
      assert.deepEqual(
        { ...delta.result.assets[0], updatedAt: 0 },
        { kind: "skill", name: "deploy", version: 2, content: "", files: {}, sha256: sha(""), deleted: true, updatedAt: 0 },
      );

      const info = await call("teamInfo", {}, member.idToken);
      const listed = info.result.assets.find((a: any) => a.name === "deploy");
      assert.deepEqual(Object.keys(listed).sort(), ["deleted", "kind", "name", "sha256", "updatedAt", "updatedBy", "version"]);
      assert.equal(listed.deleted, true);
    });

    it("refuses pull when the team is not entitled", async () => {
      const u = await signUp();
      const t = uniq("canceled-team");
      await createTeam(t, { admins: [u], billingStatus: "canceled" });
      const r = await call("teamPull", {}, u.idToken);
      assert.equal(r.error?.status, "PERMISSION_DENIED");
      assert.deepEqual(r.error?.details, { reason: "not_entitled" });
      const p = await call("teamPush", { assets: [{ kind: "skill", name: "x", content: "x" }] }, u.idToken);
      assert.deepEqual(p.error?.details, { reason: "not_entitled" });

      const loner = await signUp();
      const r2 = await call("teamPull", {}, loner.idToken);
      assert.deepEqual(r2.error?.details, { reason: "not_entitled" });
    });

    it("refuses a removed member even if users.teamId is stale", async () => {
      const u = await signUp();
      await setUser(u.uid, { email: u.email, plan: "team", teamId });
      const r = await call("teamPull", {}, u.idToken);
      assert.deepEqual(r.error?.details, { reason: "not_entitled" });
      const info = await call("teamInfo", {}, u.idToken);
      assert.deepEqual(info.result, { team: null });
    });

    it("refuses blocked team members with reason blocked", async () => {
      const u = await signUp();
      const t = uniq("blk");
      await createTeam(t, { admins: [u] });
      await setUser(u.uid, { blocked: true });
      const r = await call("teamPull", {}, u.idToken);
      assert.deepEqual(r.error?.details, { reason: "blocked" });
    });
  });
});
