import test from 'node:test'
import assert from 'node:assert/strict'
import { emptyFields, fieldsToCorrect, addBody, cameraToSetUp } from '../src/utils/addCamera.js'

const typed = { camera_name: 'Back door', ipv4: '10.0.0.5', rtsp_url: 'rtsp://10.0.0.5/s1', rtsp_username: 'admin', rtsp_password: 'pw' }

test('correcting the camera just added starts from what was typed', () => {
  const fields = fieldsToCorrect({ id: 'a', camera_name: 'Back door' }, { id: 'a', fields: typed })
  assert.deepEqual(fields, typed)
  fields.rtsp_url = 'changed'
  assert.equal(typed.rtsp_url, 'rtsp://10.0.0.5/s1')
})

test('correcting another camera never shows the last one\'s login', () => {
  const camera = { id: 'b', camera_name: 'Garage', ipv4: '10.0.0.6', rtsp_url: 'rtsp://10.0.0.6/s1' }
  const wanted = { ...emptyFields(), camera_name: 'Garage', ipv4: '10.0.0.6', rtsp_url: 'rtsp://10.0.0.6/s1' }
  assert.deepEqual(fieldsToCorrect(camera, { id: 'a', fields: typed }), wanted)
  assert.deepEqual(fieldsToCorrect(camera, null), wanted)
  assert.deepEqual(fieldsToCorrect({ id: 'c' }, null), emptyFields())
})

test('the id goes along only when a camera is corrected', () => {
  assert.deepEqual(addBody(typed, ''), typed)
  assert.deepEqual(addBody(typed, 'a'), { ...typed, camera_id: 'a' })
})

test('the questions are about the camera in the list, or about what was typed', () => {
  const listed = { id: 'a', camera_name: 'Back door', manual: true, extra: 1 }
  assert.equal(cameraToSetUp([{ id: 'x' }, listed], 'a', typed), listed)
  assert.deepEqual(cameraToSetUp([], 'a', typed), { id: 'a', camera_name: 'Back door', ipv4: '10.0.0.5', manual: true })
})
