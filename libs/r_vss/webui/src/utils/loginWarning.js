// What the camera list says when a camera's stream login crosses the network unencrypted.
//
// /cameras gives "rtsp_login" once the camera has answered: the logins its stream offers, and "unencrypted" with a
// "message" when Basic is the best of them. Null before that, and absent on an older revere: nothing is said.
export function loginWarning(camera) {
  const login = camera && camera.rtsp_login
  if (!login || login.unencrypted !== true) return ''
  return typeof login.message === 'string' && login.message ? login.message : 'This camera only offers an unencrypted login.'
}
