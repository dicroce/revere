// Run with: npm test (node's built-in test runner; no extra dependencies).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { eraseBody } from '../src/utils/eraseBody.js'

test('a request that deletes recordings carries the password', () => {
  assert.deepEqual(
    eraseBody({ camera_id: 'c1', delete_files: true }, true, 'hunter22'),
    { camera_id: 'c1', delete_files: true, password: 'hunter22' })
})

test('a request that deletes nothing never carries it', () => {
  assert.deepEqual(eraseBody({ camera_id: 'c1', delete_files: false }, false, 'hunter22'), { camera_id: 'c1', delete_files: false })
  assert.equal('password' in eraseBody({ camera_id: 'c1' }, false, 'hunter22'), false)
})

test('no password typed: none is sent, and the server refuses', () => {
  assert.equal('password' in eraseBody({ camera_id: 'c1' }, true, ''), false)
  assert.equal('password' in eraseBody({ camera_id: 'c1' }, true, undefined), false)
})

test('the fields are copied, not changed', () => {
  const fields = { camera_id: 'c1' }
  const body = eraseBody(fields, true, 'hunter22')
  assert.equal('password' in fields, false)
  assert.notEqual(body, fields)
  assert.notEqual(eraseBody(fields, false, 'x'), fields)
})
