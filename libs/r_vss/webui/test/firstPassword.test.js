// Run with: npm test (node's built-in test runner; no extra dependencies).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { setPasswordBody, setupCodeToSend, canCreatePassword } from '../src/utils/firstPassword.js'
import { firstPasswordElsewhere } from '../src/utils/authMode.js'

test('the first password is sent with the setup code', () => {
  assert.deepEqual(setPasswordBody('pw', undefined, 'K7QM-X2PR-9DTF'), { new_password: 'pw', setup_code: 'K7QM-X2PR-9DTF' })
  assert.deepEqual(setPasswordBody('pw', 'old', undefined), { new_password: 'pw', current_password: 'old' })
  assert.deepEqual(setPasswordBody('pw'), { new_password: 'pw' })
})

test('the setup code is sent without the spaces around it, and only when asked for', () => {
  assert.equal(setupCodeToSend(true, '  k7qm x2pr 9dtf \n'), 'k7qm x2pr 9dtf')
  assert.equal(setupCodeToSend(true, '   '), undefined)
  assert.equal(setupCodeToSend(true, undefined), undefined)
  assert.equal(setupCodeToSend(false, 'K7QM-X2PR-9DTF'), undefined)
})

test('the form is sent only with a password typed twice the same, and the code when asked for', () => {
  const ok = { password: 'pw', confirm: 'pw', setupCode: ' K7QM ', askCode: true }
  assert.equal(canCreatePassword(ok), true)
  assert.equal(canCreatePassword({ ...ok, setupCode: '  ' }), false)
  assert.equal(canCreatePassword({ ...ok, confirm: 'px' }), false)
  assert.equal(canCreatePassword({ ...ok, password: '', confirm: '' }), false)
  assert.equal(canCreatePassword({ ...ok, setupCode: '', askCode: false }), true)
})

test('a browser on another computer is sent to the Revere computer for the first password', () => {
  assert.equal(firstPasswordElsewhere({ password_set: false, appliance: false, local: false, setup_code: true }), true)
  assert.equal(firstPasswordElsewhere({ password_set: false, appliance: false, local: true, setup_code: true }), false)
  // An older Revere that doesn't say where the browser is: the form, as before.
  assert.equal(firstPasswordElsewhere({ password_set: false }), false)
  // Once a password is set, or on an appliance (set up from the app): not this screen.
  assert.equal(firstPasswordElsewhere({ password_set: true, local: false }), false)
  assert.equal(firstPasswordElsewhere({ password_set: false, appliance: true, local: false }), false)
  assert.equal(firstPasswordElsewhere(null), false)
})
