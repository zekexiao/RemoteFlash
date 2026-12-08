'use strict';

const byId = id => document.getElementById(id);
let root = '';
let auditPage = [];
let auditOffset = 0;
const pageSize = 50;

async function request(path, method = 'GET', body) {
  const response = await fetch(path, {
    method, headers: body ? { 'Content-Type': 'application/json' } : {},
    body: body ? JSON.stringify(body) : undefined,
  });
  if (response.status === 204) return null;
  if (!response.ok) throw new Error(`Request failed (${response.status})`);
  return response.json();
}

function list(id, rows, text) {
  byId(id).replaceChildren(...rows.map(row => {
    const item = document.createElement('li');
    item.textContent = text(row);
    return item;
  }));
}

function options(name, rows, label) {
  for (const select of document.querySelectorAll('select[name="' + name + '"]')) {
    const selected = select.value;
    select.replaceChildren(...rows.map(row => new Option(label(row), row.id)));
    if (rows.some(row => row.id === selected)) select.value = selected;
  }
}

async function refreshAudit() {
  auditPage = await request(root + '/audit?limit=' + pageSize + '&offset=' + auditOffset);
  list('audit', auditPage,
    row => `${new Date(row.time * 1000).toISOString()} — ${row.actor} — ${row.action} — ${row.target}`);
  byId('newer').disabled = auditOffset === 0;
  byId('older').disabled = auditPage.length < pageSize;
  byId('export').disabled = auditPage.length === 0;
}

async function refresh() {
  const org = await request('/admin/v1/orgs');
  root = '/admin/v1/orgs/' + encodeURIComponent(org.id);
  const [members, groups, devices] = await Promise.all(
    ['members', 'groups', 'devices'].map(part => request(root + '/' + part + '?limit=100')));
  await refreshAudit();
  byId('organization').textContent = org.name;
  list('members', members, row => `${row.email} — ${row.role}`);
  list('groups', groups, row => row.name);
  list('devices', devices, row => `${row.id} — ${row.name}`);
  options('member', members, row => row.email);
  options('group', groups, row => row.name);
  options('device', devices, row => row.id + ' — ' + row.name);
  byId('console').hidden = false;
  byId('start').hidden = true;
  byId('identity').hidden = true;
  byId('status').textContent = '';
}

async function run(action) {
  try {
    await action();
  } catch (error) {
    byId('status').textContent = error.message;
  }
}

byId('start').onclick = () => run(async () => {
  byId('start').disabled = true;
  try {
    const { url, poll, confirmation } = await request('/admin/v1/session/start', 'POST', {});
    byId('status').textContent = 'Sign-in confirmation code: ' + confirmation;
    byId('identity').href = url;
    byId('identity').hidden = false;
    for (let attempt = 0; attempt < 120; attempt++) {
      await new Promise(resolve => setTimeout(resolve, 2000));
      if (await request('/admin/v1/session/poll', 'POST', { poll })) return await refresh();
    }
    throw new Error('Sign-in expired');
  } finally {
    byId('start').disabled = false;
    byId('identity').hidden = true;
  }
});
byId('refresh').onclick = () => run(refresh);
byId('logout').onclick = () => run(async () => {
  await request('/admin/v1/session/logout', 'POST', {});
  window.location.reload();
});
function form(id, action) {
  byId(id).onsubmit = event => {
    event.preventDefault();
    run(async () => {
      await action(Object.fromEntries(new FormData(event.target)));
      await refresh();
    });
  };
}

form('group', fields => request(root + '/groups/create', 'POST', fields));
form('invite', fields => request(root + '/members/invite', 'POST', fields));
form('role', ({ member, role }) => request(root + '/members/' + member + '/roles', 'PUT', { role }));
form('membership', ({ group, member, state }) =>
  request(root + '/groups/' + group + '/members/' + member, 'PUT', { state }));
form('policy', ({ device, ...policy }) => request(root + '/devices/' + device + '/policy', 'PUT', policy));
form('revoke', async ({ device }) => {
  if (window.confirm('Revoke device ' + device + '?'))
    await request(root + '/devices/' + device + '/revoke', 'POST', {});
});
form('revoke-session', async ({ session }) => {
  if (confirm('Revoke this session?'))
    await request(root + '/sessions/' + encodeURIComponent(session) + '/revoke', 'POST', {});
});
byId('newer').onclick = () => run(async () => {
  auditOffset = Math.max(0, auditOffset - pageSize);
  await refreshAudit();
});
byId('older').onclick = () => run(async () => {
  auditOffset += pageSize;
  await refreshAudit();
});
byId('export').onclick = () => {
  const url = URL.createObjectURL(new Blob([JSON.stringify(auditPage, null, 2)], { type: 'application/json' }));
  const link = document.createElement('a');
  link.href = url;
  link.download = 'remoteflash-audit.json';
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
};
refresh().catch(() => {});
