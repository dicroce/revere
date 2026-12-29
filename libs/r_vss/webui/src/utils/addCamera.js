// Adding a camera by its address: what the form holds, and what follows it.

export function emptyFields() {
  return { camera_name: '', ipv4: '', rtsp_url: '', rtsp_username: '', rtsp_password: '' }
}

// The form again, to correct a camera's address. What was typed is still there when this camera was the last one added;
// otherwise only what the camera list knows is (never its login).
export function fieldsToCorrect(camera, lastAdded) {
  if (lastAdded && lastAdded.id === camera.id) return { ...lastAdded.fields }
  return { ...emptyFields(), camera_name: camera.camera_name || '', ipv4: camera.ipv4 || '', rtsp_url: camera.rtsp_url || '' }
}

// What to send: a camera being corrected goes with its id, so its wrong address isn't left behind.
export function addBody(fields, correctingId) {
  return correctingId ? { ...fields, camera_id: correctingId } : { ...fields }
}

// The camera the setup questions are about, once it is added. The list has it by then; if it doesn't (it was read too
// early, say), what was typed is enough to go on with.
export function cameraToSetUp(cameras, id, fields) {
  return cameras.find((c) => c.id === id) || { id, camera_name: fields.camera_name, ipv4: fields.ipv4, manual: true }
}
