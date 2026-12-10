# Odin Cloud: account, license, Team Workspace

Odin is open-core. The editor is MIT and free, and it works fully offline without an account.
Odin Cloud adds the paid features for companies. Its first feature is the **Team Workspace**.
Paid features are enforced **on the server**: every team call checks the license, the plan and
the role in Firebase. The license the editor caches only decides what the interface shows.

| Piece | Where |
|---|---|
| Backend (Firebase Functions v2, Firestore, Firebase Auth; TypeScript) | `cloud/` (`functions/src`, `firestore.rules`, `scripts/admin.ts`, `scripts/keygen.mjs`) |
| Admin page (static, Firebase Hosting) | `cloud/admin/` |
| Public client config (built into the editor) | `cloud/odin-cloud.json` |
| Client | `src/account/` (account, license, devices, PKCE, secure store, Team Workspace sync), Settings › Account, Hub › Team Workspace |
| Tests | `cd cloud && npm test` (emulators); `tests/unit_account.cpp` (`ctest -R unit_account`); end to end: `ODIN_CPP_E2E=<build-tests>/tests/editor_account_tests npm run test:e2e:cpp` |

![Settings › Account](images/cloud-acct-in-light.png)
![Your devices](images/cloud-devices-light.png)
![Team Workspace](images/cloud-team-light.png)

## What is sent (privacy)

- **Signing in:** the e-mail and password you type go to Firebase Auth; with Google or GitHub, only that provider's token is sent.
- **License:** the install id (a random id stored in `<config>/install-id`) and this computer's device are sent to `issueLicense`. The device is a one-way hash of the OS's machine id (see [Devices](#devices); never the id itself), the name you give the computer, the OS, the CPU type and Odin's version. The license that comes back holds your uid, a SHA-256 of your e-mail, your plan, your team id and role, the features, the dates, the install id and the device hash.
- **On Odin Cloud's side:** each device keeps its name, OS, version, first and last renewal and a coarse country (from the request's IP address, when the front end provides one). The full IP address goes only into a log that Firestore deletes after 7 days (abuse checks).
- **Team Workspace:** only what an admin ticks and publishes is uploaded: teammate `.md` files, skill folders (text), approval rules and routine templates.
- **Never sent:** code, prompts, answers, file names or file contents of your projects.
- **Signed out:** nothing in `src/account` touches the network.

## What is stored where

| What | Where |
|---|---|
| Refresh token | OS secure store, service `dev.odin.account`: macOS Keychain (this device only), Windows Credential Manager (`CredWriteW`, local machine), Linux Secret Service via `secret-tool` if it is installed and a keyring answers. Otherwise `<config>/credentials.json` with mode 0600. `ODIN_SECURE_STORE=file` forces the file. |
| ID token | Memory only. It is refreshed when less than 5 minutes remain. |
| Account (uid, e-mail, provider, profile picture address) | `<config>/account.json`, which holds no secret |
| Profile picture | `<config>/avatar/<hash>.png`, at most 128 px, fetched again at most once a day |
| License | `<config>/license.json`. It is signed, bound to this install and this computer, and checked offline. |
| This computer's name | `<config>/device.json` (Settings › Account › This computer) |
| Team Workspace state and backups | `<config>/team-workspace/` |

## Sign-in

All sign-in methods end in a Firebase session obtained through the Identity Toolkit REST API.

- **Google:** authorization code with PKCE S256 (RFC 7636/8252). It uses a Google OAuth client of type **Desktop app**. The browser comes back to `http://127.0.0.1:<random port>/callback`, and the `state` value is checked. The code is exchanged with the verifier, then `accounts:signInWithIdp` is called with `id_token=…&providerId=google.com`.
- **GitHub:** the OAuth **device flow**. The editor shows a code and copies it, then opens `github.com/login/device`. Once you approve, it calls `signInWithIdp` with `access_token=…&providerId=github.com`. No client secret ships with the editor.
- **E-mail link:** `sendOobCode` (`EMAIL_SIGNIN`), with the continue URL set to `http://localhost:<port>/email`, which the editor listens on for 30 minutes. You can also paste the link into the Account page. The editor then calls `signInWithEmailLink`.
- **E-mail and password:** `signInWithPassword` or `signUp`.
- **`odin://auth?…`:** the same callback, delivered by the OS. On Windows and Linux, a second `odin-editor odin://auth…` process forwards it to the running editor over IPC (`auth_callback`). On macOS it arrives as an Apple Event; the `.app` declares the scheme in `Info.plist` (`scripts/package_macos.sh`).

## Avatar and Account drawer

Beside the Settings gear, the toolbar shows the signed-in account: the profile picture from Google or GitHub (`photoUrl`), else colored initials (the color comes from the uid), or a person glyph when signed out. A small dot shows the license: green when valid; amber for the grace period, expiry within 3 days, or a renewal that did not reach Odin Cloud; red when blocked or expired. The tooltip reads name · e-mail · plan.

Clicking it, or **Account…** in the palette, opens the Account drawer. It shows the plan (Free / Pro / Team) and the provider, the license (status, valid until, last check, install id, Refresh License), the team (name, role, seats, members; one `teamInfo` call per opening) and the premium features of each plan, with checkmarks from the license's `features` and the roadmap marked "coming soon". The **Upgrade / Contact Sales** link goes to `upgradeUrl` in `cloud/odin-cloud.json`, or a placeholder. Signed out, the drawer offers the sign-in and says the editor needs no account. Both follow the account's events; nothing polls.

![Account drawer, Team](images/account-drawer-team-light.png)

Screenshots use a made-up account in memory: `EDITOR_RUN=account:fake:team` (also `free`, `grace`, `blocked`, `out`; `ODIN_FAKE_PHOTO_URL` sets a picture).

## License

- **Format:** the token is `base64url(payload).base64url(sig)`. The signature is Ed25519 over the ASCII bytes of the payload segment. The payload is `{v, kid, uid, emailHash, plan, teamId, role, features[], blocked, iat, exp = iat + 14 d, installId, deviceHash, status, statusMessage}`. `status` is `ok`, or `version_unsupported` from the [kill switch](#kill-switch).
- **Keys:** the private key exists only in Secret Manager (`ODIN_LICENSE_KEY`). The public key is in `cloud/odin-cloud.json` (`licensePublicKey`) and is built into the editor. Verification uses Monocypher.
- **Renewal:** the editor asks for a new license after sign-in, when the cached one is 3 or more days old, and every 6 hours while open. Automatic attempts happen at most once an hour.
- **Expiry and grace:** after `exp`, a 3-day grace period keeps the features on and shows a notice. After that, or if the account is blocked, the paid features turn off with a banner in Settings › Account and the Team tab, plus one toast. The editor itself is never affected.
- **Rejected licenses:** a license that is tampered with, signed with another key, issued to another install, issued to another computer (device hash) or issued to another account is ignored.
- **Refusals the editor remembers** (in `license.json`, next to the license it has): `device_limit`, `device_revoked`, `device_blocked`. Each has its own banner in Settings › Account, the Account drawer and the Team tab.

## Devices

A paid seat (a Team member, or a personal Pro plan) has the premium features on at most **3 devices**. Free accounts have no limit (they have no premium features). The editor itself never counts devices: it works on every computer, signed in or not, offline.

**The device id.** The editor reads the OS's own machine id and sends only `SHA-256("odin-device-id-v1:" || id)` as lowercase hex (`kDeviceSalt` in `src/account/device.hpp`). The salt makes the hash Odin's own: it does not match the bare SHA-256 another program could compute from the same id.

| OS | Machine id |
|---|---|
| macOS | `IOPlatformUUID` of `IOPlatformExpertDevice` (IOKit), the hardware UUID |
| Windows | `HKLM\SOFTWARE\Microsoft\Cryptography\MachineGuid` (64-bit registry view) |
| Linux | `/etc/machine-id`, else `/var/lib/dbus/machine-id` |

The id is trimmed and lower-cased first (braces removed). With no usable id (all zeros, `uninitialized`, missing), the install id stands in: `SHA-256("odin-device-id-v1:install:" || installId)`.

**What Odin Cloud keeps** in `devices/{uid}/items/{deviceHash}`: `name`, `os`, `arch`, `version`, `installIdHash`, `firstSeen`, `lastSeen` (ms), `lastIpCountry`, `revoked`, `revokedAt`, `revokedBy`, `blockedByAdmin`.

**The limit.** A device counts while it is not revoked and was seen in the last 30 days (a device away longer has no usable license left: 14 days + 3 of grace). On a 4th device, `issueLicense` answers `FAILED_PRECONDITION` with `details = {reason: "device_limit", limit: 3, devices: [...]}`. The editor opens the **Device limit reached** dialog with those devices; **Sign Out** on one calls `revokeDevice({deviceHash})` and asks for the license again.

![Device limit reached](images/cloud-device-limit-light.png)

**Revoked devices.** A device signed out (from another device, or by an operator) is refused at its next renewal (`PERMISSION_DENIED`, `device_revoked`). Its license runs out normally: the premium features stay on until `exp` + 3 days, with a banner, then turn off. Signing in again on that device brings it back: the first `issueLicense` after a sign-in sends `reactivate: true`, honored only if the ID token's `auth_time` is newer than `revokedAt` (and the limit allows it).

**Blocked devices.** An operator can block a device (`blockedByAdmin`). It is refused even after a new sign-in (`device_blocked`), and the editor turns its premium features off at once.

**Your devices.** Settings › Account lists the account's devices (name, OS, version, last seen, country; *This computer* marked), each with **Sign Out**, and lets you rename this computer. The Account drawer shows "2 of 3 devices". The callables are `listDevices({deviceHash?})` and `revokeDevice({deviceHash, currentHash?})`.

## Kill switch

`config/app` turns the premium features off for versions of the editor that must not use them any more. The free editor is never affected.

```js
config/app = {
  disabledVersions: ["1.4.0", "v1.4.1-3-gabc"], // exact, or the same X.Y.Z
  minVersionForPremium: "1.5.0",                // older X.Y.Z refused ("" none)
  blockUnknownVersions: false,                  // refuse "dev" and other unparsable versions too
  message: "Odin 1.4.0 has a bug: update."      // shown to the user ("" a default)
}
```

For such a version `issueLicense` answers `FAILED_PRECONDITION` (`version_unsupported`) with the message, and sends in `details.license` a **signed** license without features whose `status` is `version_unsupported`. The editor saves it: the premium features turn off at once and the banner says "This version is no longer supported for premium features — update". The next renewal of an updated editor replaces it. Operate it with `npm run admin -- kill-switch …`.

## Abuse signal

Never a block, only a flag for an operator. On every renewal:

- The full IP address (the first `X-Forwarded-For` hop) goes into `ipLog` with `expireAt` = now + 7 days. A Firestore **TTL policy** on `ipLog.expireAt` (in `firestore.indexes.json`) deletes it.
- The country comes from a header the front end adds: `X-Country-Code`, `X-Client-Geo-Location` (its region), `CF-IPCountry` or `X-AppEngine-Country`. Cloud Functions alone adds none; without one, the device's country stays empty and this check does nothing. To get it, put an external HTTPS load balancer in front of the functions with the custom request header `X-Country-Code: {client_region}`.
- `usage/{uid}` keeps the countries of the last 24 hours. More than 3 (`ODIN_ABUSE_COUNTRIES`) writes `adminFlags/{uid}__many_countries`.

## Admin page

`cloud/admin/` is a static page (HTML + JS, Firebase Auth and Firestore from the browser, no build step) for operators with the `odinAdmin` custom claim. It searches accounts by e-mail prefix or uid and shows the plan, the team (role, seats, billing), the devices (OS, version, last seen, country, state) and the flags. It can block or unblock an account, revoke, block or unblock a device, and resolve a flag. It also shows the kill switch (read-only).

`firestore.rules` gives operators read access to `users`, `teams`, `devices`, `adminFlags` and `config`, and lets them change only `users`, `teams`, `config`, the revocation fields of a device and the resolution fields of a flag. Clients never read any of them except their own `users/{uid}`. `ipLog`, `usage`, `licenses` and team assets stay closed to everyone.

On `localhost` (or with `?emulator=1`) the page uses the emulators of `demo-odin-editor-app`. Elsewhere it reads the project's web config from Firebase Hosting's `/__/firebase/init.json`.

![Admin page](images/cloud-admin-light.png)

## Team Workspace

The backend functions are `teamInfo`, `teamPull` and `teamPush`. All of them are rate-limited and check the plan and role on the server.

**Roles:**
- Admins tick local items and publish them. Each publish creates a new version, and the history is kept in `teams/{id}/assets/{kind__name}/versions`.
- A stale base version is refused (`FAILED_PRECONDITION`).
- Members pull.

**Where pulled items go:**

| Kind | Destination |
|---|---|
| teammate | `<config>/teammates/<name>.md` |
| skill | `<config>/skills/<name>/` (paths are checked) |
| approval_rules | Merged into `<config>/approval-rules.json`. Your own rules are never removed. |
| routine | Added to `<config>/routines.toml`, turned off (a template) |

A pull backs up whatever it replaces into `team-workspace/backup/<time>/` first.

Users without a Team plan see one explanation in that tab and nowhere else.

## Development (emulators)

```sh
export JAVA_HOME=/opt/homebrew/opt/openjdk@21 PATH=/opt/homebrew/opt/openjdk@21/bin:$PATH   # Firestore emulator
cd cloud && npm run setup        # once: deps in cloud/ and cloud/functions/
npm test                         # creates a dev key (gitignored), builds, runs the emulators and the tests
npm run emulators                # keep them running (project demo-odin-editor-app: offline-only)
# the editor against them:
ODIN_CLOUD=emulator ODIN_LICENSE_PUBLIC_KEY=$(cat cloud/functions/.dev-public-key) ODIN_SECURE_STORE=file ./build/odin-editor
```

`ODIN_CLOUD=emulator` points the editor at `127.0.0.1:9099` (Auth) and `127.0.0.1:5001` (Functions).

The admin page against the emulators:

```sh
cd cloud && firebase emulators:start --project demo-odin-editor-app --only auth,functions,firestore,hosting
# another terminal: an operator account (emulator only)
FIRESTORE_EMULATOR_HOST=127.0.0.1:8080 FIREBASE_AUTH_EMULATOR_HOST=127.0.0.1:9099 \
  npm run admin -- grant-admin-claim op@odin.test --project demo-odin-editor-app   # the user must exist in the Auth emulator
open http://127.0.0.1:5050/
```

Screenshots of the editor use made-up states in memory: `EDITOR_RUN=account:fake:team` (also `limit`, `revoked`, `killed`).

## Production: what to do (nothing has been deployed)

1. **Blaze plan.** Functions and Secret Manager require it: Firebase console › `odin-editor-app` › Upgrade. Set a budget alert.
2. **Firestore.** Create the database in Native mode, location `nam5` or `us-central1`.
3. **Authentication › Sign-in method:**
   - **Email/Password:** enable it, and also enable **Email link (passwordless sign-in)**. `localhost` is already an authorized domain.
   - **Google:** enable it. Then in Google Cloud console › APIs & Services › Credentials, create an **OAuth client ID** of type **Desktop app** in the same project. Put its client ID and client secret in `cloud/odin-cloud.json` › `google`. A desktop client's secret is not confidential (RFC 8252 §8.5).
   - **GitHub:** first create a **GitHub OAuth App** under github.com › Settings › Developer settings. Set its callback URL to `https://odin-editor-app.firebaseapp.com/__/auth/handler`, then tick **Enable Device Flow**. Enter its client ID and secret in the Firebase console's GitHub provider. Put the client ID in `cloud/odin-cloud.json` › `github.clientId`.
4. **Web API key.** Project settings › General › Web API key → `cloud/odin-cloud.json` › `apiKey`. It is public.
5. **License key:**
   ```sh
   cd cloud && npm run setup
   npm run keygen -- --out ~/odin-license.pem          # prints licensePublicKey and kid
   firebase functions:secrets:set ODIN_LICENSE_KEY --data-file ~/odin-license.pem --project odin-editor-app
   # paste the printed public key into cloud/odin-cloud.json › licensePublicKey, then keep the .pem in a password manager and delete it
   ```
6. **Billing webhook secret:**
   ```sh
   openssl rand -hex 32 | firebase functions:secrets:set BILLING_WEBHOOK_SECRET --data-file - --project odin-editor-app
   ```
   Give the same value to the billing provider. For Stripe, also set `BILLING_PROVIDER=stripe` in `cloud/functions/.env`. Point the provider's webhook at `https://us-central1-odin-editor-app.cloudfunctions.net/billingWebhook`. The signature header is `Odin-Signature` (or `Stripe-Signature`): `t=<unix>,v1=<hex hmac_sha256(secret, t.body)>`.
7. **Deploy:**
   ```sh
   cd cloud && firebase deploy --only functions,firestore:rules,firestore:indexes,hosting --project odin-editor-app
   ```
   `firestore:indexes` also sets the TTL policy on `ipLog.expireAt`. Check it in the console (Firestore › Time-to-live) or with `gcloud firestore fields ttls list --project odin-editor-app`. `hosting` publishes the admin page at `https://odin-editor-app.web.app/`.
   Optional, for the country of each device and the abuse signal: an external HTTPS load balancer in front of the functions with the custom request header `X-Country-Code: {client_region}` (see [Abuse signal](#abuse-signal)).
8. **Rebuild the editor.** `cloud/odin-cloud.json` is built in. Until `apiKey` and `licensePublicKey` are filled in, sign-in is turned off and the editor says so.
9. **Your operator account.** Sign in once in the editor (or on the admin page) with your own account so that it exists in Firebase Auth. Then give it the admin claim:
   ```sh
   gcloud auth application-default login
   cd cloud && npm run admin -- grant-admin-claim you@company.com
   ```
   The claim takes effect at the next ID token (sign out and in again on the admin page). `revoke-admin-claim` takes it away.
10. **Operate.** Commands like these in `cloud/`:
   ```sh
   npm run admin -- create-team acme --name "Acme" --seats 10 --admin dana@acme.dev
   npm run admin -- add-member acme leo@acme.dev --role member
   npm run admin -- remove-member acme leo@acme.dev      # frees the seat
   npm run admin -- set-seats acme 12
   npm run admin -- block someone@x.com                  # also revokes their refresh tokens; unblock undoes it
   npm run admin -- set-plan someone@x.com pro
   npm run admin -- devices someone@x.com                # name, OS, version, last seen, country, state
   npm run admin -- revoke-device someone@x.com 3fa2     # by hash prefix; a new sign-in on it brings it back
   npm run admin -- block-device someone@x.com 3fa2      # refused until unblock-device
   npm run admin -- kill-switch disable 1.4.0            # also: enable, min 1.5.0|none, unknown on|off, message "…", show
   npm run admin -- flags                                # abuse signals; resolve-flag <id>
   ```

## Costs

- Functions and Secret Manager need the Blaze plan. At this scale usage stays inside the free tiers:
  - Functions: 2M invocations per month.
  - Firestore: 50k reads and 20k writes per day.
  - Secret Manager: about $0.06 per secret version per month beyond 6 free versions. This setup uses 2 secrets.
- Every function has `minInstances: 0` (no idle cost) and `maxInstances: 10`.
- The editor calls `issueLicense` about every 3 days per signed-in install. It calls the team functions only when the Team tab or a pull is used, and `listDevices` when Settings › Account or the Account drawer opens.
- Each renewal also writes one device, one `ipLog` entry (deleted after 7 days by the TTL policy) and, with a country, one `usage` document.
