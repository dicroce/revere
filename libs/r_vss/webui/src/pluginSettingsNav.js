// Opening a plugin's settings from elsewhere on the page (the Plugins tab's Settings): the Manage tab's plugin list
// opens that plugin's settings and scrolls to them. openPluginSettings is the one way in.
import { ref } from 'vue'

export const settingsTarget = ref(null)   // { name, at }: a new object each time, so the same plugin opens again

export function openPluginSettings(name) {
  settingsTarget.value = { name, at: Date.now() }
}
