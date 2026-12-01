/**
 * The invites' admin page (/admin, served by handleAdmin in admin.ts). It holds no secrets: the operator pastes the admin token,
 * which stays in this tab's sessionStorage, and the page calls /api/admin/{list,create,revoke} with it. `{{NONCE}}` is replaced
 * per response with the CSP nonce.
 */
export const ADMIN_PAGE_HTML = `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="robots" content="noindex, nofollow">
<meta name="referrer" content="no-referrer">
<title>Rush 2049 invites</title>
<style nonce="{{NONCE}}">
  :root { color-scheme: light dark; --bg: #f6f6f4; --fg: #1b1b1b; --muted: #666; --line: #d8d8d4; --accent: #c4361b; --card: #fff; }
  @media (prefers-color-scheme: dark) {
    :root { --bg: #161616; --fg: #ececec; --muted: #9a9a9a; --line: #333; --accent: #ff6a3d; --card: #1f1f1f; }
  }
  * { box-sizing: border-box; }
  body { margin: 0; background: var(--bg); color: var(--fg); font: 15px/1.45 system-ui, sans-serif; }
  main { max-width: 900px; margin: 0 auto; padding: 24px 16px 48px; }
  h1 { font-size: 20px; margin: 0 0 16px; }
  h2 { font-size: 15px; margin: 0 0 10px; text-transform: uppercase; letter-spacing: 0.04em; color: var(--muted); }
  section { background: var(--card); border: 1px solid var(--line); border-radius: 8px; padding: 16px; margin-bottom: 16px; }
  label { display: flex; flex-direction: column; gap: 4px; font-size: 13px; color: var(--muted); }
  input { font: inherit; color: var(--fg); background: var(--bg); border: 1px solid var(--line); border-radius: 6px; padding: 7px 9px; }
  .row { display: flex; flex-wrap: wrap; gap: 10px; align-items: flex-end; }
  .row label { flex: 1 1 160px; }
  button { font: inherit; border: 1px solid var(--line); background: var(--bg); color: var(--fg); border-radius: 6px; padding: 7px 12px; cursor: pointer; }
  button.primary { background: var(--accent); border-color: var(--accent); color: #fff; }
  button:disabled { opacity: 0.5; cursor: default; }
  .link { display: flex; gap: 8px; margin-top: 12px; }
  .link input { flex: 1; font-family: ui-monospace, monospace; font-size: 13px; }
  .note { font-size: 13px; color: var(--muted); margin: 8px 0 0; }
  .error { color: var(--accent); }
  .table { overflow-x: auto; }
  table { width: 100%; border-collapse: collapse; font-size: 13px; }
  th, td { text-align: left; padding: 6px 8px; border-bottom: 1px solid var(--line); white-space: nowrap; }
  td.label { white-space: normal; }
  [hidden] { display: none !important; }
</style>
</head>
<body>
<main>
  <h1>Rush 2049 invites</h1>

  <section id="auth">
    <h2>Admin token</h2>
    <div class="row">
      <label>Token (kept in this tab only)<input id="token" type="password" autocomplete="off" spellcheck="false"></label>
      <button id="save-token" class="primary">Use token</button>
      <button id="forget-token">Forget</button>
    </div>
    <p class="note" id="auth-status"></p>
  </section>

  <section>
    <h2>New invite</h2>
    <form id="create" class="row">
      <label>Label (who it is for)<input id="label" maxlength="80" required></label>
      <label>Max uses (blank: unlimited)<input id="max-uses" type="number" min="1" step="1"></label>
      <label>Expires (14d, 48h, 90m, a date; blank: never)<input id="expires"></label>
      <button class="primary" type="submit">Create</button>
    </form>
    <div id="created" hidden>
      <div class="link">
        <input id="created-link" readonly>
        <button id="copy">Copy</button>
      </div>
      <p class="note">The link is shown only now. Send it to the tester.</p>
    </div>
    <p class="note error" id="create-error"></p>
  </section>

  <section>
    <h2>Invites</h2>
    <div class="row"><button id="refresh">Refresh</button></div>
    <p class="note error" id="list-error"></p>
    <div class="table">
      <table>
        <thead><tr><th>Label</th><th>Status</th><th>Uses</th><th>Created</th><th>Expires</th><th>Id</th><th></th></tr></thead>
        <tbody id="invites"></tbody>
      </table>
    </div>
  </section>
</main>
<script nonce="{{NONCE}}">
(function () {
  'use strict';
  var KEY = 'rush-admin-token';
  var $ = function (id) { return document.getElementById(id); };

  function token() {
    try { return sessionStorage.getItem(KEY) || ''; } catch (e) { return ''; }
  }
  function setToken(value) {
    try {
      if (value) sessionStorage.setItem(KEY, value); else sessionStorage.removeItem(KEY);
    } catch (e) { /* storage blocked: the token is not kept */ }
    showAuth();
  }
  function showAuth(message) {
    $('auth-status').textContent = message || (token() ? 'A token is set for this tab.' : 'No token set.');
  }

  function call(method, action, body) {
    var opts = { method: method, headers: { authorization: 'Bearer ' + token() }, cache: 'no-store', credentials: 'omit' };
    if (body) { opts.headers['content-type'] = 'application/json'; opts.body = JSON.stringify(body); }
    return fetch('/api/admin/' + action, opts).then(function (res) {
      return res.json().catch(function () { return {}; }).then(function (data) {
        if (!res.ok) {
          if (res.status === 401) showAuth('The token was refused.');
          throw new Error(data.message || ('HTTP ' + res.status));
        }
        return data;
      });
    });
  }

  function when(ms) { return ms == null ? '-' : new Date(ms).toLocaleString(); }
  function cell(text, cls) {
    var td = document.createElement('td');
    td.textContent = text;
    if (cls) td.className = cls;
    return td;
  }

  function render(invites) {
    var body = $('invites');
    body.textContent = '';
    invites.slice().reverse().forEach(function (inv) {
      var tr = document.createElement('tr');
      tr.appendChild(cell(inv.label, 'label'));
      tr.appendChild(cell(inv.status));
      tr.appendChild(cell(inv.uses + '/' + (inv.maxUses == null ? '-' : inv.maxUses)));
      tr.appendChild(cell(when(inv.createdAt)));
      tr.appendChild(cell(when(inv.expiresAt)));
      tr.appendChild(cell(inv.id));
      var action = document.createElement('td');
      if (!inv.revoked) {
        var button = document.createElement('button');
        button.textContent = 'Revoke';
        button.addEventListener('click', function () {
          if (!confirm('Revoke the invite for "' + inv.label + '"? Its link stops working and its sessions end.')) return;
          button.disabled = true;
          call('POST', 'revoke', { id: inv.id }).then(refresh, function (e) {
            $('list-error').textContent = e.message;
            button.disabled = false;
          });
        });
        action.appendChild(button);
      }
      tr.appendChild(action);
      body.appendChild(tr);
    });
    if (invites.length === 0) {
      var empty = document.createElement('tr');
      empty.appendChild(cell('No invites yet.'));
      body.appendChild(empty);
    }
  }

  function refresh() {
    $('list-error').textContent = '';
    if (!token()) { render([]); return; }
    call('GET', 'list').then(function (data) { render(data.invites); }, function (e) {
      $('list-error').textContent = e.message;
    });
  }

  $('save-token').addEventListener('click', function () {
    setToken($('token').value.trim());
    $('token').value = '';
    refresh();
  });
  $('forget-token').addEventListener('click', function () {
    setToken('');
    $('created').hidden = true;
    $('created-link').value = '';
    render([]);
  });

  $('create').addEventListener('submit', function (ev) {
    ev.preventDefault();
    $('create-error').textContent = '';
    var body = { label: $('label').value.trim() };
    if ($('max-uses').value) body.maxUses = Number($('max-uses').value);
    if ($('expires').value.trim()) body.expires = $('expires').value.trim();
    call('POST', 'create', body).then(function (data) {
      $('created-link').value = data.link;
      $('created').hidden = false;
      $('copy').textContent = 'Copy';
      $('create').reset();
      refresh();
    }, function (e) {
      $('create-error').textContent = e.message;
    });
  });

  $('copy').addEventListener('click', function () {
    var text = $('created-link').value;
    var done = function () { $('copy').textContent = 'Copied'; };
    if (navigator.clipboard) navigator.clipboard.writeText(text).then(done, function () {
      $('created-link').select();
    });
    else { $('created-link').select(); document.execCommand('copy'); done(); }
  });

  $('refresh').addEventListener('click', refresh);
  showAuth();
  refresh();
})();
</script>
</body>
</html>
`;
