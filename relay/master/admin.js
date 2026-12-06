// Admin console for remoteflash_master. Loaded as an external script so the
// page can run under a strict Content-Security-Policy (no inline JS or CSS).

const LOCAL_KEY = 'rfAdminKey';
const SESSION_KEY = 'rfAdminSessionKey';
const REFRESH_MS = 5000;

const state = {
  key: '',
  tab: 'overview',
  status: null,
  accounts: null,
  stats: null,
  audit: [],
  auditLoaded: false,
  relayQuery: '',
  accountQuery: '',
  accountPlan: '',
  accountStatus: '',
  accountSort: 'created',
  accountPage: 0,
  accountPageSize: 12,
  auditQuery: '',
  auditKind: '',
  auditPage: 0,
  auditPageSize: 20,
  timer: null,
  tick: 0,
  modalUser: null,
  onlineIds: new Set(),
  busy: new Set(),
};

const $ = id => document.getElementById(id);

// --------------------------------------------------------------- utilities

function esc(value) {
  return String(value == null ? '' : value).replace(/[&<>"']/g, c => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
  }[c]));
}

function ago(seconds) {
  if (seconds == null || seconds < 0) return '—';
  if (seconds < 60) return seconds + ' 秒前';
  if (seconds < 3600) return Math.floor(seconds / 60) + ' 分钟前';
  if (seconds < 86400) return Math.floor(seconds / 3600) + ' 小时前';
  return Math.floor(seconds / 86400) + ' 天前';
}

function duration(seconds) {
  if (seconds == null) return '—';
  const d = Math.floor(seconds / 86400);
  const h = Math.floor(seconds % 86400 / 3600);
  const m = Math.floor(seconds % 3600 / 60);
  if (d) return d + ' 天 ' + h + ' 小时';
  if (h) return h + ' 小时 ' + m + ' 分';
  return m + ' 分';
}

function fmtTime(seconds) {
  if (!seconds) return '—';
  return new Date(seconds * 1000).toLocaleString('zh-CN', { hour12: false });
}

function toast(text, bad) {
  const el = $('toast');
  el.textContent = text;
  el.classList.toggle('bad', !!bad);
  el.classList.add('show');
  clearTimeout(el._timer);
  el._timer = setTimeout(() => el.classList.remove('show'), 2600);
}

function busy(key, on) {
  if (on) state.busy.add(key); else state.busy.delete(key);
  document.querySelectorAll('[data-busy]').forEach(el => {
    if (el.dataset.busy === key) el.disabled = on;
  });
}

// ------------------------------------------------------------------- api

async function api(path, opts = {}) {
  const headers = Object.assign({}, opts.headers || {});
  if (opts.body !== undefined && !headers['Content-Type']) {
    headers['Content-Type'] = 'application/json';
  }
  if (state.key) headers.Authorization = 'Bearer ' + state.key;
  const response = await fetch(path, Object.assign({}, opts, { headers }));
  let payload = null;
  const type = response.headers.get('content-type') || '';
  if (type.includes('application/json')) {
    try { payload = await response.json(); } catch (_) { payload = null; }
  }
  if (!response.ok) {
    const error = new Error((payload && (payload.message || payload.error)) || ('HTTP ' + response.status));
    error.status = response.status;
    throw error;
  }
  return payload === null ? {} : payload;
}

// ------------------------------------------------------------ key storage

function storedKey() {
  try {
    return sessionStorage.getItem(SESSION_KEY) || localStorage.getItem(LOCAL_KEY) || '';
  } catch (_) {
    return '';
  }
}

function persistKey(key, remember) {
  try {
    sessionStorage.removeItem(SESSION_KEY);
    localStorage.removeItem(LOCAL_KEY);
    if (!key) return;
    if (remember) localStorage.setItem(LOCAL_KEY, key);
    else sessionStorage.setItem(SESSION_KEY, key);
  } catch (_) { /* storage can be disabled */ }
}

// --------------------------------------------------------------- login flow

function setLoginError(message) {
  $('loginError').textContent = message || '';
}

function showLogin(message, focus = true) {
  stopRefresh();
  closeModal();
  $('login').hidden = false;
  $('shell').hidden = true;
  setLoginError(message || '');
  if (focus) {
    const input = $('adminKey');
    input.focus();
    input.select();
  }
}

function showShell() {
  $('login').hidden = true;
  $('shell').hidden = false;
  setLoginError('');
}

async function connect(key, auto) {
  state.key = key || '';
  $('loginBtn').disabled = true;
  setLoginError('');
  try {
    state.status = await api('/api/status');
    showShell();
    $('connState').textContent = '已连接';
    $('connState').classList.remove('stale');
    setTab(state.tab, true);
    await refreshAll();
    startRefresh();
    return true;
  } catch (error) {
    if (auto && error.status !== 401) {
      showLogin('无法连接 master：' + error.message);
    } else if (error.status === 401) {
      showLogin(auto ? '管理密钥已失效，请重新输入' : '管理密钥无效');
    } else {
      showLogin('无法连接 master：' + error.message);
    }
    return false;
  } finally {
    $('loginBtn').disabled = false;
  }
}

function logout() {
  state.key = '';
  persistKey('', false);
  state.status = null;
  state.accounts = null;
  state.stats = null;
  state.audit = [];
  state.auditLoaded = false;
  state.tab = 'overview';
  state.accountPage = 0;
  state.auditPage = 0;
  state.onlineIds = new Set();
  $('adminKey').value = '';
  $('rememberKey').checked = false;
  showLogin('', false);
}

// ------------------------------------------------------------- navigation

function setTab(name, force) {
  if (!force && state.tab === name) return;
  state.tab = name;
  document.querySelectorAll('.tab').forEach(tab => {
    const active = tab.dataset.tab === name;
    tab.classList.toggle('active', active);
    tab.setAttribute('aria-selected', active ? 'true' : 'false');
  });
  for (const view of ['overview', 'relay', 'accounts', 'audit']) {
    $('view-' + view).hidden = view !== name;
  }
  if (name === 'accounts') ensureAccounts();
  if (name === 'audit') ensureAudit();
  if (name === 'overview' && state.status && state.status.accountConfigured && !state.stats) {
    loadStats().catch(() => {});
  }
}

// ------------------------------------------------------------- data loads

async function loadStatus(silent) {
  try {
    state.status = await api('/api/status');
    const hosts = state.status.hostsUdp.length + state.status.hostsTcp.length;
    state.onlineIds = new Set(
      state.status.hostsUdp.concat(state.status.hostsTcp).map(host => host.id)
    );
    $('connState').textContent = '已连接';
    $('connState').classList.remove('stale');
    renderOverview();
    renderRelay();
    if (state.tab === 'accounts' && state.accounts) renderAccounts();
    return true;
  } catch (error) {
    $('connState').textContent = '连接中断';
    $('connState').classList.add('stale');
    if (error.status === 401) {
      showLogin('管理密钥已失效，请重新连接');
    } else if (!silent) {
      toast('刷新状态失败：' + error.message, true);
    }
    return false;
  }
}

async function loadStats() {
  if (!state.status || !state.status.accountConfigured) return;
  try {
    state.stats = await api('/v1/admin/stats');
    renderStats();
  } catch (error) {
    if (error.status === 401) showLogin('管理密钥已失效，请重新连接');
    else if (error.status !== 404) toast('读取账号统计失败：' + error.message, true);
  }
}

async function loadAccounts() {
  if (!state.status || !state.status.accountConfigured) {
    state.accounts = null;
    renderAccounts();
    return;
  }
  try {
    state.accounts = await api('/v1/admin/users');
    renderAccounts();
  } catch (error) {
    if (error.status === 401) showLogin('管理密钥已失效，请重新连接');
    else {
      $('accountRows').innerHTML =
        `<tr><td colspan="5" class="empty-row bad">${esc(error.message)}</td></tr>`;
      toast('读取账号失败：' + error.message, true);
    }
  }
}

async function loadAudit() {
  try {
    const data = await api('/api/audit?limit=500');
    state.audit = data.events || [];
    state.auditLoaded = true;
    renderAudit();
  } catch (error) {
    if (error.status === 401) showLogin('管理密钥已失效，请重新连接');
    else {
      $('auditRows').innerHTML =
        `<tr><td colspan="5" class="empty-row bad">${esc(error.message)}</td></tr>`;
    }
  }
}

function ensureAccounts() {
  if (!state.status) return;
  if (!state.status.accountConfigured) {
    renderAccounts();
    return;
  }
  if (!state.accounts) {
    $('accountRows').innerHTML = '<tr><td colspan="5" class="empty-row">加载中…</td></tr>';
    loadAccounts();
  }
  if (!state.stats) loadStats();
}

function ensureAudit() {
  if (!state.auditLoaded) {
    $('auditRows').innerHTML = '<tr><td colspan="5" class="empty-row">加载中…</td></tr>';
    loadAudit();
  }
}

async function refreshAll() {
  const ok = await loadStatus();
  if (!ok) return;
  if (state.status.accountConfigured) {
    await Promise.all([loadStats(), loadAccounts()]);
  }
  if (state.tab === 'audit') await loadAudit();
}

// -------------------------------------------------------------- rendering

function renderOverview() {
  const data = state.status;
  if (!data) return;
  const hosts = data.hostsUdp.length + data.hostsTcp.length;
  const forwards = data.forwardersUdp.length + data.forwardersTcp.length;
  $('uptime').textContent = duration(data.uptimeSeconds);
  $('hostCount').textContent = hosts;
  $('fwdCount').textContent = forwards;
  $('pairs').textContent = data.pairs;
  $('bindings').textContent = data.bindings;
  $('accountOverview').hidden = !data.accountConfigured;
  if (data.accountConfigured) {
    const stats = state.stats || { users: 0, devices: 0, shares: 0 };
    const devices = (state.accounts && state.accounts.devices) || [];
    const online = devices.filter(device => state.onlineIds.has(device.device_id)).length;
    $('statUsers').textContent = stats.users;
    $('statDevices').textContent = stats.devices;
    $('statShares').textContent = stats.shares;
    $('statOnline').textContent = online;
  }
}

function renderStats() {
  const stats = state.stats || { users: 0, devices: 0, shares: 0 };
  const devices = (state.accounts && state.accounts.devices) || [];
  const online = devices.filter(device => state.onlineIds.has(device.device_id)).length;
  $('accUsers').textContent = stats.users;
  $('accDevices').textContent = stats.devices;
  $('accShares').textContent = stats.shares;
  $('accOnline').textContent = online;
  if (state.status && state.status.accountConfigured) {
    $('statUsers').textContent = stats.users;
    $('statDevices').textContent = stats.devices;
    $('statShares').textContent = stats.shares;
    $('statOnline').textContent = online;
  }
}

// ---------------------------------------------------------------- relay

function hostRow(host) {
  return `<tr>
    <td class="mono">${esc(host.id)}</td>
    <td class="mono">${esc(host.endpoint)}</td>
    <td>${ago(host.lastSeenSeconds)}</td>
    <td><span class="pill ${host.account ? 'account' : ''}">${host.account ? '账号' : '密钥'}</span>
        <span class="mono muted">${esc(host.key)}</span></td>
    <td class="muted">${host.maxBitrateMbps ? host.maxBitrateMbps + ' Mb/s' : '—'}</td>
    <td class="actions"><button class="btn small" type="button"
        data-action="forget-id" data-id="${esc(host.id)}">解除绑定</button></td>
  </tr>`;
}

function forwarderRow(forwarder) {
  return `<tr><td class="mono">${esc(forwarder.endpoint)}</td><td>${ago(forwarder.lastSeenSeconds)}</td></tr>`;
}

function tableBody(rows, columns, emptyText) {
  return rows.length ? rows.join('') : `<tr><td colspan="${columns}" class="empty-row">${esc(emptyText)}</td></tr>`;
}

function renderRelay() {
  const data = state.status;
  if (!data) return;
  const query = state.relayQuery.trim().toLowerCase();
  const matches = host => !query ||
    [host.id, host.endpoint, host.key].some(value => String(value || '').toLowerCase().includes(query));
  const udp = data.hostsUdp.filter(matches);
  const tcp = data.hostsTcp.filter(matches);
  const fu = data.forwardersUdp;
  const ft = data.forwardersTcp;

  $('hostsUdp').innerHTML = tableBody(udp.map(hostRow), 6, query ? '没有匹配的 UDP 主机' : '暂无 UDP 主机');
  $('hostsTcp').innerHTML = tableBody(tcp.map(hostRow), 6, query ? '没有匹配的 TCP 主机' : '暂无 TCP 主机');
  $('fwdUdp').innerHTML = tableBody(fu.map(forwarderRow), 2, '暂无 UDP 转发服务');
  $('fwdTcp').innerHTML = tableBody(ft.map(forwarderRow), 2, '暂无 TCP 转发服务');
  $('hostCountUdp').textContent = udp.length;
  $('hostCountTcp').textContent = tcp.length;
  $('fwdCountUdp').textContent = fu.length;
  $('fwdCountTcp').textContent = ft.length;
  $('relaySummary').textContent = `${udp.length + tcp.length} 台主机 · ${fu.length + ft.length} 个转发服务`;
}

// --------------------------------------------------------------- accounts

function shareLookup() {
  const map = new Map();
  const shares = (state.accounts && state.accounts.shares) || [];
  for (const share of shares) {
    if (!map.has(share.user_id)) map.set(share.user_id, []);
    map.get(share.user_id).push(share);
  }
  return map;
}

function accountsView() {
  const snapshot = state.accounts || { users: [], devices: [], shares: [] };
  const devicesByUser = new Map();
  for (const device of snapshot.devices) {
    if (!devicesByUser.has(device.user_id)) devicesByUser.set(device.user_id, []);
    devicesByUser.get(device.user_id).push(device);
  }
  const sharesByUser = shareLookup();
  const query = state.accountQuery.trim().toLowerCase();
  let users = snapshot.users.map(user => {
    const devices = devicesByUser.get(user.id) || [];
    const shares = sharesByUser.get(user.id) || [];
    return { user, devices, shares };
  });
  if (query) {
    users = users.filter(({ user, devices }) =>
      user.email.toLowerCase().includes(query) ||
      user.id.toLowerCase().includes(query) ||
      devices.some(device =>
        device.device_id.toLowerCase().includes(query) ||
        String(device.name || '').toLowerCase().includes(query))
    );
  }
  if (state.accountPlan) users = users.filter(({ user }) => user.plan === state.accountPlan);
  if (state.accountStatus) users = users.filter(({ user }) => user.status === state.accountStatus);
  switch (state.accountSort) {
    case 'email':
      users.sort((a, b) => a.user.email.localeCompare(b.user.email));
      break;
    case 'plan':
      users.sort((a, b) => a.user.plan.localeCompare(b.user.plan) ||
        a.user.email.localeCompare(b.user.email));
      break;
    case 'devices':
      users.sort((a, b) => b.devices.length - a.devices.length ||
        a.user.email.localeCompare(b.user.email));
      break;
    default:
      users.sort((a, b) => b.user.created_at - a.user.created_at);
  }
  return users;
}

function pager(items, page, size) {
  const pages = Math.max(1, Math.ceil(items.length / size));
  const current = Math.min(Math.max(0, page), pages - 1);
  const start = current * size;
  return {
    page: current,
    pages,
    start,
    end: Math.min(items.length, start + size),
    items: items.slice(start, start + size),
  };
}

function deviceCell(devices) {
  if (!devices.length) return '<span class="muted">无设备</span>';
  const online = devices.filter(device => state.onlineIds.has(device.device_id)).length;
  const lines = devices.slice(0, 2).map(device =>
    `<span class="mono">${esc(device.device_id)}</span> ${esc(device.name || '')}`).join('<br>');
  return `<span class="pill ${online ? 'online' : 'offline'}">${online}/${devices.length} 在线</span>
    <span class="sub">${lines}${devices.length > 2 ? '<br>…' : ''}</span>`;
}

function renderAccounts() {
  const configured = state.status && state.status.accountConfigured;
  $('accountUnavailable').hidden = !!configured;
  $('accountContent').hidden = !configured;
  if (!configured) return;

  const all = accountsView();
  const current = pager(all, state.accountPage, state.accountPageSize);
  state.accountPage = current.page;
  const rows = current.items.map(({ user, devices, shares }) => {
    const active = user.status !== 'disabled';
    return `<tr>
      <td><span>${esc(user.email)}</span><span class="sub mono">${esc(user.id)}</span></td>
      <td><span class="pill ${user.plan === 'pro' ? 'account' : ''}">${esc(user.plan)}</span></td>
      <td><span class="pill ${active ? 'ok' : 'bad'}">${active ? '正常' : '停用'}</span></td>
      <td>${deviceCell(devices)}${shares.length ? `<span class="sub">${shares.length} 个共享授权</span>` : ''}</td>
      <td class="actions">
        <button class="btn small" type="button" data-action="user-detail" data-id="${esc(user.id)}">详情</button>
        <button class="btn small" type="button" data-action="user-status" data-id="${esc(user.id)}"
          data-status="${active ? 'disabled' : 'active'}">${active ? '停用' : '启用'}</button>
      </td>
    </tr>`;
  });
  $('accountRows').innerHTML = tableBody(rows, 5, all.length ? '没有匹配的账号' : '暂无账号');
  $('accountSummary').textContent = all.length
    ? `显示 ${current.start + 1}–${current.end} / ${all.length} 个账号`
    : '共 0 个账号';
  renderPager('accountPager', 'accountPageLabel', 'account', current);
  renderStats();
}

function renderPager(pagerId, labelId, name, current) {
  const el = $(pagerId);
  el.hidden = current.pages <= 1;
  if (el.hidden) return;
  $(labelId).textContent = `第 ${current.page + 1} / ${current.pages} 页`;
  el.querySelectorAll('[data-page]').forEach(button => {
    const dir = Number(button.dataset.dir);
    button.disabled = (dir < 0 && current.page === 0) ||
      (dir > 0 && current.page >= current.pages - 1);
  });
}

function openUserModal(userId) {
  const snapshot = state.accounts || { users: [], devices: [], shares: [] };
  const user = snapshot.users.find(entry => entry.id === userId);
  if (!user) {
    toast('账号已不存在', true);
    return;
  }
  state.modalUser = userId;
  const devices = snapshot.devices.filter(device => device.user_id === userId);
  const ownedIds = new Set(devices.map(device => device.device_id));
  const shares = (snapshot.shares || []).filter(share =>
    ownedIds.has(share.device_id) || share.user_id === userId);
  const active = user.status !== 'disabled';
  const deviceRows = devices.map(device => {
    const online = state.onlineIds.has(device.device_id);
    return `<tr>
      <td class="mono">${esc(device.device_id)}</td>
      <td>${esc(device.name || '—')}</td>
      <td><span class="pill ${online ? 'online' : 'offline'}">${online ? '在线' : '离线'}</span></td>
      <td class="muted">${fmtTime(device.last_seen)}</td>
      <td class="actions"><button class="btn small danger" type="button"
        data-action="device-delete" data-id="${esc(device.device_id)}">删除</button></td>
    </tr>`;
  }).join('');
  const shareRows = shares.map(share => `<tr>
      <td class="mono">${esc(share.device_id)}</td>
      <td>${esc(share.email || share.user_id)}</td>
      <td><span class="pill ${share.permission === 'control' ? 'account' : ''}">${esc(share.permission)}</span></td>
      <td class="actions"><button class="btn small danger" type="button"
        data-action="share-delete" data-device="${esc(share.device_id)}"
        data-id="${esc(share.user_id)}">撤销</button></td>
    </tr>`).join('');

  const body = `
    <dl class="kv">
      <dt>邮箱</dt><dd>${esc(user.email)}</dd>
      <dt>用户 ID</dt><dd class="mono">${esc(user.id)}</dd>
      <dt>套餐</dt><dd><span class="pill ${user.plan === 'pro' ? 'account' : ''}">${esc(user.plan)}</span></dd>
      <dt>状态</dt><dd><span class="pill ${active ? 'ok' : 'bad'}">${active ? '正常' : '停用'}</span></dd>
      <dt>注册时间</dt><dd>${fmtTime(user.created_at)}</dd>
    </dl>

    <h3>设备 <span class="count">${devices.length}</span></h3>
    ${devices.length ? `<div class="table-wrap"><table>
      <thead><tr><th>设备 ID</th><th>名称</th><th>状态</th><th>最近使用</th><th></th></tr></thead>
      <tbody>${deviceRows}</tbody></table></div>`
      : '<p class="muted">该账号还没有绑定设备。</p>'}

    <h3>共享授权 <span class="count">${shares.length}</span></h3>
    ${shares.length ? `<div class="table-wrap"><table>
      <thead><tr><th>设备 ID</th><th>共享给</th><th>权限</th><th></th></tr></thead>
      <tbody>${shareRows}</tbody></table></div>`
      : '<p class="muted">没有其他账号可以使用该账号的设备。</p>'}

    <h3>重置密码</h3>
    <div class="form-row">
      <label class="field">
        <span>新密码（至少 8 位）</span>
        <input id="resetPassword" type="password" autocomplete="new-password" data-busy="password-${esc(user.id)}">
      </label>
      <button class="btn" type="button" data-action="user-password" data-id="${esc(user.id)}"
        data-busy="password-${esc(user.id)}">重置密码</button>
    </div>
    <p class="muted">重置后该账号的所有登录会话立即失效。</p>
  `;

  const footer = `
    <button class="btn small" type="button" data-action="user-plan" data-id="${esc(user.id)}" data-plan="free"${user.plan === 'free' ? ' disabled' : ''}>设为 free</button>
    <button class="btn small" type="button" data-action="user-plan" data-id="${esc(user.id)}" data-plan="pro"${user.plan === 'pro' ? ' disabled' : ''}>设为 pro</button>
    <button class="btn small ${active ? 'danger' : ''}" type="button" data-action="user-status"
      data-id="${esc(user.id)}" data-status="${active ? 'disabled' : 'active'}">${active ? '停用账号' : '启用账号'}</button>
  `;
  openModal(user.email, body, footer);
}

// ------------------------------------------------------------------ audit

const auditKinds = {
  login_ok: ['登录成功', 'ok'],
  login_fail: ['登录失败', 'bad'],
  login_blocked: ['登录封禁', 'bad'],
  signup: ['注册', 'account'],
  device_delete: ['设备删除', 'warn'],
  admin: ['管理员操作', 'warn'],
};

function auditView() {
  const query = state.auditQuery.trim().toLowerCase();
  return state.audit.filter(event => {
    if (state.auditKind && event.kind !== state.auditKind) return false;
    if (!query) return true;
    return [event.actor, event.detail, event.remote, event.kind]
      .some(value => String(value || '').toLowerCase().includes(query));
  });
}

function renderAudit() {
  const events = auditView();
  const current = pager(events, state.auditPage, state.auditPageSize);
  state.auditPage = current.page;
  const rows = current.items.map(event => {
    const meta = auditKinds[event.kind] || [event.kind, ''];
    return `<tr>
      <td class="muted">${esc(fmtTime(event.time))}</td>
      <td><span class="pill ${meta[1]}">${esc(meta[0])}</span></td>
      <td>${esc(event.actor)}</td>
      <td>${esc(event.detail)}</td>
      <td class="mono">${esc(event.remote)}</td>
    </tr>`;
  });
  $('auditRows').innerHTML = tableBody(rows, 5, state.audit.length ? '没有匹配的事件' : '暂无事件');
  $('auditSummary').textContent = events.length === state.audit.length
    ? `最近 ${eventCount(state.audit.length)}`
    : `${events.length} / ${state.audit.length} 条事件`;
  renderPager('auditPager', 'auditPageLabel', 'audit', current);
}

function eventCount(n) {
  return n + ' 条事件';
}

// ------------------------------------------------------------------ modal

function openModal(title, bodyHtml, footerHtml) {
  $('modalTitle').textContent = title;
  $('modalBody').innerHTML = bodyHtml;
  $('modalFooter').innerHTML = footerHtml || '';
  $('modal').hidden = false;
  document.body.classList.add('modal-open');
  setTimeout(() => {
    const input = $('modalBody').querySelector('input:not([type=hidden])');
    (input || $('modalClose')).focus();
  }, 0);
}

function closeModal() {
  $('modal').hidden = true;
  $('modalBody').innerHTML = '';
  $('modalFooter').innerHTML = '';
  state.modalUser = null;
  document.body.classList.remove('modal-open');
}

async function reloadAccountViews() {
  await loadAccounts();
  await loadStats();
  if (state.modalUser) openUserModal(state.modalUser);
}

// ----------------------------------------------------------------- actions

async function forgetId(id) {
  if (!confirm('解除设备 ' + id + ' 的身份绑定？主机下次注册时会重新绑定当前公钥。')) return;
  try {
    await api('/api/forget-id', { method: 'POST', body: JSON.stringify({ id }) });
    toast('已解除 ' + id);
    await loadStatus(true);
  } catch (error) {
    toast(error.message, true);
  }
}

async function setUserPlan(userId, plan) {
  if (state.busy.has('user')) return;
  busy('user', true);
  try {
    await api('/v1/admin/users/' + encodeURIComponent(userId) + '/plan',
      { method: 'POST', body: JSON.stringify({ plan }) });
    toast('套餐已更新为 ' + plan);
    await reloadAccountViews();
  } catch (error) {
    toast(error.message, true);
  } finally {
    busy('user', false);
  }
}

async function setUserStatus(userId, status) {
  const text = status === 'disabled' ? '停用' : '启用';
  if (!confirm(text + '该账号？')) return;
  try {
    await api('/v1/admin/users/' + encodeURIComponent(userId) + '/status',
      { method: 'POST', body: JSON.stringify({ status }) });
    toast('账号已' + text);
    await reloadAccountViews();
  } catch (error) {
    toast(error.message, true);
  }
}

async function resetPassword(userId) {
  const input = $('resetPassword');
  const password = input ? input.value : '';
  if (password.length < 8) {
    toast('密码至少 8 位', true);
    if (input) input.focus();
    return;
  }
  const key = 'password-' + userId;
  if (state.busy.has(key)) return;
  busy(key, true);
  try {
    await api('/v1/admin/users/' + encodeURIComponent(userId) + '/password',
      { method: 'POST', body: JSON.stringify({ password }) });
    if (input) input.value = '';
    toast('密码已重置，现有会话已失效');
  } catch (error) {
    toast(error.message, true);
  } finally {
    busy(key, false);
  }
}

async function deleteDevice(deviceId) {
  if (!confirm('删除设备 ' + deviceId + '？设备证书会立即失效。')) return;
  try {
    await api('/v1/admin/devices/' + encodeURIComponent(deviceId), { method: 'DELETE' });
    toast('设备已删除');
    await reloadAccountViews();
  } catch (error) {
    toast(error.message, true);
  }
}

async function deleteShare(deviceId, userId) {
  if (!confirm('撤销该共享授权？')) return;
  try {
    await api('/v1/admin/shares/' + encodeURIComponent(deviceId) + '/' + encodeURIComponent(userId),
      { method: 'DELETE' });
    toast('共享已撤销');
    await reloadAccountViews();
  } catch (error) {
    toast(error.message, true);
  }
}

// ------------------------------------------------------------------ events

function bindEvents() {
  $('loginForm').addEventListener('submit', event => {
    event.preventDefault();
    const key = $('adminKey').value.trim();
    const remember = $('rememberKey').checked;
    persistKey(key, remember);
    connect(key, false);
  });
  $('logoutBtn').addEventListener('click', logout);
  $('refreshBtn').addEventListener('click', async () => {
    const button = $('refreshBtn');
    button.disabled = true;
    button.textContent = '刷新中…';
    try {
      await refreshAll();
      toast('已刷新');
    } finally {
      button.disabled = false;
      button.textContent = '刷新';
    }
  });

  document.querySelector('.tabs').addEventListener('click', event => {
    const tab = event.target.closest('[data-tab]');
    if (tab) setTab(tab.dataset.tab);
  });

  $('relaySearch').addEventListener('input', event => {
    state.relayQuery = event.target.value;
    renderRelay();
  });
  $('accountSearch').addEventListener('input', event => {
    state.accountQuery = event.target.value;
    state.accountPage = 0;
    renderAccounts();
  });
  $('planFilter').addEventListener('change', event => {
    state.accountPlan = event.target.value;
    state.accountPage = 0;
    renderAccounts();
  });
  $('statusFilter').addEventListener('change', event => {
    state.accountStatus = event.target.value;
    state.accountPage = 0;
    renderAccounts();
  });
  $('accountSort').addEventListener('change', event => {
    state.accountSort = event.target.value;
    state.accountPage = 0;
    renderAccounts();
  });
  $('auditSearch').addEventListener('input', event => {
    state.auditQuery = event.target.value;
    state.auditPage = 0;
    renderAudit();
  });
  $('auditKind').addEventListener('change', event => {
    state.auditKind = event.target.value;
    state.auditPage = 0;
    renderAudit();
  });

  document.querySelectorAll('[data-page]').forEach(button => {
    button.addEventListener('click', event => {
      const dir = Number(event.currentTarget.dataset.dir);
      if (event.currentTarget.dataset.page === 'account') {
        state.accountPage += dir;
        renderAccounts();
      } else {
        state.auditPage += dir;
        renderAudit();
      }
    });
  });

  document.addEventListener('click', event => {
    const closer = event.target.closest('[data-close]');
    if (closer) {
      closeModal();
      return;
    }
    const target = event.target.closest('[data-action]');
    if (!target) return;
    const action = target.dataset.action;
    const id = target.dataset.id || '';
    switch (action) {
      case 'forget-id': forgetId(id); break;
      case 'user-detail': openUserModal(id); break;
      case 'user-plan': setUserPlan(id, target.dataset.plan); break;
      case 'user-status': setUserStatus(id, target.dataset.status); break;
      case 'user-password': resetPassword(id); break;
      case 'device-delete': deleteDevice(id); break;
      case 'share-delete': deleteShare(target.dataset.device, id); break;
    }
  });

  document.addEventListener('keydown', event => {
    if (event.key === 'Escape') closeModal();
  });
}

// ---------------------------------------------------------------- refresh

function startRefresh() {
  stopRefresh();
  state.tick = 0;
  state.timer = setInterval(async () => {
    if (document.hidden) return;
    state.tick++;
    const ok = await loadStatus(true);
    if (!ok) return;
    if (state.status.accountConfigured) {
      if (state.tab === 'overview' || state.tab === 'accounts') {
        if (state.tick % 2 === 0) {
          await loadStats();
          if (!state.modalUser) await loadAccounts();
        }
      }
    }
    if (state.tab === 'audit' && state.tick % 2 === 0) await loadAudit();
  }, REFRESH_MS);
}

function stopRefresh() {
  if (state.timer) {
    clearInterval(state.timer);
    state.timer = null;
  }
}

// ------------------------------------------------------------------- boot

function boot() {
  bindEvents();
  const key = storedKey();
  if (key) {
    let remembered = false;
    try { remembered = !!localStorage.getItem(LOCAL_KEY); } catch (_) {}
    $('adminKey').value = key;
    $('rememberKey').checked = remembered;
    connect(key, true);
  } else {
    $('adminKey').focus();
  }
}

boot();
