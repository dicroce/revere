// Run with: npm test (node's built-in test runner; no extra dependencies).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { entryStatus, entryActions, removeNote, announcement, badgeCount, unavailableText, domainOf, termsNote, restartNote, RESTARTING_TEXT, restartText, restartIsOver, RESTART_STALLED_TEXT } from '../src/utils/pluginStore.js'

const base = { id: 'a', name: 'Alpha', type: 'plugin', state: 'not_installed', installing: false, can_install: true, needs_terms: false, error_kind: '' }
const ids = (entry, entries = [entry], opts) => entryActions(entry, entries, opts).map((a) => a.id)
const labels = (entry, entries = [entry]) => entryActions(entry, entries).map((a) => a.label)

test('not installed: Install, or Accept and install in one step when terms are needed', () => {
  assert.deepEqual(labels(base), ['Install'])
  assert.deepEqual(labels({ ...base, needs_terms: true }), ['Accept and install'])
  assert.equal(entryStatus(base).text, 'Not installed')
})

test('installing shows no buttons; another entry waits and says for whom', () => {
  const installing = { ...base, id: 'b', name: 'Beta', installing: true, can_install: false }
  assert.deepEqual(entryActions(installing, [base, installing]), [])
  assert.equal(entryStatus(installing).text, 'Installing…')
  assert.deepEqual(ids(base, [base, installing]), [])
  assert.equal(entryStatus(base, [base, installing]).text, 'Waiting for Beta to finish')
})

test('a failed install says why in plain words and offers Try again', () => {
  const failed = { ...base, error_kind: 'download_failed', error_text: "Couldn't download" }
  assert.equal(entryStatus(failed).text, "Couldn't download")
  assert.equal(entryStatus(failed).tone, 'error')
  assert.deepEqual(labels(failed), ['Try again'])
})

test('installed: its version, Remove, and Settings only when something can open them', () => {
  const installed = { ...base, state: 'installed', installed_version: '0.0.41', can_install: false, can_remove: true }
  assert.equal(entryStatus(installed).text, 'Installed 0.0.41')
  assert.deepEqual(ids(installed), ['remove'])
  assert.deepEqual(ids(installed, [installed], { canOpenSettings: true }), ['settings', 'remove'])
})

test('needs an update: not running, to which release, and what it waits on', () => {
  const needs = { ...base, state: 'needs_update', can_install: false, can_update: true, can_remove: true }
  assert.equal(entryStatus(needs, [needs], '0.0.42').text, 'Not running: needs an update to 0.0.42')
  assert.deepEqual(labels(needs), ['Update', 'Remove'])
  const terms = { ...needs, needs_terms: true, update_blocked: 'terms' }
  assert.equal(entryStatus(terms).text, 'Not running: needs an update (the terms changed)')
  assert.deepEqual(labels(terms), ['Accept and update', 'Remove'])
  assert.equal(entryStatus({ ...needs, update_blocked: 'more' }).text, 'Not running: needs an update (the new version asks for more)')
})

test('failed its check: Reinstall; removal pending: Undo and Restart now', () => {
  const failed = { ...base, state: 'failed_check', can_install: true }
  assert.deepEqual(labels(failed), ['Reinstall'])
  const pending = { ...base, state: 'removal_pending', can_install: false, can_undo: true }
  assert.equal(entryStatus(pending).text, 'Removed when Revere restarts')
  assert.deepEqual(labels(pending), ['Undo', 'Restart now'])
})

test('a link entry opens a site and names its domain', () => {
  const link = { id: 'ha', name: 'Home Assistant', type: 'link', url: 'https://www.home-assistant.io/x', state: 'link' }
  assert.deepEqual(labels(link), ['Open site'])
  assert.equal(entryStatus(link).text, 'Opens www.home-assistant.io')
  assert.equal(domainOf('not a url'), '')
})

test('Remove says what happens to settings', () => {
  assert.match(removeNote({ removes_settings: true }), /deletes its settings and saved passwords/)
  assert.match(removeNote({ removes_settings: false }), /settings are kept/)
})

test('announcements: the end of an install, a removal, an undo; nothing for no change', () => {
  const before = [{ ...base, installing: true }]
  assert.equal(announcement(before, [{ ...base, state: 'installed', installed_version: '1.3' }]), 'Installed Alpha 1.3')
  assert.equal(announcement(before, [{ ...base, error_kind: 'check_failed', error_text: 'Didn\'t pass verification' }]), "Alpha: Didn't pass verification")
  assert.equal(announcement([{ ...base, state: 'installed' }], [{ ...base, state: 'removal_pending' }]), 'Alpha will be removed when Revere restarts')
  assert.equal(announcement([{ ...base, state: 'removal_pending' }], [{ ...base, state: 'installed' }]), 'Removal of Alpha undone')
  assert.equal(announcement([base], [base]), '')
  assert.equal(announcement(null, [base]), '')
})

test('the badge counts what is not running; the unavailable words are the server\'s', () => {
  assert.equal(badgeCount({ not_running: ['a', 'b'] }), 2)
  assert.equal(badgeCount(null), 0)
  assert.equal(badgeCount({}), 0)
  assert.equal(unavailableText({ unavailable_text: "Couldn't reach the plugin list." }), "Couldn't reach the plugin list.")
  assert.equal(unavailableText({}), "Plugins aren't available right now.")
})

test('Restart now is offered only where this run can restart itself', () => {
  const pending = { ...base, state: 'removal_pending', can_install: false, can_undo: true }
  assert.deepEqual(entryActions(pending, [pending], { canRestart: true }).map((a) => a.label), ['Undo', 'Restart now'])
  assert.deepEqual(entryActions(pending, [pending], { canRestart: false }).map((a) => a.label), ['Undo'])
  assert.equal(restartNote(true), 'A removal is waiting for Revere to restart.')
  assert.match(restartNote(false), /Restart Revere yourself/)
  assert.match(RESTARTING_TEXT, /reconnects when Revere is back/)
})

test('the terms line: what installing agrees to, but for an update only that they changed', () => {
  assert.equal(termsNote({ ...base, needs_terms: true, can_install: true, terms_version: 2 }), 'By installing it you agree to its terms (version 2).')
  assert.equal(termsNote({ ...base, needs_terms: true, can_install: false, can_update: true, terms_version: 3 }), 'The terms changed (version 3).')
  assert.equal(termsNote({ ...base, needs_terms: false, can_install: true }), '')
})

test('a restart: the page says so, says when it takes too long, and knows when Revere is back', () => {
  assert.equal(restartText(0), RESTARTING_TEXT)
  assert.equal(restartText(59_999), RESTARTING_TEXT)
  assert.equal(restartText(60_000), RESTART_STALLED_TEXT)
  // Back: it answered after going away; or answers with the removal no longer waiting (a restart too quick to see go).
  assert.equal(restartIsOver(true, { restart_needed: true }), true)
  assert.equal(restartIsOver(false, { restart_needed: false }), true)
  assert.equal(restartIsOver(false, { restart_needed: true }), false)   // still the old one answering
  assert.equal(restartIsOver(false, null), false)
})
