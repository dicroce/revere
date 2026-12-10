import { defineConfig } from 'vite'
import vue from '@vitejs/plugin-vue'

export default defineConfig({
  plugins: [vue()],

  // During development (npm run dev), proxy API calls to the running Revere instance.
  // In production the Vue app is served by Revere itself, so no proxy is needed.
  server: {
    proxy: {
      '/version':          'http://localhost:8088',
      '/cameras':          'http://localhost:8088',
      '/key_frame':        'http://localhost:8088',
      '/contents':         'http://localhost:8088',
      '/motion_events':    'http://localhost:8088',
      '/analytics':        'http://localhost:8088',
      '/jpg':              'http://localhost:8088',
      '/video':            'http://localhost:8088',
      '/webp':             'http://localhost:8088',
      // Video playback (fMP4/MSE)
      '/transcode_fmp4':   'http://localhost:8088',
      // Export flow
      '/export':           'http://localhost:8088',
      '/export_progress':  'http://localhost:8088',
      '/export_download':  'http://localhost:8088',
      // Record flow + auth
      '/auth_status':      'http://localhost:8088',
      '/login':            'http://localhost:8088',
      '/set_password':     'http://localhost:8088',
      '/camera_profiles':  'http://localhost:8088',
      '/measure_camera':   'http://localhost:8088',
      '/measure_progress': 'http://localhost:8088',
      '/measure_result':   'http://localhost:8088',
      '/configure_camera': 'http://localhost:8088',
      '/remove_camera':    'http://localhost:8088',
      '/stop_camera':      'http://localhost:8088',
      '/start_camera':     'http://localhost:8088',
      '/update_camera_properties': 'http://localhost:8088',
      '/forget_camera':    'http://localhost:8088',
      '/add_rtsp_camera':  'http://localhost:8088',
      // Storage operations (Move storage / Change retention)
      '/storage_info':     'http://localhost:8088',
      '/storage_move':     'http://localhost:8088',
      '/storage_change_retention': 'http://localhost:8088',
      '/storage_op':       'http://localhost:8088',
      '/storage_op_cancel': 'http://localhost:8088',
      // System plugins
      '/system_plugins':   'http://localhost:8088',
      '/system_plugin_enabled': 'http://localhost:8088',
    }
  },

  build: {
    outDir: 'dist',
    emptyOutDir: true
  }
})
