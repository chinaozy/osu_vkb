(() => {
  'use strict';

  const MAGIC = 0x564B;
  const MSG_KEY_STATE = 0x01;
  const MSG_PING = 0x02;
  const MSG_PONG = 0x03;
  const MSG_RELEASE_ALL = 0x04;

  const KEY_NONE = 0;
  const KEY_K1 = 1;
  const KEY_K2 = 2;

  class OsuStateMachine {
    constructor() {
      this.k1Ptr = null;
      this.k2Ptr = null;
      this.lastKey = KEY_K2; // First tap triggers K1 (Z)
      this.debounceUs = 0;
      this.k1LastChangeUs = 0;
      this.k2LastChangeUs = 0;
    }

    get mask() {
      return (this.k1Ptr !== null ? 1 : 0) | (this.k2Ptr !== null ? 2 : 0);
    }

    onPointerDown(pointerId, nowUs) {
      if (this.k1Ptr === pointerId || this.k2Ptr === pointerId) {
        return false;
      }

      let target = KEY_NONE;
      if (this.k1Ptr === null && this.k2Ptr === null) {
        target = this.lastKey === KEY_K1 ? KEY_K2 : KEY_K1;
      } else if (this.k1Ptr === null) {
        target = KEY_K1;
      } else if (this.k2Ptr === null) {
        target = KEY_K2;
      } else {
        // Strictly ignore 3rd+ finger
        return false;
      }

      if (this.debounceUs > 0) {
        const lastUs = target === KEY_K1 ? this.k1LastChangeUs : this.k2LastChangeUs;
        if (lastUs > 0 && (nowUs - lastUs) < this.debounceUs) {
          return false;
        }
      }

      if (target === KEY_K1) {
        this.k1Ptr = pointerId;
        this.k1LastChangeUs = nowUs;
      } else {
        this.k2Ptr = pointerId;
        this.k2LastChangeUs = nowUs;
      }
      this.lastKey = target;
      return true;
    }

    onPointerUp(pointerId, nowUs) {
      if (this.k1Ptr === pointerId) {
        this.k1Ptr = null;
        this.k1LastChangeUs = nowUs;
        return true;
      }
      if (this.k2Ptr === pointerId) {
        this.k2Ptr = null;
        this.k2LastChangeUs = nowUs;
        return true;
      }
      return false;
    }

    reset() {
      const changed = this.k1Ptr !== null || this.k2Ptr !== null;
      this.k1Ptr = null;
      this.k2Ptr = null;
      return changed;
    }
  }

  const sm = new OsuStateMachine();
  const txBuf = new ArrayBuffer(12);
  const txView = new DataView(txBuf);
  let seq = 0;
  let ws = null;
  let reconnectTimer = null;
  let pingTimer = null;
  let rttMs = null;
  let totalKeyPresses = 0;
  let drawerOpen = false;
  let visualFeedbackEnabled = true;
  let wakeLock = null;
  const tapTimestamps = [];

  const padEl = document.getElementById('touch-pad');
  const visualEl = document.getElementById('visual-feedback');
  const glowK1 = document.getElementById('glow-k1');
  const glowK2 = document.getElementById('glow-k2');
  const indK1 = document.getElementById('ind-k1');
  const indK2 = document.getElementById('ind-k2');
  const connDot = document.getElementById('conn-dot');
  const connText = document.getElementById('conn-text');
  const rttText = document.getElementById('rtt-text');
  const kpsText = document.getElementById('kps-text');
  const settingsTrigger = document.getElementById('settings-trigger');
  const settingsDrawer = document.getElementById('settings-drawer');
  const wsUrlInput = document.getElementById('ws-url-input');
  const debounceInput = document.getElementById('debounce-input');
  const feedbackToggle = document.getElementById('feedback-toggle');
  const wakelockToggle = document.getElementById('wakelock-toggle');

  function defaultWsUrl() {
    const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
    return `${proto}//${location.host}/ws`;
  }

  function nowUs32() {
    return (Math.round(performance.now() * 1000) >>> 0);
  }

  function nowUsFloat() {
    return performance.now() * 1000;
  }

  function sendFrame(msgType, mask) {
    if (!ws || ws.readyState !== WebSocket.OPEN) return;
    seq = (seq + 1) >>> 0;
    txView.setUint16(0, MAGIC, true);
    txView.setUint8(2, msgType);
    txView.setUint8(3, mask & 0x03);
    txView.setUint32(4, seq, true);
    txView.setUint32(8, nowUs32(), true);
    ws.send(txBuf);
  }

  function updateVisuals(mask) {
    if (!visualFeedbackEnabled) return;
    const k1 = (mask & 1) !== 0;
    const k2 = (mask & 2) !== 0;
    glowK1.classList.toggle('active', k1);
    glowK2.classList.toggle('active', k2);
    indK1.classList.toggle('active', k1);
    indK2.classList.toggle('active', k2);
  }

  function setConnStatus(state) {
    connDot.classList.remove('connected', 'disconnected');
    if (state === 'connected') {
      connDot.classList.add('connected');
      connText.textContent = 'WS CONNECTED';
    } else if (state === 'disconnected') {
      connDot.classList.add('disconnected');
      connText.textContent = 'DISCONNECTED';
    } else {
      connText.textContent = 'CONNECTING';
    }
  }

  function connectWs(url) {
    if (reconnectTimer) {
      clearTimeout(reconnectTimer);
      reconnectTimer = null;
    }
    if (ws) {
      try { ws.close(); } catch (_) {}
      ws = null;
    }

    setConnStatus('connecting');
    try {
      ws = new WebSocket(url);
    } catch (_) {
      setConnStatus('disconnected');
      reconnectTimer = setTimeout(() => connectWs(wsUrlInput.value.trim()), 1500);
      return;
    }
    ws.binaryType = 'arraybuffer';

    ws.onopen = () => {
      setConnStatus('connected');
      sendFrame(MSG_PING, sm.mask);
      if (pingTimer) clearInterval(pingTimer);
      pingTimer = setInterval(() => {
        if (ws && ws.readyState === WebSocket.OPEN) {
          sendFrame(MSG_PING, sm.mask);
        }
      }, 1000);
    };

    ws.onmessage = (ev) => {
      if (!(ev.data instanceof ArrayBuffer) || ev.data.byteLength < 12) return;
      const view = new DataView(ev.data);
      if (view.getUint16(0, true) !== MAGIC) return;
      if (view.getUint8(2) === MSG_PONG) {
        const sentUs = view.getUint32(8, true);
        const now = nowUs32();
        const diffUs = (now - sentUs) >>> 0;
        if (diffUs < 5_000_000) {
          rttMs = diffUs / 1000;
          rttText.textContent = `RTT ${rttMs.toFixed(1)} ms`;
        }
      }
    };

    ws.onclose = () => {
      setConnStatus('disconnected');
      if (pingTimer) {
        clearInterval(pingTimer);
        pingTimer = null;
      }
      releaseAll(false);
      reconnectTimer = setTimeout(() => connectWs(wsUrlInput.value.trim()), 1200);
    };

    ws.onerror = () => {
      setConnStatus('disconnected');
    };
  }

  function releaseAll(notifyServer = true) {
    const hadKeys = sm.reset();
    updateVisuals(0);
    if (notifyServer && (hadKeys || (ws && ws.readyState === WebSocket.OPEN))) {
      sendFrame(MSG_RELEASE_ALL, 0);
    }
  }

  function recordKeyDown() {
    totalKeyPresses += 1;
    tapTimestamps.push(performance.now());
  }

  // KPS refresh loop (only updates text when changed)
  let lastKpsShown = -1;
  setInterval(() => {
    const cutoff = performance.now() - 1000;
    while (tapTimestamps.length > 0 && tapTimestamps[0] < cutoff) {
      tapTimestamps.shift();
    }
    const kps = tapTimestamps.length;
    if (kps !== lastKpsShown) {
      lastKpsShown = kps;
      kpsText.textContent = `${kps} KPS`;
    }
  }, 100);

  // Fullscreen Pointer Events handler
  padEl.addEventListener('pointerdown', (e) => {
    if (drawerOpen) return;
    if (e.target === settingsTrigger || settingsTrigger.contains(e.target)) return;
    e.preventDefault();
    try { padEl.setPointerCapture(e.pointerId); } catch (_) {}
    const prevMask = sm.mask;
    if (sm.onPointerDown(e.pointerId, nowUsFloat())) {
      const nextMask = sm.mask;
      if (nextMask !== prevMask) {
        sendFrame(MSG_KEY_STATE, nextMask);
        recordKeyDown();
        updateVisuals(nextMask);
      }
    }
  }, { passive: false });

  function handlePointerEnd(e) {
    if (sm.onPointerUp(e.pointerId, nowUsFloat())) {
      const nextMask = sm.mask;
      sendFrame(MSG_KEY_STATE, nextMask);
      updateVisuals(nextMask);
    }
  }

  padEl.addEventListener('pointerup', handlePointerEnd, { passive: false });
  padEl.addEventListener('pointercancel', handlePointerEnd, { passive: false });
  padEl.addEventListener('contextmenu', (e) => e.preventDefault());

  // Long-press (600ms) corner icon to open settings drawer
  let holdTimer = null;
  let holdPointerId = null;

  function cancelHold() {
    if (holdTimer) {
      clearTimeout(holdTimer);
      holdTimer = null;
    }
    holdPointerId = null;
    settingsTrigger.classList.remove('holding');
  }

  settingsTrigger.addEventListener('pointerdown', (e) => {
    e.stopPropagation();
    e.preventDefault();
    holdPointerId = e.pointerId;
    settingsTrigger.classList.add('holding');
    holdTimer = setTimeout(() => {
      cancelHold();
      openSettings();
    }, 600);
  });

  settingsTrigger.addEventListener('pointerup', (e) => {
    if (e.pointerId === holdPointerId) cancelHold();
  });
  settingsTrigger.addEventListener('pointercancel', (e) => {
    if (e.pointerId === holdPointerId) cancelHold();
  });

  function openSettings() {
    drawerOpen = true;
    releaseAll(true);
    settingsDrawer.classList.remove('hidden');
  }

  function closeSettings() {
    drawerOpen = false;
    settingsDrawer.classList.add('hidden');
  }

  document.getElementById('close-settings').addEventListener('click', closeSettings);
  document.getElementById('btn-reconnect').addEventListener('click', () => {
    const url = wsUrlInput.value.trim();
    localStorage.setItem('osu_vkb_ws_url', url);
    connectWs(url);
  });
  document.getElementById('btn-release').addEventListener('click', () => releaseAll(true));
  document.getElementById('btn-fullscreen').addEventListener('click', async () => {
    try {
      if (!document.fullscreenElement) {
        await document.documentElement.requestFullscreen();
      } else {
        await document.exitFullscreen();
      }
    } catch (_) {}
  });

  debounceInput.addEventListener('change', () => {
    const ms = Math.max(0, Math.min(50, parseFloat(debounceInput.value) || 0));
    debounceInput.value = String(ms);
    sm.debounceUs = ms * 1000;
    localStorage.setItem('osu_vkb_debounce_ms', String(ms));
  });

  feedbackToggle.addEventListener('change', () => {
    visualFeedbackEnabled = feedbackToggle.checked;
    visualEl.classList.toggle('disabled', !visualFeedbackEnabled);
    document.body.classList.toggle('oled-black', !visualFeedbackEnabled);
    if (!visualFeedbackEnabled) updateVisuals(0);
    localStorage.setItem('osu_vkb_feedback', visualFeedbackEnabled ? '1' : '0');
  });

  async function syncWakeLock() {
    if (!('wakeLock' in navigator)) return;
    if (wakelockToggle.checked) {
      try {
        wakeLock = await navigator.wakeLock.request('screen');
      } catch (_) {}
    } else if (wakeLock) {
      try { await wakeLock.release(); } catch (_) {}
      wakeLock = null;
    }
  }

  wakelockToggle.addEventListener('change', syncWakeLock);

  window.addEventListener('blur', () => releaseAll(true));
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) {
      releaseAll(true);
    } else {
      syncWakeLock();
    }
  });

  // Initialize settings and connect
  const savedUrl = localStorage.getItem('osu_vkb_ws_url') || defaultWsUrl();
  wsUrlInput.value = savedUrl;
  const savedDebounce = parseFloat(localStorage.getItem('osu_vkb_debounce_ms') || '0') || 0;
  debounceInput.value = String(savedDebounce);
  sm.debounceUs = savedDebounce * 1000;
  const savedFeedback = localStorage.getItem('osu_vkb_feedback');
  if (savedFeedback === '0') {
    feedbackToggle.checked = false;
    visualFeedbackEnabled = false;
    visualEl.classList.add('disabled');
    document.body.classList.add('oled-black');
  }

  syncWakeLock();
  connectWs(savedUrl);

  // Read-only test inspection hook for automated verification
  window.__osuVkbTest = {
    getState: () => ({
      connected: Boolean(ws && ws.readyState === WebSocket.OPEN),
      stateMask: sm.mask,
      k1Ptr: sm.k1Ptr,
      k2Ptr: sm.k2Ptr,
      lastKey: sm.lastKey,
      rttMs,
      totalKeyPresses,
      kps: tapTimestamps.length,
      seq,
    }),
  };
})();
