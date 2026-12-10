// Odin Cloud Admin (docs/cloud.md, "Admin page"). Firebase Auth + Firestore from the browser; what
// an operator may read and change is enforced by firestore.rules (the odinAdmin custom claim).
// On localhost (or with ?emulator=1) it uses the emulators of the demo project.
import { initializeApp } from "https://www.gstatic.com/firebasejs/13.4.0/firebase-app.js";
import {
	getAuth, connectAuthEmulator, onAuthStateChanged, signInWithEmailAndPassword, signInWithPopup,
	GoogleAuthProvider, signOut,
} from "https://www.gstatic.com/firebasejs/13.4.0/firebase-auth.js";
import {
	getFirestore, connectFirestoreEmulator, collection, doc, getDoc, getDocs, query, where, limit,
	updateDoc, serverTimestamp,
} from "https://www.gstatic.com/firebasejs/13.4.0/firebase-firestore.js";

const $ = (id) => document.getElementById(id);
const DAY = 86400 * 1000;
const ACTIVE_DAYS = 30; // functions/src/devices.ts

const params = new URLSearchParams(location.search);
const local = ["localhost", "127.0.0.1"].includes(location.hostname) || params.get("emulator") === "1";

async function firebaseConfig() {
	if (local) return { projectId: "demo-odin-editor-app", apiKey: "fake-api-key", authDomain: "localhost" };
	// Firebase Hosting serves the project's web config here
	const r = await fetch("/__/firebase/init.json");
	if (!r.ok) throw new Error("no Firebase config (/__/firebase/init.json): deploy with Firebase Hosting");
	return r.json();
}

const app = initializeApp(await firebaseConfig());
const auth = getAuth(app);
const db = getFirestore(app);
if (local) {
	connectAuthEmulator(auth, "http://127.0.0.1:9099", { disableWarnings: true });
	connectFirestoreEmulator(db, "127.0.0.1", 8080);
	$("env").textContent = "Emulators";
	$("env").className = "pill amber";
	$("env").hidden = false;
}

// ---- helpers ---------------------------------------------------------------------
function el(tag, props = {}, ...children) {
	const e = document.createElement(tag);
	for (const [k, v] of Object.entries(props)) {
		if (k === "class") e.className = v;
		else if (k === "onclick") e.addEventListener("click", v);
		else if (k === "title") e.title = v;
		else e.setAttribute(k, v);
	}
	for (const c of children) if (c !== null && c !== undefined) e.append(c instanceof Node ? c : document.createTextNode(String(c)));
	return e;
}

function ago(ms) {
	if (!ms) return "never";
	const d = Date.now() - ms;
	if (d < 90 * 1000) return "just now";
	if (d < 3600 * 1000) return `${Math.floor(d / 60000)} min ago`;
	if (d < DAY) return `${Math.floor(d / 3600000)} h ago`;
	return `${Math.floor(d / DAY)} days ago`;
}

function when(ms) {
	return ms ? new Date(ms).toLocaleString(undefined, { dateStyle: "medium", timeStyle: "short" }) : "—";
}

const OS = { macos: "macOS", windows: "Windows", linux: "Linux" };

function deviceState(d) {
	if (d.blockedByAdmin) return ["Blocked", "red"];
	if (d.revoked) return ["Signed out", "amber"];
	if (typeof d.lastSeen === "number" && Date.now() - d.lastSeen < ACTIVE_DAYS * DAY) return ["Active", "green"];
	return ["Inactive", ""];
}

function toast(text) {
	const t = $("toast");
	t.textContent = text;
	t.hidden = false;
	clearTimeout(toast.timer);
	toast.timer = setTimeout(() => (t.hidden = true), 2600);
}

async function guarded(fn) {
	try {
		await fn();
	} catch (e) {
		console.error(e);
		toast(e?.code === "permission-denied" ? "Not allowed (odinAdmin claim?)" : `Error: ${e?.message ?? e}`);
	}
}

// ---- data ------------------------------------------------------------------------
async function devicesOf(uid) {
	const snap = await getDocs(collection(db, "devices", uid, "items"));
	return snap.docs.map((d) => ({ hash: d.id, ...d.data() })).sort((a, b) => (b.lastSeen ?? 0) - (a.lastSeen ?? 0));
}

async function teamOf(teamId) {
	if (!teamId) return null;
	const snap = await getDoc(doc(db, "teams", teamId));
	return snap.exists() ? { id: teamId, ...snap.data() } : { id: teamId, missing: true };
}

async function search(text) {
	const q = text.trim();
	const found = new Map();
	if (!q) return [];
	if (!q.includes("@")) {
		const byUid = await getDoc(doc(db, "users", q));
		if (byUid.exists()) found.set(q, { uid: q, ...byUid.data() });
	}
	const lower = q.toLowerCase();
	const snap = await getDocs(query(collection(db, "users"), where("email", ">=", lower), where("email", "<=", lower + ""), limit(25)));
	for (const d of snap.docs) found.set(d.id, { uid: d.id, ...d.data() });
	const users = [...found.values()];
	await Promise.all(users.map(async (u) => {
		u.devices = await devicesOf(u.uid);
		u.lastSeen = Math.max(0, ...u.devices.map((d) => d.lastSeen ?? 0));
	}));
	return users;
}

// ---- views -----------------------------------------------------------------------
let selected = null;

function userStatus(u) {
	return u.blocked ? el("span", { class: "pill red" }, "Blocked") : el("span", { class: "pill green" }, "Active");
}

function renderResults(users) {
	const body = $("results").querySelector("tbody");
	body.replaceChildren();
	$("results").hidden = users.length === 0;
	$("search-status").textContent = users.length ? `${users.length} account${users.length === 1 ? "" : "s"}` : "No account found.";
	for (const u of users) {
		const active = u.devices.filter((d) => deviceState(d)[0] === "Active").length;
		const tr = el("tr", { onclick: () => guarded(() => openUser(u.uid)) },
			el("td", {}, u.email ?? "—"),
			el("td", {}, el("span", { class: `pill ${u.plan === "team" ? "blue" : ""}` }, u.plan ?? "free")),
			el("td", {}, u.teamId ?? "—"),
			el("td", {}, `${active} active · ${u.devices.length}`),
			el("td", { title: when(u.lastSeen) }, ago(u.lastSeen)),
			el("td", {}, userStatus(u)));
		tr.dataset.uid = u.uid;
		if (u.uid === selected) tr.classList.add("selected");
		body.append(tr);
	}
}

async function openUser(uid) {
	selected = uid;
	for (const tr of $("results").querySelectorAll("tbody tr")) tr.classList.toggle("selected", tr.dataset.uid === uid);
	const snap = await getDoc(doc(db, "users", uid));
	const u = { uid, ...(snap.data() ?? {}) };
	const [devices, team, flagSnap] = await Promise.all([
		devicesOf(uid), teamOf(u.teamId), getDocs(query(collection(db, "adminFlags"), where("uid", "==", uid))),
	]);
	$("detail").hidden = false;
	$("d-email").textContent = u.email ?? "(no e-mail)";
	$("d-uid").textContent = uid;
	const status = $("d-status");
	status.textContent = u.blocked ? "Blocked" : "Active";
	status.className = `pill ${u.blocked ? "red" : "green"}`;
	const block = $("d-block");
	block.textContent = u.blocked ? "Unblock Account" : "Block Account";
	block.className = u.blocked ? "btn" : "btn danger";
	block.onclick = () => guarded(async () => {
		if (!u.blocked && !confirm(`Block ${u.email}? Premium features stop at the next license renewal. The editor keeps working.`)) return;
		await updateDoc(doc(db, "users", uid), { blocked: !u.blocked, updatedAt: serverTimestamp() });
		toast(u.blocked ? "Account unblocked" : "Account blocked");
		await openUser(uid);
	});
	$("d-plan").textContent = u.plan ?? "free";
	if (team && !team.missing) {
		const role = team.members?.[uid]?.role ?? "not a member";
		$("d-team").textContent = `${team.name ?? team.id} (${team.id}) · ${role} · billing ${team.billingStatus ?? "—"}`;
		$("d-seats").textContent = `${Object.keys(team.members ?? {}).length} of ${team.seats ?? 0} used`;
	} else {
		$("d-team").textContent = team?.missing ? `${team.id} (missing)` : "—";
		$("d-seats").textContent = "—";
	}
	const last = Math.max(0, ...devices.map((d) => d.lastSeen ?? 0));
	$("d-last").textContent = last ? `${ago(last)} · ${when(last)}` : "never";
	const active = devices.filter((d) => deviceState(d)[0] === "Active").length;
	$("d-count").textContent = `${active} active of 3 · ${devices.length} known`;

	const body = $("d-devices").querySelector("tbody");
	body.replaceChildren();
	if (devices.length === 0) body.append(el("tr", {}, el("td", { colspan: "7", class: "muted" }, "No devices yet.")));
	for (const d of devices) {
		const [label, color] = deviceState(d);
		const ref = doc(db, "devices", uid, "items", d.hash);
		const by = `admin:${auth.currentUser?.email ?? auth.currentUser?.uid}`;
		const actions = el("td", { class: "actions" });
		if (!d.revoked) {
			actions.append(el("button", { class: "btn small", onclick: () => guarded(async () => {
				await updateDoc(ref, { revoked: true, revokedAt: Date.now(), revokedBy: by });
				toast(`${d.name} signed out`);
				await openUser(uid);
			}) }, "Revoke"));
		}
		if (!d.blockedByAdmin) {
			actions.append(el("button", { class: "btn small danger", onclick: () => guarded(async () => {
				if (!confirm(`Block ${d.name}? It stays refused even after a new sign-in.`)) return;
				await updateDoc(ref, { revoked: true, revokedAt: Date.now(), revokedBy: by, blockedByAdmin: true });
				toast(`${d.name} blocked`);
				await openUser(uid);
			}) }, "Block"));
		} else {
			actions.append(el("button", { class: "btn small", onclick: () => guarded(async () => {
				await updateDoc(ref, { revoked: false, blockedByAdmin: false });
				toast(`${d.name} unblocked`);
				await openUser(uid);
			}) }, "Unblock"));
		}
		body.append(el("tr", {},
			el("td", { title: d.hash }, d.name ?? "Computer", el("div", { class: "muted small mono" }, d.hash.slice(0, 12) + "…")),
			el("td", {}, `${OS[d.os] ?? d.os ?? "?"} · ${d.arch ?? ""}`),
			el("td", {}, d.version ?? "—"),
			el("td", { title: when(d.lastSeen) }, ago(d.lastSeen)),
			el("td", {}, d.lastIpCountry || "—"),
			el("td", {}, el("span", { class: `pill ${color}` }, label)),
			actions));
	}
	renderFlags($("d-flags"), flagSnap.docs.map((f) => ({ id: f.id, ...f.data() })), false);
}

function renderFlags(list, flags, withOpen) {
	list.replaceChildren();
	if (flags.length === 0) list.append(el("li", { class: "empty" }, "None."));
	for (const f of flags.sort((a, b) => (b.at ?? 0) - (a.at ?? 0))) {
		const item = el("li", {},
			el("span", { class: `pill ${f.resolved ? "" : "amber"}` }, f.resolved ? "Resolved" : f.kind === "many_countries" ? "Countries" : f.kind),
			el("div", { class: "grow" }, f.detail ?? f.kind,
				el("div", { class: "muted small" }, `${(f.countries ?? []).join(", ")}${f.countries ? " · " : ""}${ago(f.at)}`)));
		if (withOpen) item.append(el("button", { class: "btn small", onclick: () => guarded(() => openUser(f.uid)) }, "Open"));
		if (!f.resolved) {
			item.append(el("button", { class: "btn small", onclick: () => guarded(async () => {
				await updateDoc(doc(db, "adminFlags", f.id), { resolved: true, resolvedAt: Date.now(), resolvedBy: auth.currentUser?.email ?? auth.currentUser?.uid });
				toast("Flag resolved");
				await loadOverview();
				if (selected) await openUser(selected);
			}) }, "Resolve"));
		}
		list.append(item);
	}
}

async function loadOverview() {
	const flags = await getDocs(query(collection(db, "adminFlags"), where("resolved", "==", false), limit(50)));
	const withEmail = await Promise.all(flags.docs.map(async (f) => {
		const data = { id: f.id, ...f.data() };
		const u = await getDoc(doc(db, "users", data.uid));
		data.detail = `${u.data()?.email ?? data.uid}: ${data.detail ?? data.kind}`;
		return data;
	}));
	renderFlags($("flags"), withEmail, true);
	const cfg = (await getDoc(doc(db, "config", "app"))).data() ?? {};
	const ks = $("killswitch");
	ks.replaceChildren(
		el("dt", {}, "Disabled"), el("dd", {}, (cfg.disabledVersions ?? []).join(", ") || "none"),
		el("dt", {}, "Minimum"), el("dd", {}, cfg.minVersionForPremium || "none"),
		el("dt", {}, "Unknown"), el("dd", {}, cfg.blockUnknownVersions ? "refused" : "allowed"),
		el("dt", {}, "Message"), el("dd", {}, cfg.message || "(default)"));
}

// ---- wiring ----------------------------------------------------------------------
$("login-form").addEventListener("submit", (e) => {
	e.preventDefault();
	$("login-error").hidden = true;
	signInWithEmailAndPassword(auth, $("login-email").value, $("login-password").value).catch((err) => {
		$("login-error").textContent = err.message;
		$("login-error").hidden = false;
	});
});
$("login-google").addEventListener("click", () => signInWithPopup(auth, new GoogleAuthProvider()).catch((err) => {
	$("login-error").textContent = err.message;
	$("login-error").hidden = false;
}));
$("signout").addEventListener("click", () => signOut(auth));
$("search-form").addEventListener("submit", (e) => {
	e.preventDefault();
	guarded(async () => {
		$("search-status").textContent = "Searching…";
		renderResults(await search($("search").value));
	});
});

onAuthStateChanged(auth, async (user) => {
	$("who").textContent = user ? user.email ?? user.uid : "";
	$("signout").hidden = !user;
	let admin = false;
	if (user) admin = (await user.getIdTokenResult(true)).claims.odinAdmin === true;
	$("login").hidden = admin;
	$("app").hidden = !admin;
	if (user && !admin) {
		$("login-error").textContent = `${user.email ?? user.uid} has no odinAdmin claim.`;
		$("login-error").hidden = false;
	}
	if (admin) {
		await guarded(loadOverview);
		const q = params.get("q");
		if (q) {
			$("search").value = q;
			await guarded(async () => {
				const users = await search(q);
				renderResults(users);
				if (users.length === 1 || params.get("open") === "1") await openUser(users[0].uid);
			});
		}
	}
});
