// Run with: npm test (node's built-in test runner; no extra dependencies).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { authMode, setupCodeAsk, CLAIM_URL } from '../src/utils/authMode.js'

test('an appliance with no password shows the not-set-up page', () => {
  assert.equal(authMode({ password_set: false, appliance: true, local: false }), 'not_set_up')
  // Even on the box itself: the password comes from the cloud, not a form.
  assert.equal(authMode({ password_set: false, appliance: true, local: true }), 'not_set_up')
})

test('an appliance with a password signs in', () => {
  assert.equal(authMode({ password_set: true, appliance: true, local: false }), 'login')
})

test('normal installs are unchanged', () => {
  assert.equal(authMode({ password_set: false, appliance: false, local: true }), 'create')
  assert.equal(authMode({ password_set: true, appliance: false, local: true }), 'login')
  // Older Revere: no appliance field.
  assert.equal(authMode({ password_set: false }), 'create')
  assert.equal(authMode({ password_set: true }), 'login')
})

test('an unreadable status falls back to sign-in', () => {
  assert.equal(authMode(null), 'login')
  assert.equal(authMode({}), 'login')
})

test('the claim link', () => {
  assert.equal(CLAIM_URL, 'https://app.revere.video/claim')
})

test('first run on a normal install asks for the setup code, and says where it is when Revere tells', () => {
  assert.deepEqual(setupCodeAsk({ password_set: false, appliance: false, local: true, setup_code: true, setup_code_file: '/var/lib/revere/setup_code' }),
    { ask: true, file: '/var/lib/revere/setup_code' })
  // From another machine Revere doesn't say where.
  assert.deepEqual(setupCodeAsk({ password_set: false, appliance: false, local: false, setup_code: true }), { ask: true, file: '' })
  assert.deepEqual(setupCodeAsk({ password_set: false, setup_code: true, setup_code_file: 42 }), { ask: true, file: '' })
})

test('no setup code once a password is set, on an appliance, or from an older Revere', () => {
  assert.deepEqual(setupCodeAsk({ password_set: true, setup_code: true, setup_code_file: '/x' }), { ask: false, file: '' })
  assert.deepEqual(setupCodeAsk({ password_set: false, appliance: true, setup_code: true, setup_code_file: '/x' }), { ask: false, file: '' })
  assert.deepEqual(setupCodeAsk({ password_set: false, appliance: false, local: true }), { ask: false, file: '' })
  assert.deepEqual(setupCodeAsk({ password_set: false, setup_code: 'yes' }), { ask: false, file: '' })
  assert.deepEqual(setupCodeAsk(null), { ask: false, file: '' })
  assert.deepEqual(setupCodeAsk(undefined), { ask: false, file: '' })
})
