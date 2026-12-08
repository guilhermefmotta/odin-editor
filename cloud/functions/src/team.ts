// Team workspace: teamInfo, teamPull, teamPush.
//
// Assets live in teams/{teamId}/assets/{kind}__{name}; every pushed version is
// also copied to teams/{teamId}/assets/{id}/versions/{version}.
import { createHash } from "node:crypto";
import { onCall, HttpsError } from "firebase-functions/v2/https";
import {
  CALLABLE_OPTS,
  db,
  enforceRateLimit,
  loadEntitlement,
  requireTeamEntitled,
  requireUid,
  blockedError,
  TeamDoc,
} from "./common";

export const ASSET_KINDS = ["teammate", "skill", "approval_rules", "routine"] as const;
export type AssetKind = (typeof ASSET_KINDS)[number];
const NAME_RE = /^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$/;
export const MAX_ASSETS_PER_PUSH = 50;
export const MAX_ASSET_BYTES = 512 * 1024;
/** Whole-call cap so one transaction (asset + version copy) stays under Firestore's 10 MiB commit limit. */
export const MAX_PUSH_BYTES = 4 * 1024 * 1024;
export const MAX_FILES_PER_ASSET = 64;

export interface AssetDoc {
  kind: AssetKind;
  name: string;
  version: number;
  content: string;
  files: Record<string, string>;
  sha256: string;
  deleted: boolean;
  updatedAt: number;
  updatedBy: string;
}

/**
 * Canonical asset hash (hex):
 *   sha256( utf8(content) || for each relpath in files, sorted by UTF-16 code unit order
 *           (JS default sort; identical to byte order for ASCII paths):
 *             0x00 || utf8(relpath) || 0x00 || utf8(fileContent) )
 * With no files this is plain sha256(content).
 */
export function assetSha256(content: string, files: Record<string, string> | undefined): string {
  const h = createHash("sha256");
  h.update(Buffer.from(content, "utf8"));
  const paths = Object.keys(files ?? {}).sort();
  for (const p of paths) {
    h.update(Buffer.from([0]));
    h.update(Buffer.from(p, "utf8"));
    h.update(Buffer.from([0]));
    h.update(Buffer.from((files as Record<string, string>)[p], "utf8"));
  }
  return h.digest("hex");
}

export function assetId(kind: string, name: string): string {
  return `${kind}__${name}`;
}

function validRelpath(p: string): boolean {
  if (p.length === 0 || p.length > 512) return false;
  if (p.startsWith("/") || p.includes("\\") || p.includes("\0")) return false;
  return !p.split("/").some((seg) => seg === ".." || seg === "" || seg === ".");
}

interface PushAsset {
  kind: AssetKind;
  name: string;
  content: string;
  files: Record<string, string>;
  baseVersion?: number;
  deleted: boolean;
  bytes: number;
}

function invalid(msg: string, index?: number): HttpsError {
  return new HttpsError("invalid-argument", msg, index === undefined ? undefined : { index });
}

function parsePushAssets(raw: unknown): PushAsset[] {
  if (!Array.isArray(raw) || raw.length < 1 || raw.length > MAX_ASSETS_PER_PUSH) {
    throw invalid(`assets must be an array of 1..${MAX_ASSETS_PER_PUSH} items`);
  }
  const seen = new Set<string>();
  let total = 0;
  const out = raw.map((a: unknown, i: number): PushAsset => {
    if (!a || typeof a !== "object") throw invalid("asset must be an object", i);
    const o = a as Record<string, unknown>;
    if (typeof o.kind !== "string" || !(ASSET_KINDS as readonly string[]).includes(o.kind)) {
      throw invalid(`kind must be one of ${ASSET_KINDS.join(", ")}`, i);
    }
    if (typeof o.name !== "string" || !NAME_RE.test(o.name)) {
      throw invalid("name must match ^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$", i);
    }
    const deleted = o.deleted === true;
    if (o.deleted !== undefined && typeof o.deleted !== "boolean") throw invalid("deleted must be a boolean", i);
    let content = "";
    if (o.content !== undefined || !deleted) {
      if (typeof o.content !== "string") throw invalid("content must be a string", i);
      content = o.content;
    }
    const files: Record<string, string> = {};
    if (o.files !== undefined && o.files !== null) {
      if (typeof o.files !== "object" || Array.isArray(o.files)) throw invalid("files must be an object", i);
      const entries = Object.entries(o.files as Record<string, unknown>);
      if (entries.length > MAX_FILES_PER_ASSET) throw invalid(`at most ${MAX_FILES_PER_ASSET} files per asset`, i);
      for (const [p, v] of entries) {
        if (!validRelpath(p)) throw invalid(`invalid relpath: ${JSON.stringify(p)}`, i);
        if (typeof v !== "string") throw invalid(`file ${p} content must be a string`, i);
        files[p] = v;
      }
    }
    let baseVersion: number | undefined;
    if (o.baseVersion !== undefined && o.baseVersion !== null) {
      if (typeof o.baseVersion !== "number" || !Number.isInteger(o.baseVersion) || o.baseVersion < 0) {
        throw invalid("baseVersion must be a non-negative integer", i);
      }
      baseVersion = o.baseVersion;
    }
    const kind = o.kind as AssetKind;
    const name = o.name;
    const id = assetId(kind, name);
    if (seen.has(id)) throw invalid(`duplicate asset ${kind}/${name}`, i);
    seen.add(id);
    if (deleted) {
      // Tombstones carry no payload.
      content = "";
      for (const k of Object.keys(files)) delete files[k];
    }
    let bytes = Buffer.byteLength(content, "utf8");
    for (const [p, v] of Object.entries(files)) bytes += Buffer.byteLength(p, "utf8") + Buffer.byteLength(v, "utf8");
    if (bytes > MAX_ASSET_BYTES) {
      throw invalid(`asset ${kind}/${name} exceeds ${MAX_ASSET_BYTES} bytes`, i);
    }
    total += bytes;
    return { kind, name, content, files, baseVersion, deleted, bytes };
  });
  if (total > MAX_PUSH_BYTES) throw invalid(`push exceeds ${MAX_PUSH_BYTES} bytes in total; split it`);
  return out;
}

function assetsCol(teamId: string) {
  return db.collection("teams").doc(teamId).collection("assets");
}

export const teamInfo = onCall(CALLABLE_OPTS, async (req) => {
  const uid = requireUid(req);
  await enforceRateLimit(uid, "teamInfo");
  const ent = await loadEntitlement(uid);
  if (ent.blocked) throw blockedError();
  if (!ent.teamId || !ent.team || !ent.member) return { team: null };

  const team: TeamDoc = ent.team;
  const members = team.members ?? {};
  const role = ent.member.role === "admin" ? "admin" : "member";

  let memberList: { uid: string; email: string; role: string }[] = [];
  if (role === "admin") {
    memberList = Object.entries(members)
      .map(([mUid, m]) => ({ uid: mUid, email: m?.email ?? "", role: m?.role === "admin" ? "admin" : "member" }))
      .sort((a, b) => a.email.localeCompare(b.email) || a.uid.localeCompare(b.uid));
  }

  let assets: Record<string, unknown>[] = [];
  if (ent.teamEntitled) {
    const snap = await assetsCol(ent.teamId)
      .select("kind", "name", "version", "updatedAt", "updatedBy", "deleted", "sha256")
      .get();
    assets = snap.docs.map((d) => {
      const a = d.data();
      return {
        kind: a.kind,
        name: a.name,
        version: a.version,
        updatedAt: a.updatedAt,
        updatedBy: a.updatedBy,
        deleted: a.deleted === true,
        sha256: a.sha256,
      };
    });
  }

  return {
    team: {
      id: ent.teamId,
      name: team.name ?? ent.teamId,
      plan: team.plan ?? "",
      seats: typeof team.seats === "number" ? team.seats : 0,
      seatsUsed: Object.keys(members).length,
      billingStatus: team.billingStatus ?? "",
      role,
      entitled: ent.teamEntitled,
    },
    members: memberList,
    assets,
  };
});

export const teamPull = onCall(CALLABLE_OPTS, async (req) => {
  const uid = requireUid(req);
  await enforceRateLimit(uid, "teamPull");
  const ent = await loadEntitlement(uid);
  requireTeamEntitled(ent);
  const data = (req.data ?? {}) as { since?: unknown };
  let query: FirebaseFirestore.Query = assetsCol(ent.teamId);
  if (data.since !== undefined && data.since !== null) {
    if (typeof data.since !== "number" || !Number.isFinite(data.since)) {
      throw new HttpsError("invalid-argument", "since must be a number (ms)");
    }
    query = query.where("updatedAt", ">", data.since);
  }
  const snap = await query.get();
  const assets = snap.docs.map((d) => {
    const a = d.data() as AssetDoc;
    return {
      kind: a.kind,
      name: a.name,
      version: a.version,
      content: a.content ?? "",
      files: a.files ?? {},
      sha256: a.sha256,
      deleted: a.deleted === true,
      updatedAt: a.updatedAt,
    };
  });
  return { teamId: ent.teamId, assets };
});

export const teamPush = onCall(CALLABLE_OPTS, async (req) => {
  const uid = requireUid(req);
  await enforceRateLimit(uid, "teamPush");
  const ent = await loadEntitlement(uid);
  requireTeamEntitled(ent);
  if (ent.member.role !== "admin") {
    throw new HttpsError("permission-denied", "only team admins can push", { reason: "not_admin" });
  }
  const items = parsePushAssets(((req.data ?? {}) as { assets?: unknown }).assets);
  const col = assetsCol(ent.teamId);

  return db.runTransaction(async (tx) => {
    const refs = items.map((a) => col.doc(assetId(a.kind, a.name)));
    const snaps = await tx.getAll(...refs);
    const current = snaps.map((s) => (s.exists ? (s.data() as AssetDoc) : null));

    const conflicts: { kind: string; name: string; version: number }[] = [];
    items.forEach((a, i) => {
      const curVersion = current[i]?.version ?? 0;
      if (a.baseVersion !== undefined && a.baseVersion !== curVersion) {
        conflicts.push({ kind: a.kind, name: a.name, version: curVersion });
      }
    });
    if (conflicts.length > 0) {
      throw new HttpsError("failed-precondition", "assets changed on the server", { conflicts });
    }

    const pushed: { kind: string; name: string; version: number }[] = [];
    const skipped: { kind: string; name: string; version: number }[] = [];
    const now = Date.now();
    items.forEach((a, i) => {
      const cur = current[i];
      const sha = assetSha256(a.content, a.files);
      if (cur && cur.sha256 === sha && (cur.deleted === true) === a.deleted) {
        skipped.push({ kind: a.kind, name: a.name, version: cur.version });
        return;
      }
      if (!cur && a.deleted) {
        // Deleting something that never existed: nothing to record.
        skipped.push({ kind: a.kind, name: a.name, version: 0 });
        return;
      }
      const version = (cur?.version ?? 0) + 1;
      const doc: AssetDoc = {
        kind: a.kind,
        name: a.name,
        version,
        content: a.content,
        files: a.files,
        sha256: sha,
        deleted: a.deleted,
        updatedAt: now,
        updatedBy: uid,
      };
      tx.set(refs[i], doc);
      tx.set(refs[i].collection("versions").doc(String(version)), doc);
      pushed.push({ kind: a.kind, name: a.name, version });
    });
    return { pushed, skipped };
  });
});
