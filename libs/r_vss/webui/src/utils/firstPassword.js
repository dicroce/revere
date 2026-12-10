// The first-run password form's rules, kept here so they can be tested without a browser.

// The body of POST /set_password: the new password, and the current one or the setup code when given.
export function setPasswordBody(newPassword, currentPassword, setupCode) {
  const body = { new_password: newPassword }
  if (currentPassword) body.current_password = currentPassword
  if (setupCode) body.setup_code = setupCode
  return body
}

// The setup code to send: what was typed, without the spaces around it, when Revere asks for one.
export function setupCodeToSend(askCode, typed) {
  if (!askCode) return undefined
  const code = (typed ?? '').trim()
  return code || undefined
}

// Whether the form can be sent: a password, typed the same twice, and the setup code when Revere asks for one.
export function canCreatePassword({ password, confirm, setupCode, askCode }) {
  return (password ?? '').length > 0 && password === confirm && (!askCode || setupCodeToSend(true, setupCode) !== undefined)
}
