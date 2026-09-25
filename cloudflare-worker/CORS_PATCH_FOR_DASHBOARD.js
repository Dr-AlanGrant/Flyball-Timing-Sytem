/*
Cloudflare Worker CORS patch for browser-forwarded flyball timing results.

Current deployed Worker already uses:
  X-API-Key
  X-Device-Id
and validates the single API_KEY secret.

Insert this block immediately after:
  var app = new Hono2();

Do not change checkAuth(); this intentionally keeps the existing single API key.
*/

const TIMER_CORS = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Methods": "POST, OPTIONS",
  "Access-Control-Allow-Headers": "Content-Type, X-API-Key, X-Device-Id",
  "Access-Control-Max-Age": "86400"
};

app.use("/api/data", async (c, next) => {
  await next();
  for (const [name, value] of Object.entries(TIMER_CORS)) {
    c.header(name, value);
  }
});

app.options("/api/data", (c) => {
  return new Response(null, {
    status: 204,
    headers: TIMER_CORS
  });
});
