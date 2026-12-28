// The two sites the browser tests open, both built fresh for each run:
//   sample  the sample build, served by `vite preview`
//   live    the live build served by the relay (`wrangler dev`), the same way
//           Cloudflare serves the deployed site: one address for the page,
//           /live and /reports/, with the page's security headers.
export const SAMPLE_URL = "http://127.0.0.1:4173";
export const LIVE_URL = "http://127.0.0.1:8789";
export const LIVE_STATE = ".e2e/state"; // the test relay's storage, apart from `npm run live`'s
