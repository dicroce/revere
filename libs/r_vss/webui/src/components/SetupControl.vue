<template>
  <!-- One setting's control, by its type (utils/pluginSetup.js). It holds what is being typed or picked; the parent sends it. -->
  <label v-if="setting.type === 'switch'" class="check">
    <input type="checkbox" :checked="modelValue === true" :disabled="disabled" @change="emit('update:modelValue', $event.target.checked)" />
    <span>{{ setting.name }}</span>
  </label>

  <div v-else-if="setting.type === 'choice' && !setting.multiple" class="radios" role="radiogroup" :aria-label="setting.name">
    <label v-for="o in options" :key="o.value" class="radio" :class="{ picked: o.value === modelValue }">
      <input type="radio" :name="radioName" :value="o.value" :checked="o.value === modelValue" :disabled="disabled"
             @change="emit('update:modelValue', o.value)" />
      <span class="option">
        <span class="option-name">{{ o.name }}</span>
        <span v-if="o.subtitle" class="option-sub">{{ o.subtitle }}</span>
        <span v-if="o.cost" class="option-cost" :class="{ warn: o.warn }">{{ o.cost }}</span>
      </span>
    </label>
    <p v-if="!options.length" class="muted">Nothing to pick from right now.</p>
  </div>

  <div v-else-if="setting.type === 'choice'" class="checks">
    <label v-for="o in options" :key="o.value" class="check">
      <input type="checkbox" :checked="picked(o.value)" :disabled="disabled" @change="toggle(o.value, $event.target.checked)" />
      <span>{{ o.name }}<span v-if="o.subtitle" class="option-sub"> {{ o.subtitle }}</span></span>
    </label>
    <p v-if="!options.length" class="muted">Nothing to pick from right now.</p>
  </div>

  <input v-else-if="setting.type === 'number'" class="field" type="number" :value="modelValue ?? ''" :disabled="disabled"
         :min="setting.min" :max="setting.max" :step="setting.step ?? 'any'" :aria-label="setting.name"
         @input="emit('update:modelValue', $event.target.value)" />

  <!-- A secret is never shown: the field starts empty, whatever is set. -->
  <input v-else-if="setting.type === 'secret'" class="field" type="password" autocomplete="new-password" :value="modelValue ?? ''"
         :disabled="disabled" :placeholder="secretPlaceholder" :aria-label="setting.name"
         @input="emit('update:modelValue', $event.target.value)" />

  <input v-else-if="setting.type === 'text'" class="field" type="text" :value="modelValue ?? ''" :disabled="disabled"
         :maxlength="setting.max ?? 256" :placeholder="textPlaceholder" :aria-label="setting.name" spellcheck="false"
         @input="emit('update:modelValue', $event.target.value)" />
</template>

<script setup>
import { computed } from 'vue'

const props = defineProps({
  setting: { type: Object, required: true },
  modelValue: { default: undefined },
  options: { type: Array, default: () => [] },
  disabled: { type: Boolean, default: false },
  // Unique among the page's radio groups, so two cameras' choices don't share one.
  radioName: { type: String, default: '' },
  secretPlaceholder: { type: String, default: 'Enter a new value' },
})
const emit = defineEmits(['update:modelValue'])

const textPlaceholder = computed(() => ({ url: 'scheme://host:port', host: 'Name or IP address', address: 'Host and port' })[props.setting.format] || '')

function picked(value) {
  return Array.isArray(props.modelValue) && props.modelValue.includes(value)
}

function toggle(value, on) {
  const now = Array.isArray(props.modelValue) ? props.modelValue.filter((v) => v !== value) : []
  emit('update:modelValue', on ? [...now, value] : now)
}
</script>

<style scoped>
.check { display: flex; align-items: center; gap: 0.45rem; cursor: pointer; }
.checks { display: flex; flex-direction: column; gap: 0.3rem; }
.radios { display: flex; flex-direction: column; gap: 0.25rem; }
.radio { display: flex; gap: 0.5rem; align-items: flex-start; padding: 0.3rem 0.45rem; border-radius: 4px; cursor: pointer; }
.radio.picked { background: #24303f; }
.radio input { margin-top: 0.2rem; }
.option { display: flex; flex-direction: column; }
.option-name { color: #ddd; }
.option-sub { color: #999; font-size: 0.8rem; }
.option-cost { color: #999; font-size: 0.8rem; }
.option-cost.warn { color: #e0a83a; }
.field {
  background: #151515;
  border: 1px solid #3a3a3a;
  border-radius: 4px;
  color: #ddd;
  padding: 0.35rem 0.5rem;
  font-size: 0.85rem;
  min-width: 0;
  width: 100%;
  max-width: 24rem;
}
.field:focus-visible { outline: 2px solid #4a9eff; outline-offset: 1px; }
.muted { color: #888; font-size: 0.8rem; }
</style>
