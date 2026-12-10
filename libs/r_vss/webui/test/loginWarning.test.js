// Run with: npm test (node's built-in test runner; no extra dependencies).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { loginWarning } from '../src/utils/loginWarning.js'

test('a camera whose login is unencrypted shows the recorder\'s message', () => {
  const camera = { rtsp_login: { schemes: ['basic'], unencrypted: true, message: 'This camera only offers an unencrypted login.' } }
  assert.equal(loginWarning(camera), 'This camera only offers an unencrypted login.')
  assert.equal(loginWarning({ rtsp_login: { schemes: ['basic'], unencrypted: true, message: 'Other words.' } }), 'Other words.')
})

test('an unencrypted login with no message still says so', () => {
  assert.equal(loginWarning({ rtsp_login: { schemes: ['basic'], unencrypted: true } }), 'This camera only offers an unencrypted login.')
  assert.equal(loginWarning({ rtsp_login: { schemes: ['basic'], unencrypted: true, message: '' } }), 'This camera only offers an unencrypted login.')
})

test('a camera that offers Digest, or needs no login, shows nothing', () => {
  assert.equal(loginWarning({ rtsp_login: { schemes: ['digest', 'basic'], unencrypted: false, message: '' } }), '')
  assert.equal(loginWarning({ rtsp_login: { schemes: [], unencrypted: false, message: '' } }), '')
})

test('nothing is said before the camera has answered, or by an older revere', () => {
  assert.equal(loginWarning({ rtsp_login: null }), '')
  assert.equal(loginWarning({}), '')
  assert.equal(loginWarning(null), '')
  // Only true is a warning: not a truthy string.
  assert.equal(loginWarning({ rtsp_login: { unencrypted: 'no', message: 'x' } }), '')
})
