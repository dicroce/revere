import test from 'node:test'
import assert from 'node:assert/strict'
import { canCancelStorage } from '../src/utils/storageCancel.js'

test('while Revere waits for the recording to finish, every operation can be cancelled', () => {
  for (const op of [{ mode: 'move', startFresh: false }, { mode: 'move', startFresh: true }, { mode: 'retention', startFresh: false }])
    assert.equal(canCancelStorage({ ...op, waiting: true }), true)
})

test('after that only a move can: the others are deleting the recordings', () => {
  assert.equal(canCancelStorage({ mode: 'move', startFresh: false, waiting: false }), true)
  assert.equal(canCancelStorage({ mode: 'move', startFresh: true, waiting: false }), false)
  assert.equal(canCancelStorage({ mode: 'retention', startFresh: false, waiting: false }), false)
  // Before the recorder's first answer.
  assert.equal(canCancelStorage({ mode: 'retention', startFresh: false, waiting: undefined }), false)
})
