// The online preview's address and the headers that get past its login, from
// .preview.env, for the preview scripts that read from the site. Prints no secrets.
const site = process.env.RELAY_URL;
if (!site || site.includes("<")) {
  console.error("Set RELAY_URL in .preview.env to the preview's address first.");
  process.exit(1);
}
const { CF_ACCESS_CLIENT_ID: id, CF_ACCESS_CLIENT_SECRET: secret, PUBLISH_TOKEN: token } = process.env;
if (!id || !secret) {
  console.error("Set CF_ACCESS_CLIENT_ID and CF_ACCESS_CLIENT_SECRET in .preview.env (README, \"The private preview\").");
  process.exit(1);
}

export const SITE = site.replace(/\/$/, "");
// Past Cloudflare Access, as the publisher gets there.
export const ACCESS = { "User-Agent": "where-btc-preview-check/1.0", "CF-Access-Client-Id": id, "CF-Access-Client-Secret": secret };
// The watch's record also needs the publish token.
export const WITH_TOKEN = token ? { ...ACCESS, Authorization: `Bearer ${token}` } : undefined;
