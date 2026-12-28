// npm run preview:check: confirms the private preview is behind its login.
//
//   Without credentials, Cloudflare Access must turn away the page, the live
//   feed and the report files before they reach the site.
//   With the publisher's service token, Access must let it through, and the
//   relay must still ask for its own token on /publish.
//
// Reads RELAY_URL and the service token from .preview.env. Prints no secrets.
const site = process.env.RELAY_URL;
if (!site || site.includes("<")) {
  console.error("Set RELAY_URL in .preview.env to the preview's address first.");
  process.exit(1);
}

const UA = { "User-Agent": "where-btc-preview-check/1.0" };
const service =
  process.env.CF_ACCESS_CLIENT_ID && process.env.CF_ACCESS_CLIENT_SECRET
    ? { "CF-Access-Client-Id": process.env.CF_ACCESS_CLIENT_ID, "CF-Access-Client-Secret": process.env.CF_ACCESS_CLIENT_SECRET }
    : undefined;

let failed = 0;
const report = (ok: boolean, what: string, got: string) => {
  if (!ok) failed++;
  console.log(`${ok ? "ok  " : "FAIL"} ${what} (${got})`);
};

async function get(path: string, headers: Record<string, string> = {}) {
  const res = await fetch(new URL(path, site), { headers: { ...UA, ...headers }, redirect: "manual" });
  await res.body?.cancel();
  return res;
}

// Access answers before the site: a redirect to the login, or a refusal.
const turnedAway = (res: Response) =>
  [302, 401, 403].includes(res.status) && !res.headers.get("content-type")?.startsWith("text/plain");
const describe = (res: Response) => {
  const to = res.headers.get("location");
  return `${res.status}${to ? ` to ${new URL(to, site).host}` : ""}`;
};

for (const path of ["/", "/live", "/reports/portfolio.json", "/publish"]) {
  const res = await get(path);
  report(turnedAway(res), `without a login, ${path} is turned away by Access`, describe(res));
}

if (!service) {
  console.log("skip  the publisher's checks: no CF_ACCESS_CLIENT_ID and CF_ACCESS_CLIENT_SECRET in .preview.env");
} else {
  const reports = await get("/reports/portfolio.json", service);
  report(reports.status === 200 || reports.status === 404, "with the service token, Access lets the publisher reach the site", String(reports.status));
  const publish = await get("/publish", service);
  report(publish.status === 403 && !!publish.headers.get("content-type")?.startsWith("text/plain"), "past Access, /publish still needs the relay's token", String(publish.status));
}

console.log(failed ? `\n${failed} check(s) failed.` : "\nThe preview is behind its login.");
process.exit(failed ? 1 : 0);
