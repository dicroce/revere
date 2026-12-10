// Run with: npm test (node's built-in test runner; no extra dependencies).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { loginWarning } from '../src/utils/loginWarning.js'

test('a camera whose login is unencrypted shows the recorder\'s message', () => {
  const words = 'This camera only offers an unencrypted login, so its password can be read on your network. Turn on Digest authentication.'
  assert.equal(loginWarning({ rtsp_login: { schemes: ['basic'], unencrypted: true, message: words } }), words)
  assert.equal(loginWarning({ rtsp_login: { schemes: ['basic'], unencrypted: true, message: 'Other words.' } }), 'Other words.')
})

test('the words are the recorder\'s alone: with none, nothing is shown', () => {
  assert.equal(loginWarning({ rtsp_login: { schemes: ['basic'], unencrypted: true } }), '')
  assert.equal(loginWarning({ rtsp_login: { schemes: ['basic'], unencrypted: true, message: '' } }), '')
  assert.equal(loginWarning({ rtsp_login: { schemes: ['basic'], unencrypted: true, message: 7 } }), '')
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
