// Run with: npm test (node's built-in test runner; no extra dependencies).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { eraseBody, removeReady, storageReady } from '../src/utils/eraseBody.js'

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

test('Remove Camera: the button needs the password only when the files are deleted', () => {
  assert.equal(removeReady({ busy: false, deleteFiles: false, password: '' }), true)
  assert.equal(removeReady({ busy: false, deleteFiles: true, password: '' }), false)
  assert.equal(removeReady({ busy: false, deleteFiles: true, password: 'hunter22' }), true)
})

test('Remove Camera: nothing is sent twice while a request is out', () => {
  assert.equal(removeReady({ busy: true, deleteFiles: false, password: '' }), false)
  assert.equal(removeReady({ busy: true, deleteFiles: true, password: 'hunter22' }), false)
})

const move = { mode: 'move', starting: false, newDir: '/mnt/video', startFresh: false, deleteConfirmed: false, password: '', byteRate: 0, days: 1 }
const resize = { mode: 'retention', starting: false, newDir: '', startFresh: false, deleteConfirmed: true, password: 'hunter22', byteRate: 250000, days: 7 }

test('Move storage: a plain move needs a folder and no password', () => {
  assert.equal(storageReady(move), true)
  assert.equal(storageReady({ ...move, newDir: '   ' }), false)
  assert.equal(storageReady({ ...move, newDir: undefined }), false)
})

test('Move storage: starting fresh needs the deletion confirmed and the password', () => {
  assert.equal(storageReady({ ...move, startFresh: true }), false)
  assert.equal(storageReady({ ...move, startFresh: true, deleteConfirmed: true }), false)
  assert.equal(storageReady({ ...move, startFresh: true, password: 'hunter22' }), false)
  assert.equal(storageReady({ ...move, startFresh: true, deleteConfirmed: true, password: 'hunter22' }), true)
})

test('Change retention: always needs the deletion confirmed, the password, a bitrate and some days', () => {
  assert.equal(storageReady(resize), true)
  assert.equal(storageReady({ ...resize, deleteConfirmed: false }), false)
  assert.equal(storageReady({ ...resize, password: '' }), false)
  assert.equal(storageReady({ ...resize, byteRate: 0 }), false)
  assert.equal(storageReady({ ...resize, days: 0 }), false)
})

test('the storage dialog sends nothing twice while a request is out', () => {
  assert.equal(storageReady({ ...resize, starting: true }), false)
  assert.equal(storageReady({ ...move, starting: true }), false)
  assert.equal(storageReady({ ...move, startFresh: true, deleteConfirmed: true, password: 'hunter22', starting: true }), false)
})
