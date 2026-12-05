// web/test/invite_link.mjs -- the end-to-end tests' invite links (online/lib/server/invites.ts): online play and the boards' writes
// need the lobby's invite session cookie, so every test page opens an invite link first, as a tester would.
//
// The code: --invite <code>, else RUSH_ONLINE_INVITE. The local lobby makes one invite at start and prints its link; start it with a
// known code to pass the same one here:
//   (cd online && ONLINE_DEV_INVITE=<32 base64url characters> npm run dev)
// A public lobby (the default, production included) needs none: its /api/health says invitesRequired: false.

/** The invite code to use, or null when the lobby needs none. Throws when it needs one and none was given. */
export async function inviteCodeFor(lobbyUrl, args) {
  const health = await fetch(`${lobbyUrl}/api/health`).then((r) => r.json());
  if (health.invitesRequired === false) return null;
  const code = args.invite || process.env.RUSH_ONLINE_INVITE;
  if (!code) {
    throw new Error('the lobby needs an invite: pass --invite <code> (or RUSH_ONLINE_INVITE), the code of the link the lobby printed ' +
                    '(start it with ONLINE_DEV_INVITE=<code> npm run dev to choose it)');
  }
  return code;
}

/**
 * Open the invite in this page's browser context, the way `how` says: 'link' opens <lobby>/i/<code> (the lobby sets the cookie and
 * redirects); 'page' is the page's own ?invite=<code> (web/shell/shell.js posts it to the lobby and drops it from the address bar),
 * so the caller loads the page with the returned query entries. Returns those entries ({} for 'link').
 */
export async function openInvite(page, lobbyUrl, code, how = 'link') {
  if (!code) return {};
  if (how === 'page') return { invite: code };
  const res = await page.goto(`${lobbyUrl}/i/${code}`);
  const landed = new URL(page.url());
  if (landed.searchParams.get('invite_status')) throw new Error(`the invite link did not work: ${landed.searchParams.get('invite_status')}`);
  const cookies = await page.context().cookies(lobbyUrl);
  if (!cookies.some((c) => c.name === 'rush_invite' && c.httpOnly)) throw new Error(`no invite cookie after the link (${res?.status()})`);
  return {};
}

/** After a page loaded with ?invite=: the code must be gone from its address bar, and the cookie set. */
export async function checkInviteTaken(page, lobbyUrl, code) {
  if (!code) return;
  const deadline = Date.now() + 15000;
  while (Date.now() < deadline) {
    const cookies = await page.context().cookies(lobbyUrl);
    if (cookies.some((c) => c.name === 'rush_invite')) break;
    await new Promise((r) => setTimeout(r, 100));
  }
  if (page.url().includes(code)) throw new Error('the invite code is still in the address bar');
  const cookies = await page.context().cookies(lobbyUrl);
  if (!cookies.some((c) => c.name === 'rush_invite' && c.httpOnly)) throw new Error('the page did not take its ?invite= link');
}
