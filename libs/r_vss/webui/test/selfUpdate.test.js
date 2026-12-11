// Run with: npm test (node's built-in test runner; no extra dependencies).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { selfUpdateBanner, selfUpdatePollMs, safeUrl } from '../src/utils/selfUpdate.js'

const base = {
  enabled: true, kind: 'appimage', running: '0.0.58', state: 'available', version: '0.0.60',
  notes_url: 'https://example.com/notes/0.0.60', can_install: true, manual: '', detail: '', checking: false,
  checked_at_ms: 1, skipped: '', installing: false, install_error: '', restart_needed: false, can_restart: true,
}
const ids = (b) => b.actions.map((a) => a.id)

test('nothing when the switch is off, up to date, or not yet checked', () => {
  assert.equal(selfUpdateBanner(null), null)
  assert.equal(selfUpdateBanner({ enabled: false }), null)
  assert.equal(selfUpdateBanner({ ...base, state: 'up_to_date', version: '' }), null)
  assert.equal(selfUpdateBanner({ ...base, state: 'off', version: '' }), null)
  assert.equal(selfUpdateBanner({ ...base, state: 'failed', version: '', detail: 'feed down' }), null)
})

test('an AppImage is offered the install, a skip and Not now', () => {
  const b = selfUpdateBanner(base)
  assert.equal(b.text, 'Revere 0.0.60 is out.')
  assert.deepEqual(ids(b), ['install', 'skip', 'later'])
  assert.equal(b.notesUrl, 'https://example.com/notes/0.0.60')
})

test('a kind that updates by hand is told what to do, with no Install', () => {
  const b = selfUpdateBanner({ ...base, kind: 'service', can_install: false, manual: 'Run: sudo apt install --only-upgrade revere' })
  assert.equal(b.text, 'Revere 0.0.60 is out. Run: sudo apt install --only-upgrade revere')
  assert.deepEqual(ids(b), ['skip', 'later'])
})

test('Not now hides that version only', () => {
  assert.equal(selfUpdateBanner(base, '0.0.60'), null)
  assert.notEqual(selfUpdateBanner(base, '0.0.59'), null)
})

test('installing, a failed install, and a restart to finish', () => {
  const installing = selfUpdateBanner({ ...base, installing: true })
  assert.equal(installing.text, 'Downloading Revere 0.0.60…')
  assert.deepEqual(ids(installing), [])

  const failed = selfUpdateBanner({ ...base, install_error: 'the download failed its check' })
  assert.equal(failed.tone, 'danger')
  assert.deepEqual(ids(failed), ['install', 'later'])
  // A failed install is shown even after Not now was chosen for the offer.
  assert.notEqual(selfUpdateBanner({ ...base, install_error: 'x' }, '0.0.60'), null)

  const restart = selfUpdateBanner({ ...base, restart_needed: true })
  assert.deepEqual(ids(restart), ['restart'])
  const service = selfUpdateBanner({ ...base, restart_needed: true, can_restart: false })
  assert.deepEqual(ids(service), [])
  assert.match(service.text, /from its service/)
})

test('a rollback is told once, then a newer offer shows', () => {
  const u = { ...base, version: '0.0.61', rolled_back: '0.0.60', rolled_back_detail: "Revere 0.0.60 didn't start properly, so 0.0.58 is back." }
  const b = selfUpdateBanner(u)
  assert.equal(b.tone, 'danger')
  assert.equal(b.text, "Revere 0.0.60 didn't start properly, so 0.0.58 is back.")
  assert.deepEqual(ids(b), ['later'])
  assert.equal(b.dismissKey, 'rolled_back:0.0.60')
  const next = selfUpdateBanner(u, 'rolled_back:0.0.60')
  assert.equal(next.text, 'Revere 0.0.61 is out.')
  assert.equal(next.dismissKey, '0.0.61')
  // Nothing newer: nothing after the notice.
  assert.equal(selfUpdateBanner({ ...u, state: 'up_to_date', version: '' }, 'rolled_back:0.0.60'), null)
})

test('looks again quickly while busy, otherwise once a minute', () => {
  assert.equal(selfUpdatePollMs({ enabled: false }), 0)
  assert.equal(selfUpdatePollMs(base), 60000)
  assert.equal(selfUpdatePollMs({ ...base, installing: true }), 2000)
  assert.equal(selfUpdatePollMs({ ...base, checking: true }), 2000)
})

test('only http(s) release-notes links', () => {
  assert.equal(safeUrl('javascript:alert(1)'), undefined)
  assert.equal(selfUpdateBanner({ ...base, notes_url: 'javascript:alert(1)' }).notesUrl, undefined)
  assert.equal(safeUrl('https://example.com'), 'https://example.com')
})
