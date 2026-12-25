'use strict';

(() => {
  const MAX_CHAT_BYTES = 767;
  const TOAST_MS = 3200;
  const INVITE_TOAST_MS = 12000;
  const MSG_TOAST_MS = 6000;
  const I18N_VERSION = '6';

  const SUPPORTED_LANGUAGES = [
    ['schinese', '简体中文 (schinese)'],
    ['tchinese', '繁體中文 (tchinese)'],
    ['english', 'English (english)'],
    ['japanese', '日本語 (japanese)'],
    ['koreana', '한국어 (koreana)'],
    ['russian', 'Русский (russian)'],
    ['french', 'Français (french)'],
    ['german', 'Deutsch (german)'],
    ['spanish', 'Español (spanish)'],
    ['latam', 'Español - Latinoamérica (latam)'],
    ['portuguese', 'Português (portuguese)'],
    ['brazilian', 'Português - Brasil (brazilian)'],
    ['italian', 'Italiano (italian)'],
    ['polish', 'Polski (polish)'],
    ['turkish', 'Türkçe (turkish)'],
    ['ukrainian', 'Українська (ukrainian)'],
    ['thai', 'ไทย (thai)'],
    ['vietnamese', 'Tiếng Việt (vietnamese)'],
    ['indonesian', 'Bahasa Indonesia (indonesian)'],
    ['arabic', 'العربية (arabic)'],
    ['bulgarian', 'Български (bulgarian)'],
    ['czech', 'Čeština (czech)'],
    ['danish', 'Dansk (danish)'],
    ['dutch', 'Nederlands (dutch)'],
    ['finnish', 'Suomi (finnish)'],
    ['greek', 'Ελληνικά (greek)'],
    ['hungarian', 'Magyar (hungarian)'],
    ['norwegian', 'Norsk (norwegian)'],
    ['romanian', 'Română (romanian)'],
    ['swedish', 'Svenska (swedish)'],
    ['croatian', 'Hrvatski (croatian)'],
  ];

  const VALID_LANGS = new Set(SUPPORTED_LANGUAGES.map((x) => x[0]));

  const LANG_HTML_MAP = {
    schinese: 'zh-CN',
    tchinese: 'zh-TW',
    english: 'en',
    japanese: 'ja',
    koreana: 'ko',
    russian: 'ru',
    french: 'fr',
    german: 'de',
    spanish: 'es',
    latam: 'es-419',
    portuguese: 'pt',
    brazilian: 'pt-BR',
    italian: 'it',
    polish: 'pl',
    turkish: 'tr',
    ukrainian: 'uk',
    thai: 'th',
    vietnamese: 'vi',
    indonesian: 'id',
    arabic: 'ar',
    bulgarian: 'bg',
    czech: 'cs',
    danish: 'da',
    dutch: 'nl',
    finnish: 'fi',
    greek: 'el',
    hungarian: 'hu',
    norwegian: 'no',
    romanian: 'ro',
    swedish: 'sv',
    croatian: 'hr',
  };

  function detectBrowserLang() {
    const nav = (navigator.language || 'en').toLowerCase();
    if (nav.startsWith('zh-tw') || nav.startsWith('zh-hk') || nav.startsWith('zh-mo') || nav.includes('hant')) return 'tchinese';
    if (nav.startsWith('zh')) return 'schinese';
    if (nav.startsWith('ja')) return 'japanese';
    if (nav.startsWith('ko')) return 'koreana';
    if (nav.startsWith('ru')) return 'russian';
    if (nav.startsWith('fr')) return 'french';
    if (nav.startsWith('de')) return 'german';
    if (nav === 'es-419' || nav.startsWith('es-mx') || nav.startsWith('es-ar') || nav.startsWith('es-co') || nav.startsWith('es-cl')) return 'latam';
    if (nav.startsWith('es')) return 'spanish';
    if (nav.startsWith('pt-br')) return 'brazilian';
    if (nav.startsWith('pt')) return 'portuguese';
    if (nav.startsWith('it')) return 'italian';
    if (nav.startsWith('pl')) return 'polish';
    if (nav.startsWith('tr')) return 'turkish';
    if (nav.startsWith('uk')) return 'ukrainian';
    if (nav.startsWith('th')) return 'thai';
    if (nav.startsWith('vi')) return 'vietnamese';
    if (nav.startsWith('id')) return 'indonesian';
    if (nav.startsWith('ar')) return 'arabic';
    if (nav.startsWith('bg')) return 'bulgarian';
    if (nav.startsWith('cs')) return 'czech';
    if (nav.startsWith('da')) return 'danish';
    if (nav.startsWith('nl')) return 'dutch';
    if (nav.startsWith('fi')) return 'finnish';
    if (nav.startsWith('el')) return 'greek';
    if (nav.startsWith('hu')) return 'hungarian';
    if (nav.startsWith('nb') || nav.startsWith('nn') || nav.startsWith('no')) return 'norwegian';
    if (nav.startsWith('ro')) return 'romanian';
    if (nav.startsWith('sv')) return 'swedish';
    if (nav.startsWith('hr')) return 'croatian';
    return 'english';
  }

  function normalizeLang(code) {
    if (!code) return detectBrowserLang();
    const lower = String(code).toLowerCase();
    return VALID_LANGS.has(lower) ? lower : 'english';
  }

  function linesOf(history) {
    return (history || '').split('\n').filter((line) => line.length > 0);
  }

  function parseLine(line) {
    const idx = line.indexOf(': ');
    if (idx > 0) return { speaker: line.slice(0, idx), text: line.slice(idx + 2) };
    return { speaker: '', text: line };
  }

  function truncate(text, max) {
    if (!text) return '';
    return text.length > max ? text.slice(0, max) + '…' : text;
  }

  function utf8ByteLength(text) {
    if (!text) return 0;
    if (typeof TextEncoder !== 'undefined') return new TextEncoder().encode(text).length;
    return unescape(encodeURIComponent(text)).length;
  }

  function diffNewLines(prevLines, lines) {
    if (!prevLines || prevLines.length === 0) return lines;
    if (lines.length >= prevLines.length) {
      let same = true;
      for (let i = 0; i < prevLines.length; i += 1) {
        if (lines[i] !== prevLines[i]) { same = false; break; }
      }
      if (same) return lines.slice(prevLines.length);
    }
    const maxK = Math.min(prevLines.length, lines.length);
    for (let k = maxK; k > 0; k -= 1) {
      let match = true;
      const offset = prevLines.length - k;
      for (let i = 0; i < k; i += 1) {
        if (prevLines[offset + i] !== lines[i]) { match = false; break; }
      }
      if (match) return lines.slice(k);
    }
    return lines;
  }

  function seenKey(id) {
    return 'gse_seen_' + id;
  }

  function getSeenInfo(id) {
    const raw = localStorage.getItem(seenKey(id));
    if (raw === null) return null;
    if (raw.startsWith('{')) {
      try {
        const parsed = JSON.parse(raw);
        return {
          count: Number.isFinite(parsed.count) ? parsed.count : 0,
          last: typeof parsed.last === 'string' ? parsed.last : '',
        };
      } catch (_) {}
    }
    const n = parseInt(raw, 10);
    return Number.isFinite(n) ? { count: n, last: '' } : null;
  }

  function setSeenInfo(id, lines) {
    localStorage.setItem(seenKey(id), JSON.stringify({
      count: lines.length,
      last: lines.length ? lines[lines.length - 1] : '',
    }));
  }

  function isIncomingLine(line, selfName) {
    const parsed = parseLine(line);
    if (selfName && parsed.speaker === selfName) return false;
    if (selfName && line.startsWith(selfName + ': ')) return false;
    return true;
  }

  // Minimal boot fallback before /i18n/<lang>.json resolves (~2ms on LAN).
  const FALLBACK_EN = {
    appTitle: 'GSE - SOCIAL PANEL',
    passwordLabel: 'Password',
    loginBtn: 'Login',
    loadingInfo: 'Loading instance info...',
  };

  function createGseApp() {
    let ws = null;
    let reconnectTimer = null;
    let reconnectDelay = 1000;
    let audioCtx = null;
    let toastSeq = 1;
    const toastTimers = new Map();
    const langCache = new Map();
    const lastHistories = new Map();
    const drafts = new Map();
    let notifsInitialized = false;
    let lastNotifId = 0;
    let lastChatHistoryRendered = null;
    let lastChatFriendRendered = null;

    return {
      MAX_CHAT_BYTES,
      languages: SUPPORTED_LANGUAGES,

      // i18n
      lang: detectBrowserLang(),
      dict: Object.assign({}, FALLBACK_EN),
      enDict: Object.assign({}, FALLBACK_EN),

      // Auth & connection
      token: sessionStorage.getItem('gse_token') || '',
      authed: false,
      password: '',
      loggingIn: false,
      loginStatus: '',
      loginError: '',
      connKind: 'idle',
      connKey: 'connDisconnected',
      instanceInfo: null,

      // UI state
      activeView: 'friends',
      filterMode: 'all',
      searchText: '',
      achFilter: 'all',
      achSearch: '',
      soundEnabled: localStorage.getItem('gse_sound') !== 'off',
      theme: localStorage.getItem('gse_theme') || 'green',

      // Server snapshot state
      hasState: false,
      selfInfo: {},
      hasLobby: false,
      friends: [],
      achievements: [],
      notifications: [],
      warnings: { local_save: false, bad_appid: false },
      openUrl: null,
      dismissedUrlSeq: 0,

      // Reactive maps/counters
      unreadMap: {},
      unseenNotifCount: 0,
      failedIcons: {},
      toasts: [],

      // Chat modal
      chatModalOpen: false,
      chatFriendId: null,
      chatDraft: '',

      // Settings modal
      settingsOpen: false,
      settingName: '',
      settingLang: 'english',
      settingTheme: 'green',

      async init() {
        this.applyTheme(this.theme);
        document.addEventListener('visibilitychange', () => {
          if (document.visibilityState === 'visible' && this.chatModalOpen && this.chatFriendId) {
            this.markSeen(this.chatFriendId);
          }
        });
        await this.loadLanguage(this.lang);
        this.loadInstanceInfo();
        if (this.token) {
          this.loginStatus = this.t('loginRestoring');
          this.connect();
        }
      },

      t(key, ...args) {
        let val = this.dict[key];
        if (val === undefined) val = this.enDict[key];
        if (val === undefined) return key;
        if (args.length > 0 && typeof val === 'string') {
          return val.replace(/\{(\d+)\}/g, (_, idx) => (args[idx] !== undefined ? String(args[idx]) : ''));
        }
        return val;
      },

      async fetchLangPack(code) {
        if (langCache.has(code)) return langCache.get(code);
        try {
          const resp = await fetch(`/i18n/${encodeURIComponent(code)}.json?v=${I18N_VERSION}`);
          if (!resp.ok) return null;
          const data = await resp.json();
          langCache.set(code, data);
          return data;
        } catch (_) {
          return null;
        }
      },

      async loadLanguage(code) {
        const target = normalizeLang(code);
        const en = await this.fetchLangPack('english');
        if (en) this.enDict = en;
        const pack = target === 'english' ? this.enDict : await this.fetchLangPack(target);
        this.lang = target;
        this.dict = Object.assign({}, this.enDict, pack || {});
        document.documentElement.lang = LANG_HTML_MAP[target] || 'en';
        document.documentElement.dir = target === 'arabic' ? 'rtl' : 'ltr';
      },

      applyTheme(theme) {
        const valid = ['green', 'black', 'grey'].includes(theme) ? theme : 'green';
        this.theme = valid;
        document.documentElement.setAttribute('data-theme', valid);
        localStorage.setItem('gse_theme', valid);
      },

      // Computed getters
      get connText() {
        return this.t(this.connKey);
      },

      get instanceInfoText() {
        if (!this.instanceInfo) return '';
        const parts = [];
        if (this.instanceInfo.service) parts.push(this.instanceInfo.service);
        if (this.instanceInfo.port) parts.push(this.t('portPrefix') + this.instanceInfo.port);
        return parts.join(' · ');
      },

      get selfDisplayName() {
        const sid = this.selfInfo.steamid_str || (this.selfInfo.steamid != null ? String(this.selfInfo.steamid) : '-');
        return this.selfInfo.name || sid;
      },

      get selfTooltip() {
        const sid = this.selfInfo.steamid_str || (this.selfInfo.steamid != null ? String(this.selfInfo.steamid) : '-');
        return `${this.selfInfo.name || '-'} (${sid})`;
      },

      get selfSummary() {
        const s = this.selfInfo || {};
        const lobby = (s.lobby_id_str && s.lobby_id_str !== '0') ? s.lobby_id_str : '';
        return `${s.name || '-'} · App ${s.appid != null ? s.appid : '-'} · ${lobby ? this.t('selfLobby') + ' ' + lobby : this.t('selfNoLobby')}`;
      },

      get warningText() {
        const parts = [];
        if (this.warnings && this.warnings.bad_appid) parts.push(this.t('warnBadAppId'));
        if (this.warnings && this.warnings.local_save) parts.push(this.t('warnLocalSave'));
        return parts.join(' ');
      },

      get openUrlVisible() {
        return !!(this.openUrl && this.openUrl.url && this.openUrl.seq > this.dismissedUrlSeq);
      },

      get joinableCount() {
        return this.friends.filter((f) => f.joinable).length;
      },

      get pendingInvitesCount() {
        return this.friends.filter((f) => f.lobby_invite || f.rich_invite).length;
      },

      get unreadTotal() {
        let total = 0;
        for (const k of Object.keys(this.unreadMap)) total += this.unreadMap[k] || 0;
        return total;
      },

      get attentionCount() {
        return this.unreadTotal + this.pendingInvitesCount;
      },

      get filteredFriends() {
        const q = this.searchText.toLowerCase();
        return this.friends.filter((f) => {
          if (this.filterMode === 'joinable' && !f.joinable) return false;
          if (this.filterMode === 'invites' && !(f.lobby_invite || f.rich_invite)) return false;
          if (this.filterMode === 'unread' && !(this.unreadMap[f._id] > 0)) return false;
          if (q) {
            const name = (f.name || '').toLowerCase();
            if (!name.includes(q) && !f._id.toLowerCase().includes(q)) return false;
          }
          return true;
        });
      },

      get friendCountLabel() {
        const shown = this.filteredFriends.length;
        const total = this.friends.length;
        return shown === total
          ? this.t('friendCountAll', total)
          : this.t('friendCountFiltered', shown, total);
      },

      get unlockedAchCount() {
        return this.achievements.filter((a) => a.achieved).length;
      },

      get lockedAchCount() {
        return this.achievements.filter((a) => !a.achieved).length;
      },

      get filteredAchievements() {
        const unlocked = this.achievements.filter((a) => a.achieved)
          .sort((a, b) => (b.unlock_time || 0) - (a.unlock_time || 0));
        const locked = this.achievements.filter((a) => !a.achieved)
          .sort((a, b) => (b.unlock_percentage || -1) - (a.unlock_percentage || -1));
        let list = this.achFilter === 'unlocked'
          ? unlocked
          : this.achFilter === 'locked'
            ? locked
            : unlocked.concat(locked);
        if (this.achSearch) {
          const q = this.achSearch.toLowerCase();
          list = list.filter((a) =>
            (a.title || a.name || '').toLowerCase().includes(q) ||
            ((!a.hidden || a.achieved) && (a.description || '').toLowerCase().includes(q))
          );
        }
        return list;
      },

      get activeChatFriend() {
        if (!this.chatFriendId) return null;
        return this.findFriendById(this.chatFriendId);
      },

      get activeChatHasInvite() {
        const f = this.activeChatFriend;
        return !!(f && (f.lobby_invite || f.rich_invite));
      },

      get activeChatTag() {
        const f = this.activeChatFriend;
        if (!f) return { cls: 'idle', text: '' };
        return this.friendTags(f)[0];
      },

      get activeChatMeta() {
        const f = this.activeChatFriend;
        if (!f) return '';
        return `ID ${f._id}${f.appid != null ? ' · ' + this.t('playingApp', f.appid) : ''}`;
      },

      get activeChatInfoPairs() {
        const f = this.activeChatFriend;
        if (!f) return [];
        const pairs = [];
        if (f.lobby_invite) {
          pairs.push([this.t('infoLobby'), `${this.t('tagLobbyInvite')} ${f.lobby_id_str || f.lobby_id}`]);
        } else if (f.lobby_id_str && f.lobby_id_str !== '0') {
          pairs.push([this.t('infoLobby'), f.lobby_id_str]);
        }
        if (f.connect) pairs.push([this.t('infoConnect'), f.connect]);
        return pairs;
      },

      get activeChatMessages() {
        const f = this.activeChatFriend;
        if (!f) return [];
        const selfName = (this.selfInfo && this.selfInfo.name) || '';
        return linesOf(f.chat_history).map((line) => {
          const p = parseLine(line);
          return {
            speaker: p.speaker,
            text: p.text,
            own: !!(selfName && p.speaker === selfName),
          };
        });
      },

      get chatBytes() {
        return utf8ByteLength(this.chatDraft);
      },

      // Helpers
      isHttpUrl(url) {
        return /^https?:\/\//i.test(url || '');
      },

      unreadCount(id) {
        return this.unreadMap[String(id)] || 0;
      },

      findFriendById(id) {
        if (!id) return null;
        const target = String(id);
        return this.friends.find((f) => f._id === target) || null;
      },

      friendTags(f) {
        const tags = [];
        if (f.lobby_invite) tags.push({ cls: 'warn', text: this.t('tagLobbyInvite') });
        if (f.rich_invite) tags.push({ cls: 'warn', text: this.t('tagGameInvite') });
        if (f.joinable) tags.push({ cls: 'ok', text: this.t('tagJoinable') });
        if (!tags.length) tags.push({ cls: 'ok', text: this.t('tagOnline') });
        return tags;
      },

      friendPreview(f) {
        const lines = linesOf(f.chat_history);
        if (!lines.length) return f._id;
        const parsed = parseLine(lines[lines.length - 1]);
        return parsed.speaker ? `${parsed.speaker}: ${parsed.text}` : parsed.text;
      },

      achDisplayTitle(a) {
        return (a.hidden && !a.achieved) ? this.t('achHiddenTitle') : (a.title || a.name);
      },

      achDisplayDesc(a) {
        return (a.hidden && !a.achieved) ? this.t('achHiddenDesc') : (a.description || '');
      },

      achProgressPct(a) {
        if (!a.max_progress) return 0;
        return Math.min(100, Math.round(((a.progress || 0) / a.max_progress) * 100));
      },

      achIconKey(a) {
        return `${a.name}:${a.achieved ? 1 : 0}`;
      },

      canShowAchIcon(a) {
        if (!a || !a.name || this.failedIcons[this.achIconKey(a)]) return false;
        const hiddenLocked = a.hidden && !a.achieved;
        return a.achieved ? (a.has_icon || a.has_icon_gray) : (a.has_icon_gray || (!hiddenLocked && a.has_icon));
      },

      achIconSrc(a) {
        return `/api/achievement_icon?name=${encodeURIComponent(a.name)}&earned=${a.achieved ? '1' : '0'}`;
      },

      markIconFailed(a) {
        this.failedIcons[this.achIconKey(a)] = true;
      },

      formatDateTime(ms) {
        try { return new Date(ms).toLocaleString(); } catch (_) { return ''; }
      },

      formatTime(ms) {
        try { return new Date(ms).toLocaleTimeString(); } catch (_) { return ''; }
      },

      notifTagClass(type) {
        const map = {
          message: 'info',
          invite: 'warn',
          achievement: 'ok',
          achievement_progress: 'info',
          auto_accept_invite: 'warn',
          webpage: 'info',
        };
        return map[type] || 'idle';
      },

      notifTypeLabel(type) {
        const map = {
          message: 'notifTypeMessage',
          invite: 'notifTypeInvite',
          achievement: 'notifTypeAch',
          achievement_progress: 'notifTypeAchProg',
          auto_accept_invite: 'notifTypeAutoAccept',
          webpage: 'notifTypeWebpage',
        };
        return map[type] ? this.t(map[type]) : type;
      },

      notifDisplayMessage(n) {
        if (n.type === 'invite' && n.friend_name) {
          return n.invite_kind === 'lobby'
            ? this.t('inviteToastBodyLobby', n.friend_name)
            : this.t('inviteToastBodyGame', n.friend_name);
        }
        return n.message || '';
      },

      notifFriendHasInvite(n) {
        const f = this.findFriendById(n.friend_id_str);
        return !!(f && (f.lobby_invite || f.rich_invite));
      },

      notifFriendName(n) {
        const f = this.findFriendById(n.friend_id_str);
        return (f && f.name) || n.friend_name || n.friend_id_str || '';
      },

      updateDocumentTitle() {
        const n = this.attentionCount;
        document.title = n > 0 ? `(${n}) GSE WebUI` : 'GSE WebUI';
      },

      // Audio
      ensureAudio() {
        if (!this.soundEnabled) return null;
        const Ctx = window.AudioContext || window.webkitAudioContext;
        if (!Ctx) return null;
        if (!audioCtx) audioCtx = new Ctx();
        if (audioCtx.state === 'suspended') audioCtx.resume().catch(() => {});
        return audioCtx;
      },

      playTones(tones) {
        if (!this.soundEnabled) return;
        const ctx = this.ensureAudio();
        if (!ctx) return;
        const schedule = () => {
          try {
            const now = ctx.currentTime;
            for (const [freq, offset, dur, gainVal] of tones) {
              const osc = ctx.createOscillator();
              const gain = ctx.createGain();
              osc.type = 'sine';
              osc.frequency.value = freq;
              gain.gain.setValueAtTime(0.0001, now + offset);
              gain.gain.exponentialRampToValueAtTime(gainVal || 0.12, now + offset + 0.015);
              gain.gain.exponentialRampToValueAtTime(0.0001, now + offset + dur);
              osc.connect(gain);
              gain.connect(ctx.destination);
              osc.start(now + offset);
              osc.stop(now + offset + dur + 0.02);
            }
          } catch (_) {}
        };
        if (ctx.state === 'suspended') {
          ctx.resume().then(schedule).catch(() => {});
        } else {
          schedule();
        }
      },

      playNotificationSound() {
        this.playTones([[880, 0, 0.09, 0.12], [660, 0.11, 0.12, 0.12]]);
      },

      playInviteSound() {
        this.playTones([
          [587.33, 0.00, 0.10, 0.14],
          [783.99, 0.11, 0.10, 0.14],
          [1046.5, 0.22, 0.18, 0.15],
        ]);
      },

      toggleSound() {
        this.soundEnabled = !this.soundEnabled;
        localStorage.setItem('gse_sound', this.soundEnabled ? 'on' : 'off');
        if (this.soundEnabled) {
          this.ensureAudio();
          this.playNotificationSound();
        }
      },

      // Clipboard
      copyText(text) {
        if (!text) return;
        const done = () => this.addToast(this.t('copiedToast'), 'success');
        if (navigator.clipboard && window.isSecureContext) {
          navigator.clipboard.writeText(text).then(done).catch(() => this.fallbackCopy(text, done));
        } else {
          this.fallbackCopy(text, done);
        }
      },

      fallbackCopy(text, done) {
        const ta = document.createElement('textarea');
        ta.value = text;
        ta.style.position = 'fixed';
        ta.style.opacity = '0';
        document.body.appendChild(ta);
        ta.select();
        try {
          document.execCommand('copy');
          done();
        } catch (_) {}
        ta.remove();
      },

      // Toasts
      addToast(arg, type) {
        const opts = typeof arg === 'string' ? { body: arg, type: type || '' } : (arg || {});
        const id = toastSeq++;
        this.toasts.push({
          id,
          title: opts.title || '',
          body: opts.body || '',
          type: opts.type || '',
          actions: opts.actions || [],
          onClick: opts.onClick || null,
        });
        const timer = window.setTimeout(() => this.dismissToast(id), opts.duration || TOAST_MS);
        toastTimers.set(id, timer);
        return id;
      },

      dismissToast(id) {
        const timer = toastTimers.get(id);
        if (timer) {
          clearTimeout(timer);
          toastTimers.delete(id);
        }
        this.toasts = this.toasts.filter((t) => t.id !== id);
      },

      showInviteToast(fid, fname, isLobby) {
        const label = fname || fid || '?';
        const actions = [];
        if (fid) {
          actions.push({ label: this.t('acceptJoinBtn'), primary: true, onClick: () => this.doJoinFriend(fid, label) });
          actions.push({ label: this.t('refuseBtn'), onClick: () => this.doRefuseInvite(fid, label) });
          actions.push({ label: this.t('chatBtn'), onClick: () => this.openChatModal(fid) });
        }
        this.addToast({
          title: isLobby ? this.t('inviteToastTitleLobby') : this.t('inviteToastTitleGame'),
          body: isLobby ? this.t('inviteToastBodyLobby', label) : this.t('inviteToastBodyGame', label),
          type: 'warn',
          duration: INVITE_TOAST_MS,
          actions,
          onClick: () => {
            this.activeView = 'friends';
            this.filterMode = 'invites';
            if (fid) this.openChatModal(fid);
          },
        });
      },

      // Network / WS
      async loadInstanceInfo() {
        try {
          const resp = await fetch('/api/info');
          if (resp.ok) this.instanceInfo = await resp.json();
        } catch (_) {}
      },

      async submitLogin() {
        this.ensureAudio();
        this.loginError = '';
        this.loggingIn = true;
        this.loginStatus = this.t('loginLoading');
        try {
          const resp = await fetch('/api/login', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ password: this.password }),
          });
          if (!resp.ok) {
            let msg = this.t('loginFailed');
            try { const j = await resp.json(); if (j.error) msg = j.error; } catch (_) {}
            throw new Error(msg);
          }
          const data = await resp.json();
          this.token = data.token;
          sessionStorage.setItem('gse_token', this.token);
          this.password = '';
          this.connect();
        } catch (err) {
          this.loginError = err.message || this.t('loginFailed');
          this.loginStatus = '';
        } finally {
          this.loggingIn = false;
        }
      },

      async logout() {
        const oldToken = this.token;
        this.token = '';
        sessionStorage.removeItem('gse_token');
        if (ws) ws.close();
        if (oldToken) {
          try { await fetch('/api/logout', { method: 'POST', headers: { Authorization: 'Bearer ' + oldToken } }); } catch (_) {}
        }
        this.authed = false;
        this.hasState = false;
        this.friends = [];
        this.achievements = [];
        this.notifications = [];
        this.selfInfo = {};
        this.unreadMap = {};
        this.unseenNotifCount = 0;
        this.failedIcons = {};
        this.closeChatModal();
        this.settingsOpen = false;
        notifsInitialized = false;
        lastNotifId = 0;
        lastHistories.clear();
        this.connKind = 'idle';
        this.connKey = 'connDisconnected';
        this.loginStatus = '';
        this.loginError = '';
        this.updateDocumentTitle();
      },

      send(op, data) {
        if (!ws || ws.readyState !== WebSocket.OPEN) {
          this.addToast(this.t('notConnectedToast'), 'error');
          return false;
        }
        ws.send(JSON.stringify(Object.assign({ op }, data || {})));
        return true;
      },

      connect() {
        if (!this.token) return;
        if (ws && (ws.readyState === WebSocket.OPEN || ws.readyState === WebSocket.CONNECTING)) return;
        clearTimeout(reconnectTimer);
        const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
        ws = new WebSocket(proto + location.host + '/ws');
        let authenticated = false;

        ws.onopen = () => {
          this.connKind = 'info';
          this.connKey = 'connAuthenticating';
          this.loginStatus = this.t('loginAuthSession');
          ws.send(JSON.stringify({ op: 'auth', token: this.token }));
        };

        ws.onmessage = (ev) => {
          let msg;
          try { msg = JSON.parse(ev.data); } catch (_) { return; }
          if (msg.type === 'auth_ok') {
            authenticated = true;
            reconnectDelay = 1000;
            this.connKind = 'ok';
            this.connKey = 'connConnected';
            this.loginError = '';
            this.loginStatus = '';
            this.authed = true;
          } else if (msg.type === 'state') {
            if (!authenticated) return;
            this.handleState(msg.state || {});
          } else if (msg.type === 'auth_error') {
            this.token = '';
            sessionStorage.removeItem('gse_token');
            ws.close();
            this.authed = false;
            this.loginError = this.t('loginExpired');
            this.loginStatus = '';
          } else if (msg.type === 'error') {
            this.addToast(msg.message || this.t('serverError'), 'error');
          } else if (msg.type === 'ack' && !msg.ok) {
            this.addToast(msg.error || this.t('actionFailed'), 'error');
          }
        };

        ws.onclose = () => {
          ws = null;
          if (!this.token) return;
          this.connKind = 'warn';
          this.connKey = 'connReconnecting';
          if (!this.authed) this.loginStatus = this.t('loginReconnecting');
          reconnectTimer = setTimeout(() => {
            reconnectDelay = Math.min(reconnectDelay * 2, 10000);
            this.connect();
          }, reconnectDelay);
        };

        ws.onerror = () => {};
      },

      async handleState(nextState) {
        const nextLang = normalizeLang(nextState.self && nextState.self.language);
        if (nextLang !== this.lang) {
          await this.loadLanguage(nextLang);
        }

        const firstState = !this.hasState;
        const selfName = (nextState.self && nextState.self.name) || '';
        const rawFriends = Array.isArray(nextState.friends) ? nextState.friends : [];
        const nextFriends = rawFriends.map((f) => Object.assign({}, f, {
          _id: String(f.id_str != null ? f.id_str : f.id),
        }));

        const nextUnread = Object.assign({}, this.unreadMap);
        const msgNotifications = [];

        for (const f of nextFriends) {
          const id = f._id;
          const history = f.chat_history || '';
          const lines = linesOf(history);
          const prevHistory = lastHistories.get(id);
          const prevLines = prevHistory == null ? null : linesOf(prevHistory);

          if (prevHistory !== undefined) {
            let newLines = [];
            if (history !== prevHistory) {
              if (history.length > prevHistory.length && history.startsWith(prevHistory)) {
                newLines = lines.slice(prevLines.length);
              } else {
                newLines = diffNewLines(prevLines, lines);
              }
            }
            const incomingNew = newLines.filter((line) => isIncomingLine(line, selfName));
            if (incomingNew.length > 0) {
              const viewing = this.chatModalOpen && String(this.chatFriendId) === id && document.visibilityState === 'visible';
              if (!viewing) {
                nextUnread[id] = (nextUnread[id] || 0) + incomingNew.length;
              }
              msgNotifications.push({
                friend: f,
                id,
                preview: parseLine(incomingNew[incomingNew.length - 1]).text,
              });
            }
          } else {
            const seen = getSeenInfo(id);
            if (seen === null) {
              setSeenInfo(id, lines);
            } else {
              let unseenLines = [];
              const lastIdx = seen.last ? lines.lastIndexOf(seen.last) : -1;
              if (lastIdx >= 0) {
                unseenLines = lines.slice(lastIdx + 1);
              } else if (lines.length > seen.count) {
                unseenLines = lines.slice(seen.count);
              }
              const unseenIncoming = unseenLines.filter((line) => isIncomingLine(line, selfName));
              if (unseenIncoming.length > 0) {
                nextUnread[id] = unseenIncoming.length;
              }
            }
          }
          lastHistories.set(id, history);
        }

        const activeIds = new Set(nextFriends.map((f) => f._id));
        for (const id of Array.from(lastHistories.keys())) {
          if (!activeIds.has(id)) {
            lastHistories.delete(id);
            delete nextUnread[id];
          }
        }

        this.hasState = true;
        this.selfInfo = nextState.self || {};
        this.hasLobby = !!nextState.has_lobby;
        this.friends = nextFriends;
        this.achievements = Array.isArray(nextState.achievements) ? nextState.achievements : [];
        this.notifications = Array.isArray(nextState.notifications) ? nextState.notifications : [];
        this.warnings = nextState.warnings || { local_save: false, bad_appid: false };
        this.openUrl = nextState.open_url || null;

        if (this.chatFriendId && !activeIds.has(String(this.chatFriendId))) {
          this.closeChatModal();
        }
        if (this.chatModalOpen && this.chatFriendId && document.visibilityState === 'visible') {
          const cf = this.findFriendById(this.chatFriendId);
          if (cf) setSeenInfo(this.chatFriendId, linesOf(cf.chat_history));
          delete nextUnread[String(this.chatFriendId)];
        }
        this.unreadMap = nextUnread;

        // Scroll chat modal when new lines arrive for currently open chat
        if (this.chatModalOpen && this.chatFriendId) {
          const cf = this.findFriendById(this.chatFriendId);
          const hist = (cf && cf.chat_history) || '';
          if (lastChatFriendRendered !== this.chatFriendId || lastChatHistoryRendered !== hist) {
            const scrollEl = this.$refs.chatScroll;
            const nearBottom = !scrollEl || (scrollEl.scrollHeight - scrollEl.scrollTop - scrollEl.clientHeight < 60);
            const switched = lastChatFriendRendered !== this.chatFriendId;
            lastChatFriendRendered = this.chatFriendId;
            lastChatHistoryRendered = hist;
            if (switched || nearBottom) {
              this.$nextTick(() => this.scrollChatToBottom());
            }
          }
        }

        // Real-time notifications
        const maxNotifId = this.notifications.length ? this.notifications[0].id : 0;
        const newServerNotifs = [];
        if (notifsInitialized && maxNotifId > lastNotifId) {
          for (const n of this.notifications) {
            if (n.id <= lastNotifId) break;
            newServerNotifs.push(n);
          }
          if (this.activeView !== 'notifications') {
            this.unseenNotifCount += newServerNotifs.length;
          }
        }
        notifsInitialized = true;
        if (maxNotifId > lastNotifId) lastNotifId = maxNotifId;

        let playedInvite = false;
        let playedGeneric = false;
        for (let i = newServerNotifs.length - 1; i >= 0; i -= 1) {
          const n = newServerNotifs[i];
          if (n.type === 'invite') {
            if (!playedInvite) { this.playInviteSound(); playedInvite = true; }
            const fid = n.friend_id_str || '';
            const mf = this.findFriendById(fid);
            const fname = n.friend_name || (mf && mf.name) || fid;
            const isLobby = n.invite_kind === 'lobby' || (mf ? !!mf.lobby_invite : /lobby/i.test(n.message || ''));
            this.showInviteToast(fid, fname, isLobby);
          } else if (n.type === 'achievement') {
            if (!playedGeneric && !playedInvite) { this.playNotificationSound(); playedGeneric = true; }
            this.addToast({
              title: this.t('achToastTitle'),
              body: n.message,
              type: 'success',
              duration: 5000,
              actions: [{ label: this.t('viewAchBtn'), onClick: () => this.switchView('achievements') }],
              onClick: () => this.switchView('achievements'),
            });
          } else if (n.type === 'achievement_progress') {
            if (!playedGeneric && !playedInvite) { this.playNotificationSound(); playedGeneric = true; }
            this.addToast({
              title: this.t('achProgToastTitle'),
              body: n.message,
              type: 'info',
              duration: 4500,
              onClick: () => this.switchView('achievements'),
            });
          } else if (n.type === 'webpage') {
            if (!playedGeneric && !playedInvite) { this.playNotificationSound(); playedGeneric = true; }
            const url = n.url || n.message || '';
            const actions = [];
            if (this.isHttpUrl(url)) actions.push({ label: this.t('openLinkBtn'), primary: true, href: url });
            actions.push({ label: this.t('copyBtn'), onClick: () => this.copyText(url) });
            this.addToast({
              title: this.t('webpageToastTitle'),
              body: truncate(url, 80),
              type: 'info',
              duration: 8000,
              actions,
            });
          }
        }

        if (msgNotifications.length > 0) {
          if (!playedGeneric && !playedInvite) this.playNotificationSound();
          const latest = msgNotifications[msgNotifications.length - 1];
          if (!(this.chatModalOpen && String(this.chatFriendId) === latest.id)) {
            this.addToast({
              title: this.t('newMsgTitle', latest.friend.name || latest.id),
              body: truncate(latest.preview, 64),
              type: 'info',
              duration: MSG_TOAST_MS,
              actions: [{ label: this.t('replyBtn'), primary: true, onClick: () => this.openChatModal(latest.id) }],
              onClick: () => this.openChatModal(latest.id),
            });
          }
        } else if (firstState) {
          const invited = this.friends.filter((f) => f.lobby_invite || f.rich_invite);
          if (invited.length > 0) {
            const f0 = invited[0];
            this.showInviteToast(f0._id, f0.name || f0._id, !!f0.lobby_invite);
          } else if (this.unreadTotal > 0) {
            const firstId = Object.keys(this.unreadMap).find((k) => this.unreadMap[k] > 0);
            this.addToast({
              body: this.t('unseenHistoryToast', this.unreadTotal),
              type: 'info',
              duration: MSG_TOAST_MS,
              onClick: () => { if (firstId) this.openChatModal(firstId); },
            });
          }
        }

        this.updateDocumentTitle();
      },

      // User actions
      switchView(view) {
        this.activeView = view;
        if (view === 'notifications') {
          this.unseenNotifCount = 0;
          this.updateDocumentTitle();
        }
      },

      markSeen(id) {
        const f = this.findFriendById(id);
        if (!f) return;
        setSeenInfo(f._id, linesOf(f.chat_history));
        if (this.unreadMap[f._id]) {
          const next = Object.assign({}, this.unreadMap);
          delete next[f._id];
          this.unreadMap = next;
          this.updateDocumentTitle();
        }
      },

      markAllRead() {
        for (const f of this.friends) setSeenInfo(f._id, linesOf(f.chat_history));
        this.unreadMap = {};
        this.updateDocumentTitle();
        this.addToast(this.t('markedAllReadToast'), 'success');
      },

      inviteAll() {
        if (this.send('invite_all')) this.addToast(this.t('invitedAllToast'), 'success');
      },

      doInviteFriend(id, name) {
        if (this.send('invite', { friend_id: String(id) })) {
          this.addToast(this.t('invitedToast', name || id), 'success');
        }
      },

      doJoinFriend(id, name) {
        if (this.send('join', { friend_id: String(id) })) {
          this.addToast(this.t('joinedToast', name || id), 'success');
        }
      },

      doRefuseInvite(id, name) {
        if (this.send('refuse', { friend_id: String(id) })) {
          this.addToast(this.t('refusedToast', name || id), 'info');
        }
      },

      dismissWarnings() {
        this.send('dismiss_warnings');
        this.warnings = { local_save: false, bad_appid: false };
      },

      dismissWebpage() {
        if (this.openUrl) this.dismissedUrlSeq = this.openUrl.seq || (this.dismissedUrlSeq + 1);
      },

      // Chat Modal
      openChatModal(id) {
        const f = this.findFriendById(id);
        if (!f) return;
        this.chatFriendId = f._id;
        this.chatDraft = drafts.get(f._id) || '';
        this.chatModalOpen = true;
        lastChatFriendRendered = f._id;
        lastChatHistoryRendered = f.chat_history || '';
        this.ensureAudio();
        this.markSeen(f._id);
        this.$nextTick(() => {
          this.scrollChatToBottom();
          if (this.$refs.chatInput) this.$refs.chatInput.focus();
        });
      },

      closeChatModal() {
        this.chatModalOpen = false;
        this.chatFriendId = null;
        lastChatFriendRendered = null;
        lastChatHistoryRendered = null;
      },

      saveCurrentDraft() {
        if (this.chatFriendId) drafts.set(String(this.chatFriendId), this.chatDraft);
      },

      scrollChatToBottom() {
        const el = this.$refs.chatScroll;
        if (el) el.scrollTop = el.scrollHeight;
      },

      submitChat() {
        if (!this.chatFriendId) return;
        const text = this.chatDraft;
        if (!text || !text.trim()) return;
        if (utf8ByteLength(text) > MAX_CHAT_BYTES) {
          this.addToast(this.t('msgTooLong', MAX_CHAT_BYTES), 'error');
          return;
        }
        if (this.send('chat', { friend_id: String(this.chatFriendId), message: text })) {
          this.chatDraft = '';
          drafts.delete(String(this.chatFriendId));
        }
      },

      // Settings Modal
      openSettings() {
        this.settingName = this.selfInfo.name || '';
        this.settingLang = normalizeLang(this.selfInfo.language || this.lang);
        this.settingTheme = this.theme;
        this.settingsOpen = true;
      },

      async saveSettings() {
        const accountName = (this.settingName || '').trim();
        if (!accountName) return;
        const language = this.settingLang;
        this.applyTheme(this.settingTheme);
        if (this.send('save_settings', { account_name: accountName, language })) {
          await this.loadLanguage(language);
          this.settingsOpen = false;
          this.addToast(this.t('settingsSavedToast'), 'success');
        }
      },

      handleEscape() {
        if (this.settingsOpen) {
          this.settingsOpen = false;
        } else if (this.chatModalOpen) {
          this.closeChatModal();
        }
      },
    };
  }

  window.gseApp = createGseApp;
  document.addEventListener('alpine:init', () => {
    window.Alpine.data('gseApp', createGseApp);
  });
})();
