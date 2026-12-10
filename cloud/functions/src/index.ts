// Odin cloud backend (Firebase Cloud Functions v2, us-central1).
import { setGlobalOptions } from "firebase-functions/v2";

setGlobalOptions({ region: "us-central1", maxInstances: 10 });

export { issueLicense } from "./license";
export { listDevices, revokeDevice } from "./devices";
export { teamInfo, teamPull, teamPush } from "./team";
export { billingWebhook } from "./billing";
