const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

const source = fs.readFileSync(0, 'utf8');
const parts = { members: 'member', groups: 'group', devices: 'device' };
const rows = Array.from({ length: 101 }, (_, i) => ({
  id: String(i), name: 'name ' + i, email: 'user' + i + '@example.com', role: 'member',
}));
const nodes = new Map();
function node(id) {
  if (!nodes.has(id)) nodes.set(id, { replaceChildren(...children) { this.children = children; } });
  return nodes.get(id);
}

const context = vm.createContext({
  document: {
    getElementById: node,
    createElement: () => ({}),
    querySelectorAll: selector => [node(selector)],
  },
  Option: class { constructor(text, value) { Object.assign(this, { text, value }); } },
  fetch: async path => {
    const url = new URL(path, 'http://test');
    const part = url.pathname.split('/').at(-1);
    const offset = Number(url.searchParams.get('offset'));
    const limit = Number(url.searchParams.get('limit'));
    assert.ok(limit <= 100);
    return { ok: true, json: async () => part === 'orgs' ? { id: 'org', name: 'Test' } :
      part in parts ? rows.slice(offset, offset + limit) : [] };
  },
});

(async () => {
  await vm.runInContext(source, context);
  for (const [part, singular] of Object.entries(parts)) {
    assert.equal(node(part + '-previous').disabled, true);
    await node(part + '-next').onclick();
    await node(part + '-next').onclick();
    assert.equal(node(part + '-page').textContent, 'Page 3');
    assert.equal(node(part + '-next').disabled, true);
    assert.equal(node(part).children.length, 1);
    assert.equal(node('select[name="' + singular + '"]').children[0].value, '100');
    await node(part + '-previous').onclick();
    assert.equal(node(part + '-page').textContent, 'Page 2');
  }
  console.log('Enterprise console lists and selectors reach row 101 for members, groups and devices');
})().catch(error => { console.error(error); process.exitCode = 1; });
