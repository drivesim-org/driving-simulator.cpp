(() => {
  'use strict';

  // Supported languages (strictly matching maureranton.com)
  const SUPPORTED_LANGS = ['en', 'de', 'ru', 'es', 'fr'];
  const ASSET_VER = '3.0.0';
  const STORAGE_KEY = 'drivesim_wiki_lang';
  const THEME_STORAGE_KEY = 'drivesim-wiki-theme';
  const SECTION_IDS = ['overview', 'world', 'ui-map', 'vehicles', 'modes', 'rules', 'weather', 'special', 'transit-watch', 'mechanics', 'tuning', 'autopilot', 'editor', 'graphics', 'tech', 'engine', 'faq'];
  const GALLERY_FILES = [
    '01_front34.jpg',
    '02_rear34.jpg',
    '10_cockpit.jpg',
    '15_engine_cutaway.jpg',
    '16_gearbox_cutaway.jpg',
  ];

  // Application state
  const state = {
    lang: 'en',
    theme: 'dark',
    data: null,
    fleet: null,
    langCache: new Map(),
    category: 'all',
    filterQuery: '',
    sortBy: 'default',
    controlTab: 'driving',
    activeVehicleId: null,
    lightboxItems: [],
    lightboxIdx: -1,
  };

  // Render a responsive visual gallery for a wiki section
  function renderGallery(items, cols = 2) {
    if (!Array.isArray(items) || !items.length) return '';
    const cls = cols === 3 ? 'media-grid media-grid-3' : 'media-grid media-grid-2';
    return `
      <div class="${cls}">
        ${items.map((it) => `
          <figure class="media-card${it.wide ? ' media-card-wide' : ''}" data-lightbox-src="img/${esc(it.file)}" data-lightbox-cap="${esc(it.caption)}" tabindex="0" role="button" aria-label="${esc(it.caption)}">
            <div class="media-frame">
              <img src="img/${esc(it.file)}" alt="${esc(it.caption)}" loading="lazy" />
              ${it.tag ? `<span class="media-tag">${esc(it.tag)}</span>` : ''}
            </div>
            <figcaption class="media-cap">${esc(it.caption)}</figcaption>
          </figure>
        `).join('')}
      </div>
    `;
  }

  // Safe HTML escaping
  function esc(val) {
    return String(val ?? '')
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;')
      .replace(/'/g, '&#39;');
  }

  // Initial language detection: ?lang -> localStorage -> navigator.language -> en
  function detectInitialLang() {
    try {
      const params = new URLSearchParams(window.location.search);
      const urlLang = (params.get('lang') || '').toLowerCase().slice(0, 2);
      if (SUPPORTED_LANGS.includes(urlLang)) return urlLang;
    } catch (_) {}

    try {
      const saved = (localStorage.getItem(STORAGE_KEY) || localStorage.getItem('lang') || '').toLowerCase().slice(0, 2);
      if (SUPPORTED_LANGS.includes(saved)) return saved;
    } catch (_) {}

    try {
      const navList = Array.isArray(navigator.languages) && navigator.languages.length
        ? navigator.languages
        : [navigator.language || 'en'];
      for (const item of navList) {
        const code = String(item || '').toLowerCase().slice(0, 2);
        if (SUPPORTED_LANGS.includes(code)) return code;
      }
    } catch (_) {}

    return 'en';
  }

  // Persist selected language in localStorage and URL (?lang=...)
  function persistLang(lang) {
    try {
      localStorage.setItem(STORAGE_KEY, lang);
    } catch (_) {}
    try {
      const url = new URL(window.location.href);
      url.searchParams.set('lang', lang);
      window.history.replaceState(null, '', url.toString());
    } catch (_) {}
  }

  // Theme detection: ?theme -> localStorage -> prefers-color-scheme -> dark
  function detectInitialTheme() {
    try {
      const param = new URLSearchParams(window.location.search).get('theme');
      if (param === 'light' || param === 'dark') return param;
    } catch (_) {}
    try {
      const saved = localStorage.getItem(THEME_STORAGE_KEY);
      if (saved === 'light' || saved === 'dark') return saved;
    } catch (_) {}
    try {
      if (window.matchMedia && window.matchMedia('(prefers-color-scheme: light)').matches) return 'light';
    } catch (_) {}
    return 'dark';
  }

  // Sync header theme toggle icon, visible label, tooltip, and ARIA state
  function updateThemeToggleUi() {
    const btn = document.getElementById('theme-toggle-btn');
    if (!btn) return;
    const isLight = state.theme === 'light';
    const meta = state.data && state.data.meta ? state.data.meta : {};
    const lightLabel = meta.themeLight || 'Light';
    const darkLabel = meta.themeDark || 'Dark';
    const toggleVerb = meta.themeToggle || 'Switch theme';
    const targetLabel = isLight ? darkLabel : lightLabel;
    const fullLabel = `${toggleVerb}: ${targetLabel}`;

    const iconEl = document.getElementById('theme-toggle-icon');
    const textEl = document.getElementById('theme-toggle-label');
    if (iconEl) iconEl.textContent = isLight ? '🌙' : '☀️';
    if (textEl) textEl.textContent = targetLabel;
    btn.setAttribute('aria-label', fullLabel);
    btn.setAttribute('title', fullLabel);
    btn.setAttribute('aria-pressed', isLight ? 'true' : 'false');
  }

  // Apply color theme to <html>, update theme-color meta tag, and optionally persist
  function applyTheme(theme, persist = false) {
    const normalized = theme === 'light' ? 'light' : 'dark';
    state.theme = normalized;
    document.documentElement.dataset.theme = normalized;
    const metaTheme = document.querySelector('meta[name="theme-color"]');
    if (metaTheme) metaTheme.setAttribute('content', normalized === 'light' ? '#f8fafc' : '#0b0f17');
    if (persist) {
      try {
        localStorage.setItem(THEME_STORAGE_KEY, normalized);
      } catch (_) {}
    }
    updateThemeToggleUi();
  }

  // Wire header theme toggle button and live prefers-color-scheme listener
  function setupThemeControls() {
    applyTheme(detectInitialTheme(), false);

    const btn = document.getElementById('theme-toggle-btn');
    if (btn) {
      btn.addEventListener('click', () => {
        applyTheme(state.theme === 'light' ? 'dark' : 'light', true);
      });
    }

    try {
      const mql = window.matchMedia && window.matchMedia('(prefers-color-scheme: light)');
      if (mql) {
        const onSystemThemeChange = (e) => {
          try {
            const param = new URLSearchParams(window.location.search).get('theme');
            if (param === 'light' || param === 'dark') return;
            const saved = localStorage.getItem(THEME_STORAGE_KEY);
            if (saved === 'light' || saved === 'dark') return;
          } catch (_) {}
          applyTheme(e.matches ? 'light' : 'dark', false);
        };
        if (typeof mql.addEventListener === 'function') {
          mql.addEventListener('change', onSystemThemeChange);
        } else if (typeof mql.addListener === 'function') {
          mql.addListener(onSystemThemeChange);
        }
      }
    } catch (_) {}
  }

  // Vector placeholder silhouette by body style when offline or no studio render exists
  function svgSilhouette(bodyType) {
    const colorMap = {
      emergency: '#ef4444',
      offroad: '#22c55e',
      crane: '#f59e0b',
      forklift: '#f59e0b',
      roadwork: '#f97316',
      truck: '#3b82f6',
      semi: '#3b82f6',
      trailer: 'var(--svg-trailer, #94a3b8)',
      bus: '#0284c7',
      minibus: '#0284c7',
      tram: 'var(--svg-tram, #facc15)',
      aircraft: '#a855f7',
      motorcycle: '#f43f5e',
    };
    const stroke = colorMap[bodyType] || '#3b82f6';
    const detail = 'var(--svg-detail, #cbd5e1)';

    if (bodyType === 'aircraft') {
      return `<svg class="veh-svg-fallback" viewBox="0 0 220 110" fill="none" xmlns="http://www.w3.org/2000/svg">
        <path d="M22 62 L185 52 L202 58 L185 65 L40 70 L28 45 L42 45 L48 61" stroke="${stroke}" stroke-width="3.5" stroke-linejoin="round" fill="rgba(168,85,247,0.14)"/>
        <path d="M90 54 L132 24 L152 24 L126 53" stroke="${stroke}" stroke-width="3.5" stroke-linejoin="round"/>
        <circle cx="152" cy="74" r="6" stroke="${detail}" stroke-width="2.5"/><circle cx="110" cy="74" r="6" stroke="${detail}" stroke-width="2.5"/>
      </svg>`;
    }
    if (bodyType === 'motorcycle') {
      return `<svg class="veh-svg-fallback" viewBox="0 0 220 110" fill="none" xmlns="http://www.w3.org/2000/svg">
        <circle cx="58" cy="76" r="20" stroke="${detail}" stroke-width="3.5"/>
        <circle cx="164" cy="76" r="20" stroke="${detail}" stroke-width="3.5"/>
        <path d="M58 76 L92 48 L138 46 L164 76 M92 48 L74 44 M138 46 L146 32 L162 34" stroke="${stroke}" stroke-width="3.8" stroke-linecap="round" stroke-linejoin="round"/>
      </svg>`;
    }
    if (bodyType === 'crane' || bodyType === 'roadwork' || bodyType === 'forklift') {
      return `<svg class="veh-svg-fallback" viewBox="0 0 220 110" fill="none" xmlns="http://www.w3.org/2000/svg">
        <rect x="38" y="54" width="122" height="24" rx="5" stroke="${stroke}" stroke-width="3.5" fill="rgba(245,158,11,0.12)"/>
        <path d="M84 54 L178 20 L186 27 L110 54" stroke="${stroke}" stroke-width="3.5" stroke-linejoin="round"/>
        <line x1="182" y1="26" x2="182" y2="66" stroke="${detail}" stroke-width="2.5" stroke-dasharray="4 3"/>
        <circle cx="64" cy="82" r="11" stroke="${detail}" stroke-width="3"/><circle cx="136" cy="82" r="11" stroke="${detail}" stroke-width="3"/>
      </svg>`;
    }
    if (bodyType === 'tram' || bodyType === 'bus') {
      return `<svg class="veh-svg-fallback" viewBox="0 0 220 110" fill="none" xmlns="http://www.w3.org/2000/svg">
        <rect x="20" y="34" width="180" height="44" rx="7" stroke="${stroke}" stroke-width="3.5" fill="rgba(56,189,248,0.12)"/>
        <rect x="30" y="42" width="32" height="16" rx="2" stroke="${detail}" stroke-width="2"/>
        <rect x="70" y="42" width="32" height="16" rx="2" stroke="${detail}" stroke-width="2"/>
        <rect x="110" y="42" width="32" height="16" rx="2" stroke="${detail}" stroke-width="2"/>
        <rect x="150" y="42" width="38" height="16" rx="2" stroke="${detail}" stroke-width="2"/>
        <circle cx="54" cy="82" r="10" stroke="${detail}" stroke-width="3"/><circle cx="166" cy="82" r="10" stroke="${detail}" stroke-width="3"/>
      </svg>`;
    }
    if (bodyType === 'truck' || bodyType === 'semi' || bodyType === 'trailer' || bodyType === 'panelvan' || bodyType === 'van') {
      return `<svg class="veh-svg-fallback" viewBox="0 0 220 110" fill="none" xmlns="http://www.w3.org/2000/svg">
        <rect x="24" y="30" width="114" height="46" rx="4" stroke="${stroke}" stroke-width="3.5" fill="rgba(96,165,250,0.12)"/>
        <path d="M138 42 H174 L190 58 V76 H138 Z" stroke="${stroke}" stroke-width="3.5" stroke-linejoin="round" fill="rgba(96,165,250,0.18)"/>
        <circle cx="54" cy="80" r="11" stroke="${detail}" stroke-width="3"/><circle cx="84" cy="80" r="11" stroke="${detail}" stroke-width="3"/><circle cx="168" cy="80" r="11" stroke="${detail}" stroke-width="3"/>
      </svg>`;
    }
    if (bodyType === 'emergency') {
      return `<svg class="veh-svg-fallback" viewBox="0 0 220 110" fill="none" xmlns="http://www.w3.org/2000/svg">
        <path d="M24 72 L32 48 L66 36 H138 L170 48 L194 56 V72 Z" stroke="${stroke}" stroke-width="3.5" stroke-linejoin="round" fill="rgba(239,68,68,0.15)"/>
        <rect x="92" y="28" width="24" height="8" rx="3" fill="#3b82f6" stroke="#93c5fd" stroke-width="1.5"/>
        <circle cx="62" cy="76" r="12" stroke="${detail}" stroke-width="3"/><circle cx="160" cy="76" r="12" stroke="${detail}" stroke-width="3"/>
      </svg>`;
    }
    // Base passenger car / SUV silhouette
    return `<svg class="veh-svg-fallback" viewBox="0 0 220 110" fill="none" xmlns="http://www.w3.org/2000/svg">
      <path d="M26 72 L36 52 L72 36 H138 L168 50 L194 56 V72 Z" stroke="${stroke}" stroke-width="3.5" stroke-linejoin="round" fill="rgba(45,127,249,0.14)"/>
      <circle cx="64" cy="76" r="13" stroke="${detail}" stroke-width="3.2"/><circle cx="158" cy="76" r="13" stroke="${detail}" stroke-width="3.2"/>
    </svg>`;
  }

  // Preview image URL from the driving-simulator.blend repository
  function previewUrl(veh, file = '01_front34.jpg') {
    if (!veh.previewDir || !state.fleet) return null;
    return `${state.fleet.blendBaseUrl}/assets/${veh.previewDir}/${file}`;
  }

  // Load shared vehicle database and active language pack
  async function loadFleet() {
    if (state.fleet) return state.fleet;
    const res = await fetch(`data/vehicles.json?v=${ASSET_VER}`);
    if (!res.ok) throw new Error(`vehicles.json HTTP ${res.status}`);
    state.fleet = await res.json();
    return state.fleet;
  }

  async function loadLangData(lang) {
    if (state.langCache.has(lang)) return state.langCache.get(lang);
    const res = await fetch(`data/${lang}.json?v=${ASSET_VER}`);
    if (!res.ok) throw new Error(`${lang}.json HTTP ${res.status}`);
    const json = await res.json();
    state.langCache.set(lang, json);
    return json;
  }

  // Update header, metadata, sidebar, and hero section
  function renderChrome() {
    const d = state.data;
    document.documentElement.lang = d.lang;
    document.title = d.meta.title;
    const metaDesc = document.querySelector('meta[name="description"]');
    if (metaDesc) metaDesc.setAttribute('content', d.meta.description);

    document.getElementById('brand-sub').textContent = d.meta.brandSub;
    document.getElementById('btn-play').textContent = d.meta.playBtn;
    document.getElementById('btn-blend').textContent = d.meta.blendBtn;
    document.getElementById('btn-github').textContent = d.meta.githubBtn;
    document.getElementById('global-search').placeholder = d.meta.searchPlaceholder;
    document.getElementById('sidebar-label').textContent = d.meta.onThisPage;
    document.getElementById('footer-copy').textContent = d.meta.footerCopy;
    document.getElementById('footer-play').textContent = d.meta.playBtn;
    document.getElementById('footer-blend').textContent = d.meta.blendBtn;
    document.getElementById('footer-top').textContent = `${d.meta.backToTop} ↑`;
    document.getElementById('modal-copy-link').textContent = d.meta.copyLink;
    document.getElementById('modal-close').setAttribute('aria-label', d.meta.close);
    document.getElementById('mobile-menu-btn').setAttribute('aria-label', d.meta.menuToggle);
    updateThemeToggleUi();

    // Active language button
    document.querySelectorAll('.lang-btn').forEach((btn) => {
      const isAct = btn.dataset.lang === d.lang;
      btn.classList.toggle('active', isAct);
      btn.setAttribute('aria-current', isAct ? 'true' : 'false');
    });

    // Hero section
    document.getElementById('hero-eyebrow').textContent = d.hero.eyebrow;
    document.getElementById('hero-title').textContent = d.hero.title;
    document.getElementById('hero-lead').textContent = d.hero.lead;
    document.getElementById('cta-vehicles').textContent = d.hero.ctaVehicles;
    document.getElementById('cta-modes').textContent = d.hero.ctaModes;
    document.getElementById('hero-stats').innerHTML = d.hero.stats
      .map((s) => `<div class="stat-card"><div class="stat-val">${esc(s.value)}</div><div class="stat-lbl">${esc(s.label)}</div></div>`)
      .join('');

    // Sidebar section navigation
    const navEl = document.getElementById('sidebar-nav');
    navEl.innerHTML = SECTION_IDS.map((id) => {
      let pill = '';
      if (id === 'vehicles') pill = `<span class="sidebar-pill">${state.fleet.vehicles.length}</span>`;
      else if (id === 'world' && state.fleet.worldMetrics) pill = `<span class="sidebar-pill">${state.fleet.worldMetrics.landmarksTotal}+</span>`;
      else if (id === 'ui-map') pill = '<span class="sidebar-pill">M</span>';
      else if (id === 'rules') pill = '<span class="sidebar-pill">StVO</span>';
      else if (id === 'transit-watch') pill = '<span class="sidebar-pill">Live</span>';
      else if (id === 'tech') pill = '<span class="sidebar-pill">Stack</span>';
      else if (id === 'engine') pill = '<span class="sidebar-pill">C++26</span>';
      else if (id === 'faq' && d.articles.faq && d.articles.faq.items) pill = `<span class="sidebar-pill">${d.articles.faq.items.length} Q&amp;A</span>`;
      return `<a class="sidebar-link" data-section="${id}" href="#${id}"><span>${esc(d.nav[id])}</span>${pill}</a>`;
    }).join('');

    // Quick fleet category buttons in the sidebar
    const quickCats = document.getElementById('sidebar-quick-cats');
    quickCats.innerHTML = state.fleet.categories
      .map((cat) => `<button type="button" class="quick-cat-btn" data-quick-cat="${cat}">${esc(d.vehicleUi.categories[cat])}</button>`)
      .join('');

    quickCats.querySelectorAll('.quick-cat-btn').forEach((btn) => {
      btn.addEventListener('click', () => {
        state.category = btn.dataset.quickCat;
        renderFleetGrid();
        closeDrawer();
        const sec = document.getElementById('vehicles');
        if (sec) sec.scrollIntoView({ behavior: 'smooth' });
      });
    });
  }

  // Render clickable cross-links between related wiki sections
  function renderCrossLinks(ids) {
    const d = state.data;
    if (!d || !d.nav) return '';
    const links = ids
      .filter((id) => d.nav[id])
      .map((id) => `<a class="cross-link-pill" href="#${esc(id)}">→ ${esc(d.nav[id])}</a>`)
      .join('');
    return links ? `<div class="cross-link-bar">${links}</div>` : '';
  }

  // Generate HTML for all wiki articles
  function renderArticles() {
    const d = state.data;
    const f = state.fleet;
    const a = d.articles;

    const overviewHtml = `
      <section class="wiki-section" id="overview">
        <h2 class="section-heading">${esc(a.overview.title)}</h2>
        <p class="section-lead">${esc(a.overview.lead)}</p>
        ${renderGallery(a.overview.gallery, 2)}
        <div class="callout callout-gold">
          <div class="callout-title">${esc(a.overview.calloutTitle)}</div>
          <p>${esc(a.overview.calloutBody)}</p>
        </div>
        <h3 class="sub-heading">${esc(a.overview.licenceHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.overview.licenceHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${a.overview.licenceRows
                .map((r) => `<tr><td><strong>${esc(r[0])}</strong></td><td>${esc(r[1])}</td><td>${esc(r[2])}</td><td>${esc(r[3])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>
        <h3 class="sub-heading">${esc(a.overview.startHeading)}</h3>
        <ol class="step-list">
          ${a.overview.startSteps.map((st) => `<li>${esc(st)}</li>`).join('')}
        </ol>
      </section>
    `;

    const worldHtml = a.world ? `
      <section class="wiki-section" id="world">
        <h2 class="section-heading">${esc(a.world.title)}</h2>
        <p class="section-lead">${esc(a.world.lead)}</p>
        ${renderGallery(a.world.gallery, 3)}
        <div class="callout callout-gold">
          <div class="callout-title">${esc(a.world.calloutTitle)}</div>
          <p>${esc(a.world.calloutBody)}</p>
        </div>
        <h3 class="sub-heading">${esc(a.world.landmarksHeading)}</h3>
        <div class="card-grid-3">
          ${a.world.regions
            .map((r) => `<div class="info-card"><span class="mode-badge">${esc(r.count)}</span><h3>${esc(r.title)}</h3><p>${esc(r.body)}</p></div>`)
            .join('')}
        </div>
        <h3 class="sub-heading">${esc(a.world.streamingHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.world.streamingHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${a.world.streamingRows
                .map((r) => `<tr><td><strong>${esc(r[0])}</strong></td><td><code>${esc(r[1])}</code></td><td>${esc(r[2])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>
        <h3 class="sub-heading">${esc(a.world.pbrHeading)}</h3>
        <div class="card-grid-2">
          ${a.world.pbrCards
            .map((c) => `<div class="info-card"><h3>${esc(c.title)}</h3><p>${esc(c.body)}</p></div>`)
            .join('')}
        </div>
        ${renderCrossLinks(['ui-map', 'transit-watch', 'tech'])}
      </section>
    ` : '';

    const um = a['ui-map'];
    const uiMapHtml = um ? `
      <section class="wiki-section" id="ui-map">
        <h2 class="section-heading">${esc(um.title)}</h2>
        <p class="section-lead">${esc(um.lead)}</p>
        ${renderGallery(um.gallery, 2)}
        <div class="callout">
          <div class="callout-title">${esc(um.calloutTitle)}</div>
          <p>${esc(um.calloutBody)}</p>
        </div>

        <h3 class="sub-heading">${esc(um.pillarsHeading)}</h3>
        <div class="card-grid-2">
          ${um.pillars
            .map((p, idx) => `
              <article class="info-card" id="ui-map-card-${idx}">
                <span class="mode-badge">${esc(p.badge)}</span>
                <h3>${esc(p.title)}</h3>
                <div class="threshold-chip">${esc(p.spec)}</div>
                <p>${esc(p.body)}</p>
              </article>
            `)
            .join('')}
        </div>

        <h3 class="sub-heading">${esc(um.controlsHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${um.controlsHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${um.controlsRows
                .map((r) => `<tr><td><strong>${esc(r[0])}</strong></td><td><code>${esc(r[1])}</code></td><td>${esc(r[2])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>

        <h3 class="sub-heading">${esc(um.stepsHeading)}</h3>
        <ol class="step-list">
          ${um.steps.map((st) => `<li>${esc(st)}</li>`).join('')}
        </ol>
        ${renderCrossLinks(['world', 'transit-watch', 'autopilot', 'editor', 'graphics', 'faq'])}
      </section>
    ` : '';

    const vehiclesHtml = `
      <section class="wiki-section" id="vehicles">
        <h2 class="section-heading">${esc(a.vehicles.title)}</h2>
        <p class="section-lead">${esc(a.vehicles.lead)}</p>
        <div class="card-grid-3">
          ${a.vehicles.highlights
            .map((h) => `<div class="info-card"><h3>${esc(h.title)}</h3><p>${esc(h.body)}</p></div>`)
            .join('')}
        </div>

        <h3 class="sub-heading">${esc(d.vehicleUi.heading)}</h3>
        <p class="section-lead" style="margin-bottom:14px">${esc(d.vehicleUi.subtitle)}</p>

        <div class="fleet-controls">
          <div class="cat-filter-row" id="cat-filter-row" role="tablist"></div>
          <div class="fleet-toolbar">
            <input type="search" id="fleet-search" class="fleet-search" value="${esc(state.filterQuery)}" placeholder="${esc(d.vehicleUi.searchPlaceholder)}" />
            <label class="fleet-sort-wrap">
              <span>${esc(d.vehicleUi.sortLabel)}:</span>
              <select id="fleet-sort" class="fleet-sort">
                <option value="default">${esc(d.vehicleUi.sortDefault)}</option>
                <option value="name">${esc(d.vehicleUi.sortName)}</option>
                <option value="power">${esc(d.vehicleUi.sortPower)}</option>
                <option value="mass">${esc(d.vehicleUi.sortMass)}</option>
                <option value="speed">${esc(d.vehicleUi.sortSpeed)}</option>
              </select>
            </label>
          </div>
        </div>
        <div class="fleet-meta-bar">
          <span id="fleet-count"></span>
        </div>
        <div id="vehicle-grid" class="vehicle-grid"></div>

        <h3 class="sub-heading">${esc(a.vehicles.pedsHeading)}</h3>
        <p style="font-size:0.9rem;color:var(--text-soft)">${esc(a.vehicles.pedsNote)}</p>
        <div class="ped-chip-row">
          ${f.pedestrians.map((p) => `<span class="ped-chip"><strong>${esc(p.id)}</strong> · ${p.lod0Tris.toLocaleString()} tris</span>`).join('')}
          ${f.cutaways.map((c) => `<span class="ped-chip"><strong>${esc(c.id)}</strong> · ${c.lod0Tris.toLocaleString()} tris</span>`).join('')}
        </div>
      </section>
    `;

    const modesHtml = `
      <section class="wiki-section" id="modes">
        <h2 class="section-heading">${esc(a.modes.title)}</h2>
        <p class="section-lead">${esc(a.modes.lead)}</p>
        ${renderGallery(a.modes.gallery, 3)}
        <div class="card-grid-2">
          ${a.modes.cards
            .map((c) => `
              <article class="info-card" id="mode-${esc(c.id)}">
                <span class="mode-badge">${esc(c.badge)}</span>
                <h3>${esc(c.title)}</h3>
                <p>${esc(c.body)}</p>
                <ul class="tip-list">${c.tips.map((t) => `<li>${esc(t)}</li>`).join('')}</ul>
              </article>
            `)
            .join('')}
        </div>
      </section>
    `;

    const mechanicsHtml = `
      <section class="wiki-section" id="mechanics">
        <h2 class="section-heading">${esc(a.mechanics.title)}</h2>
        <p class="section-lead">${esc(a.mechanics.lead)}</p>
        ${renderGallery(a.mechanics.gallery, 2)}
        ${a.mechanics.damageModesHeading ? `
          <h3 class="sub-heading">${esc(a.mechanics.damageModesHeading)}</h3>
          <div class="table-wrap">
            <table>
              <thead><tr>${a.mechanics.damageModesHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
              <tbody>
                ${a.mechanics.damageModesRows
                  .map((r) => `<tr><td><strong>${esc(r[0])}</strong> <code>${esc(r[1])}</code></td><td>${esc(r[2])}</td><td>${esc(r[3])}</td></tr>`)
                  .join('')}
              </tbody>
            </table>
          </div>
          ${a.mechanics.damageModesCalloutTitle ? `
            <div class="callout callout-gold">
              <div class="callout-title">${esc(a.mechanics.damageModesCalloutTitle)}</div>
              <p>${esc(a.mechanics.damageModesCalloutBody)}</p>
            </div>
          ` : ''}
        ` : ''}
        ${a.mechanics.wearGuiHeading ? `
          <h3 class="sub-heading">${esc(a.mechanics.wearGuiHeading)}</h3>
          ${a.mechanics.wearGuiLead ? `<p class="section-lead" style="margin-bottom:14px">${esc(a.mechanics.wearGuiLead)}</p>` : ''}
          <div class="card-grid-2">
            ${(a.mechanics.wearGuiCards || [])
              .map((c, idx) => `
                <article class="info-card" id="mechanics-gui-${idx}">
                  <span class="mode-badge">${esc(c.badge)}</span>
                  <h3>${esc(c.title)}</h3>
                  ${c.spec ? `<div class="threshold-chip">${esc(c.spec)}</div>` : ''}
                  <p>${esc(c.body)}</p>
                </article>
              `)
              .join('')}
          </div>
        ` : ''}
        <div class="card-grid-2">
          ${a.mechanics.systems
            .map((s) => `
              <div class="info-card">
                <h3>${esc(s.name)}</h3>
                <div class="threshold-chip">${esc(s.thresholds)}</div>
                <p>${esc(s.desc)}</p>
              </div>
            `)
            .join('')}
        </div>
        <div class="callout callout-green">
          <div class="callout-title">${esc(a.mechanics.repairCalloutTitle)}</div>
          <p>${esc(a.mechanics.repairCalloutBody)}</p>
        </div>
      </section>
    `;

    const tuningHtml = `
      <section class="wiki-section" id="tuning">
        <h2 class="section-heading">${esc(a.tuning.title)}</h2>
        <p class="section-lead">${esc(a.tuning.lead)}</p>
        ${renderGallery(a.tuning.gallery, 2)}
        <div class="callout callout-gold">
          <div class="callout-title">${esc(a.tuning.w8HighlightTitle)}</div>
          <p>${esc(a.tuning.w8HighlightBody)}</p>
        </div>
        <h3 class="sub-heading">${esc(a.tuning.engineTableTitle)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.tuning.engineHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${f.tuningEngines
                .map((e) => `
                  <tr>
                    <td><strong>${esc(a.tuning.engineNames[e.id] || e.id)}</strong> <code>${esc(e.id)}</code></td>
                    <td>${esc(e.powerNote)}</td>
                    <td>${esc(e.torqueNote)}</td>
                    <td>${esc(e.rpmBonus)}</td>
                    <td>${esc(e.massDelta)}</td>
                    <td>${esc(e.awd ? a.tuning.awdYes : a.tuning.awdStock)}</td>
                  </tr>
                `)
                .join('')}
            </tbody>
          </table>
        </div>
        <h3 class="sub-heading">${esc(a.tuning.partsHeading)}</h3>
        <div class="card-grid-2">
          ${a.tuning.parts.map((p) => `<div class="info-card"><h3>${esc(p.name)}</h3><p>${esc(p.effect)}</p></div>`).join('')}
        </div>
      </section>
    `;

    const autopilotHtml = `
      <section class="wiki-section" id="autopilot">
        <h2 class="section-heading">${esc(a.autopilot.title)}</h2>
        <p class="section-lead">${esc(a.autopilot.lead)}</p>
        ${renderGallery(a.autopilot.gallery, 2)}
        <h3 class="sub-heading">${esc(a.autopilot.fullTitle)}</h3>
        <p style="font-size:0.93rem;color:var(--text-soft)">${esc(a.autopilot.fullBody)}</p>
        <h3 class="sub-heading">${esc(a.autopilot.semiTitle)}</h3>
        <p style="font-size:0.93rem;color:var(--text-soft);margin-bottom:10px">${esc(a.autopilot.semiBody)}</p>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.autopilot.semiTableHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${a.autopilot.semiRows
                .map((r) => `<tr><td><strong>${esc(r[0])}</strong></td><td>${esc(r[1])}</td><td>${esc(r[2])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>
        <h3 class="sub-heading">${esc(a.autopilot.flightTitle)}</h3>
        <p style="font-size:0.93rem;color:var(--text-soft)">${esc(a.autopilot.flightBody)}</p>
        ${a.autopilot.diagTitle ? `
          <h3 class="sub-heading">${esc(a.autopilot.diagTitle)}</h3>
          <p style="font-size:0.93rem;color:var(--text-soft);margin-bottom:10px">${esc(a.autopilot.diagBody)}</p>
          <div class="table-wrap">
            <table>
              <thead><tr>${a.autopilot.diagHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
              <tbody>
                ${a.autopilot.diagRows
                  .map((r) => `<tr><td><code>${esc(r[0])}</code></td><td>${esc(r[1])}</td></tr>`)
                  .join('')}
              </tbody>
            </table>
          </div>
        ` : ''}
        ${renderCrossLinks(['ui-map', 'graphics'])}
      </section>
    `;

    const editorHtml = `
      <section class="wiki-section" id="editor">
        <h2 class="section-heading">${esc(a.editor.title)}</h2>
        <p class="section-lead">${esc(a.editor.lead)}</p>
        ${renderGallery(a.editor.gallery, 2)}
        <div class="card-grid-2">
          ${a.editor.sections.map((s) => `<div class="info-card"><h3>${esc(s.title)}</h3><p>${esc(s.body)}</p></div>`).join('')}
        </div>
      </section>
    `;

    const graphicsHtml = `
      <section class="wiki-section" id="graphics">
        <h2 class="section-heading">${esc(a.graphics.title)}</h2>
        <p class="section-lead">${esc(a.graphics.lead)}</p>
        ${renderGallery(a.graphics.gallery, 2)}
        <h3 class="sub-heading">${esc(a.graphics.presetHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.graphics.presetHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${f.graphicsPresets
                .map((p) => `
                  <tr>
                    <td><strong>${esc(a.graphics.presetNames[p.id] || p.id)}</strong> <code>${esc(p.id)}</code></td>
                    <td>${esc(p.shadows)}</td>
                    <td>${p.viewM} m / ${p.farViewM ? (p.farViewM / 1000) + ' km' : '—'}</td>
                    <td>${esc(p.propDensity)}</td>
                    <td>${esc(p.polyhaven)}</td>
                    <td>${esc(p.exp3d)}</td>
                    <td>${esc(p.pixelCap)} · MSAA ${esc(p.msaa)}</td>
                    <td>${p.weatherFx ? '✓' : '—'}</td>
                  </tr>
                `)
                .join('')}
            </tbody>
          </table>
        </div>
        <h3 class="sub-heading">${esc(a.graphics.perfHeading)}</h3>
        <ul class="tip-list" style="margin-bottom:22px">
          ${a.graphics.perfTips.map((t) => `<li>${esc(t)}</li>`).join('')}
        </ul>

        ${a.graphics.uxHeading ? `
          <h3 class="sub-heading">${esc(a.graphics.uxHeading)}</h3>
          ${a.graphics.uxLead ? `<p class="section-lead" style="margin-bottom:14px">${esc(a.graphics.uxLead)}</p>` : ''}
          <div class="card-grid-2">
            ${(a.graphics.uxCards || [])
              .map((c, idx) => `
                <article class="info-card" id="graphics-ux-${idx}">
                  <span class="mode-badge">${esc(c.badge)}</span>
                  <h3>${esc(c.title)}</h3>
                  ${c.spec ? `<div class="threshold-chip">${esc(c.spec)}</div>` : ''}
                  <p>${esc(c.body)}</p>
                </article>
              `)
              .join('')}
          </div>
        ` : ''}

        <h3 class="sub-heading">${esc(a.graphics.controlsHeading)}</h3>
        <div class="control-tabs" id="control-tabs" role="tablist"></div>
        <div class="table-wrap" id="control-table-wrap"></div>
        <div class="callout" style="margin-top:16px">
          <p>${esc(a.graphics.devicesNote)}</p>
        </div>
        ${renderCrossLinks(['ui-map', 'tech'])}
      </section>
    `;

    const techHtml = a.tech ? `
      <section class="wiki-section" id="tech">
        <h2 class="section-heading">${esc(a.tech.title)}</h2>
        <p class="section-lead">${esc(a.tech.lead)}</p>
        <div class="callout">
          <div class="callout-title">${esc(a.tech.calloutTitle)}</div>
          <p>${esc(a.tech.calloutBody)}</p>
        </div>

        <h3 class="sub-heading">${esc(a.tech.matrixHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.tech.matrixHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${a.tech.matrixRows
                .map((r) => `<tr><td><strong>${esc(r[0])}</strong></td><td><code>${esc(r[1])}</code></td><td>${esc(r[2])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>

        <h3 class="sub-heading">${esc(a.tech.pillarsHeading)}</h3>
        <div class="card-grid-2">
          ${a.tech.pillars
            .map((p, idx) => `
              <article class="info-card" id="tech-pillar-${idx}">
                <span class="mode-badge">${esc(p.badge)}</span>
                <h3>${esc(p.title)}</h3>
                <div class="threshold-chip">${esc(p.spec)}</div>
                <p>${esc(p.body)}</p>
              </article>
            `)
            .join('')}
        </div>

        <h3 class="sub-heading">${esc(a.tech.pipelineHeading)}</h3>
        <ol class="step-list">
          ${a.tech.pipelineSteps.map((st) => `<li>${esc(st)}</li>`).join('')}
        </ol>
        ${a.tech.roadmapTitle ? `
          <div class="callout callout-green" id="tech-v4-roadmap">
            <div class="callout-title">${esc(a.tech.roadmapTitle)}</div>
            <p>${esc(a.tech.roadmapBody)}</p>
          </div>
        ` : ''}
      </section>
    ` : '';

    const engineHtml = a.engine ? `
      <section class="wiki-section" id="engine">
        <h2 class="section-heading">${esc(a.engine.title)}</h2>
        <p class="section-lead">${esc(a.engine.lead)}</p>
        ${renderGallery(a.engine.gallery, 2)}
        <div class="callout callout-gold">
          <div class="callout-title">${esc(a.engine.calloutTitle)}</div>
          <p>${esc(a.engine.calloutBody)}</p>
        </div>

        <h3 class="sub-heading">${esc(a.engine.targetsHeading)}</h3>
        <div class="card-grid-2">
          ${a.engine.targets
            .map((t) => `<div class="info-card"><span class="mode-badge">${esc(t.badge)}</span><h3>${esc(t.title)}</h3><p>${esc(t.body)}</p></div>`)
            .join('')}
        </div>

        <h3 class="sub-heading">${esc(a.engine.layersHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.engine.layersHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${a.engine.layersRows
                .map((r) => `<tr><td><code>${esc(r[0])}</code></td><td><strong>${esc(r[1])}</strong></td><td>${esc(r[2])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>

        <h3 class="sub-heading">${esc(a.engine.rendererHeading)}</h3>
        <div class="card-grid-2">
          ${a.engine.rendererCards
            .map((c) => `<div class="info-card"><h3>${esc(c.title)}</h3><div class="threshold-chip">${esc(c.spec)}</div><p>${esc(c.body)}</p></div>`)
            .join('')}
        </div>

        <h3 class="sub-heading">${esc(a.engine.frameHeading)}</h3>
        <ol class="step-list">
          ${a.engine.frameSteps.map((st) => `<li>${esc(st)}</li>`).join('')}
        </ol>

        <h3 class="sub-heading">${esc(a.engine.subsystemsHeading)}</h3>
        <div class="card-grid-2">
          ${a.engine.subsystemCards
            .map((c) => `<div class="info-card"><h3>${esc(c.title)}</h3><div class="threshold-chip">${esc(c.spec)}</div><p>${esc(c.body)}</p></div>`)
            .join('')}
        </div>
      </section>
    ` : '';

    const rulesHtml = a.rules ? `
      <section class="wiki-section" id="rules">
        <h2 class="section-heading">${esc(a.rules.title)}</h2>
        <p class="section-lead">${esc(a.rules.lead)}</p>
        ${renderGallery(a.rules.gallery, 2)}
        <div class="callout callout-gold">
          <div class="callout-title">${esc(a.rules.examCalloutTitle)}</div>
          <p>${esc(a.rules.examCalloutBody)}</p>
        </div>
        <h3 class="sub-heading">${esc(a.rules.drillsHeading)}</h3>
        <div class="card-grid-2">
          ${a.rules.drills
            .map((dr, idx) => `<div class="info-card" id="rules-drill-${idx}"><span class="mode-badge">${esc(dr.badge)}</span><h3>${esc(dr.title)}</h3><p>${esc(dr.body)}</p></div>`)
            .join('')}
        </div>
        ${a.rules.examRoutesHeading ? `
          <h3 class="sub-heading">${esc(a.rules.examRoutesHeading)}</h3>
          ${a.rules.examRoutesLead ? `<p class="section-lead" style="margin-bottom:14px">${esc(a.rules.examRoutesLead)}</p>` : ''}
          <div class="card-grid-2">
            ${(a.rules.examRoutes || [])
              .map((rt, idx) => `
                <article class="info-card" id="rules-route-${idx}">
                  <span class="mode-badge">${esc(rt.badge)}</span>
                  <h3>${esc(rt.title)}</h3>
                  ${rt.spec ? `<div class="threshold-chip">${esc(rt.spec)}</div>` : ''}
                  <p>${esc(rt.body)}</p>
                </article>
              `)
              .join('')}
          </div>
        ` : ''}
        ${a.rules.countriesHeading ? `
          <h3 class="sub-heading" id="country-rules">${esc(a.rules.countriesHeading)}</h3>
          ${a.rules.countriesLead ? `<p class="section-lead" style="margin-bottom:12px">${esc(a.rules.countriesLead)}</p>` : ''}
          <div class="table-wrap">
            <table>
              <thead><tr>${a.rules.countriesHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
              <tbody>
                ${a.rules.countriesRows
                  .map((r) => `<tr><td><strong>${esc(r[0])}</strong> <code>${esc(r[1])}</code></td><td><code>${esc(r[2])}</code></td><td>${esc(r[3])}</td><td>${esc(r[4])}</td></tr>`)
                  .join('')}
              </tbody>
            </table>
          </div>
        ` : ''}
        ${a.rules.bordersHeading ? `
          <h3 class="sub-heading" id="border-kpp">${esc(a.rules.bordersHeading)}</h3>
          ${a.rules.bordersLead ? `<p class="section-lead" style="margin-bottom:12px">${esc(a.rules.bordersLead)}</p>` : ''}
          <div class="table-wrap">
            <table>
              <thead><tr>${a.rules.bordersHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
              <tbody>
                ${a.rules.bordersRows
                  .map((r) => `<tr><td><strong>${esc(r[0])}</strong></td><td><code>${esc(r[1])}</code></td><td>${esc(r[2])}</td><td>${esc(r[3])}</td></tr>`)
                  .join('')}
              </tbody>
            </table>
          </div>
          ${a.rules.bordersCalloutTitle ? `
            <div class="callout">
              <div class="callout-title">${esc(a.rules.bordersCalloutTitle)}</div>
              <p>${esc(a.rules.bordersCalloutBody)}</p>
            </div>
          ` : ''}
        ` : ''}
        <h3 class="sub-heading">${esc(a.rules.violationsHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.rules.violationsHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${a.rules.violationsRows
                .map((r) => `<tr><td><strong>${esc(r[0])}</strong></td><td><code>${esc(r[1])}</code></td><td>${esc(r[2])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>
      </section>
    ` : '';

    const weatherHtml = a.weather ? `
      <section class="wiki-section" id="weather">
        <h2 class="section-heading">${esc(a.weather.title)}</h2>
        <p class="section-lead">${esc(a.weather.lead)}</p>
        ${renderGallery(a.weather.gallery, 2)}
        <h3 class="sub-heading">${esc(a.weather.gripHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.weather.gripHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${a.weather.gripRows
                .map((r) => `<tr><td><strong>${esc(r[0])}</strong></td><td><code>${esc(r[1])}</code></td><td>${esc(r[2])}</td><td>${esc(r[3])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>
        <h3 class="sub-heading">${esc(a.weather.servicesHeading)}</h3>
        <div class="card-grid-2">
          ${a.weather.serviceCards
            .map((c, idx) => `<div class="info-card" id="weather-card-${idx}"><span class="mode-badge">${esc(c.badge)}</span><h3>${esc(c.title)}</h3><p>${esc(c.body)}</p></div>`)
            .join('')}
        </div>
      </section>
    ` : '';

    const specialHtml = a.special ? `
      <section class="wiki-section" id="special">
        <h2 class="section-heading">${esc(a.special.title)}</h2>
        <p class="section-lead">${esc(a.special.lead)}</p>
        ${renderGallery(a.special.gallery, 3)}
        <div class="card-grid-2">
          ${a.special.manuals
            .map((m, idx) => `
              <div class="info-card" id="special-manual-${idx}">
                <span class="mode-badge">${esc(m.badge)}</span>
                <h3>${esc(m.title)}</h3>
                <p>${esc(m.summary)}</p>
                <ol class="op-steps">
                  ${(m.steps || []).map((st) => `<li>${esc(st)}</li>`).join('')}
                </ol>
              </div>
            `)
            .join('')}
        </div>
        ${a.special.transitHeading ? `
          <h3 class="sub-heading" id="public-transit">${esc(a.special.transitHeading)}</h3>
          <p class="section-lead" style="margin-bottom:14px">${esc(a.special.transitLead || '')}</p>
          ${renderGallery(a.special.transitGallery, 2)}
          <div class="card-grid-2">
            ${(a.special.transitCards || [])
              .map((c) => `<div class="info-card"><span class="mode-badge">${esc(c.badge)}</span><h3>${esc(c.title)}</h3><p>${esc(c.body)}</p></div>`)
              .join('')}
          </div>
        ` : ''}
      </section>
    ` : '';

    const tw = a['transit-watch'];
    const transitWatchHtml = tw ? `
      <section class="wiki-section" id="transit-watch">
        <h2 class="section-heading">${esc(tw.title)}</h2>
        <p class="section-lead">${esc(tw.lead)}</p>
        ${renderGallery(tw.gallery, 3)}
        <div class="callout callout-green">
          <div class="callout-title">${esc(tw.calloutTitle)}</div>
          <p>${esc(tw.calloutBody)}</p>
        </div>

        <h3 class="sub-heading">${esc(tw.modesHeading)}</h3>
        <div class="card-grid-2">
          ${tw.modes
            .map((m, idx) => `
              <article class="info-card" id="transit-watch-card-${idx}">
                <span class="mode-badge">${esc(m.badge)}</span>
                <h3>${esc(m.title)}</h3>
                <div class="threshold-chip">${esc(m.spec)}</div>
                <p>${esc(m.body)}</p>
              </article>
            `)
            .join('')}
        </div>

        <h3 class="sub-heading">${esc(tw.controlsHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${tw.controlsHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${tw.controlsRows
                .map((r) => `<tr><td><strong>${esc(r[0])}</strong></td><td><code>${esc(r[1])}</code></td><td>${esc(r[2])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>

        <h3 class="sub-heading">${esc(tw.stepsHeading)}</h3>
        <ol class="step-list">
          ${tw.steps.map((st) => `<li>${esc(st)}</li>`).join('')}
        </ol>
        ${renderCrossLinks(['ui-map', 'special'])}
      </section>
    ` : '';

    const faqHtml = a.faq ? `
      <section class="wiki-section" id="faq">
        <h2 class="section-heading">${esc(a.faq.title)}</h2>
        <p class="section-lead">${esc(a.faq.lead)}</p>
        <div class="card-grid-2">
          ${(a.faq.guides || [])
            .map((g, idx) => `<div class="info-card" id="faq-guide-${idx}"><span class="mode-badge">${esc(g.badge)}</span><h3>${esc(g.title)}</h3><p>${esc(g.body)}</p></div>`)
            .join('')}
        </div>
        <h3 class="sub-heading">${esc(a.faq.urlHeading)}</h3>
        <div class="table-wrap">
          <table>
            <thead><tr>${a.faq.urlHeaders.map((h) => `<th>${esc(h)}</th>`).join('')}</tr></thead>
            <tbody>
              ${a.faq.urlRows
                .map((r) => `<tr><td><code>${esc(r[0])}</code></td><td><code>${esc(r[1])}</code></td><td>${esc(r[2])}</td></tr>`)
                .join('')}
            </tbody>
          </table>
        </div>
        <h3 class="sub-heading">${esc(a.faq.qaHeading)}</h3>
        <div class="faq-toolbar">
          <input type="search" id="faq-filter" class="faq-filter-input" placeholder="${esc(a.faq.filterPlaceholder || d.meta.searchPlaceholder)}" aria-label="${esc(a.faq.qaHeading)}" />
        </div>
        <div class="faq-list" id="faq-list">
          ${a.faq.items
            .map((it, idx) => `
              <details class="faq-item" id="faq-item-${idx}" data-faq-text="${esc(`${it.cat} ${it.q} ${it.a}`).toLowerCase()}">
                <summary>
                  <span class="faq-q-left">
                    <span class="faq-cat">${esc(it.cat)}</span>
                    <span>${esc(it.q)}</span>
                  </span>
                </summary>
                <div class="faq-answer">${esc(it.a)}</div>
              </details>
            `)
            .join('')}
        </div>
        ${renderCrossLinks(['ui-map', 'transit-watch', 'tech'])}
      </section>
    ` : '';

    document.getElementById('wiki-content').innerHTML =
      overviewHtml + worldHtml + uiMapHtml + vehiclesHtml + modesHtml + rulesHtml + weatherHtml + specialHtml + transitWatchHtml + mechanicsHtml + tuningHtml + autopilotHtml + editorHtml + graphicsHtml + techHtml + engineHtml + faqHtml;

    bindFleetControls();
    bindFaqFilter();
    bindLightboxTriggers();
    renderFleetGrid();
    renderControlTabs();
    updateScrollSpy();
  }

  // Fullscreen image lightbox for section galleries
  function openLightbox(items, idx) {
    const lb = document.getElementById('wiki-lightbox');
    if (!lb || !items.length) return;
    state.lightboxItems = items;
    state.lightboxIdx = ((idx % items.length) + items.length) % items.length;
    const cur = state.lightboxItems[state.lightboxIdx];
    document.getElementById('lightbox-img').src = cur.src;
    document.getElementById('lightbox-img').alt = cur.cap;
    document.getElementById('lightbox-cap').textContent = cur.cap;
    const multi = items.length > 1;
    document.getElementById('lightbox-prev').hidden = !multi;
    document.getElementById('lightbox-next').hidden = !multi;
    lb.hidden = false;
    document.body.style.overflow = 'hidden';
  }

  function stepLightbox(delta) {
    if (!state.lightboxItems.length) return;
    openLightbox(state.lightboxItems, state.lightboxIdx + delta);
  }

  function closeLightbox() {
    const lb = document.getElementById('wiki-lightbox');
    if (!lb || lb.hidden) return;
    lb.hidden = true;
    document.body.style.overflow = state.activeVehicleId ? 'hidden' : '';
    state.lightboxItems = [];
    state.lightboxIdx = -1;
  }

  function bindLightboxTriggers() {
    document.querySelectorAll('.media-grid').forEach((grid) => {
      const cards = Array.from(grid.querySelectorAll('.media-card'));
      const items = cards.map((c) => ({ src: c.dataset.lightboxSrc || '', cap: c.dataset.lightboxCap || '' }));
      cards.forEach((card, idx) => {
        const trigger = () => openLightbox(items, idx);
        card.addEventListener('click', trigger);
        card.addEventListener('keydown', (e) => {
          if (e.key === 'Enter' || e.key === ' ') {
            e.preventDefault();
            trigger();
          }
        });
      });
    });
  }

  // Live filter inside the Q&A / FAQ accordion
  function bindFaqFilter() {
    const inp = document.getElementById('faq-filter');
    if (!inp) return;
    inp.addEventListener('input', () => {
      const q = inp.value.trim().toLowerCase();
      document.querySelectorAll('#faq-list .faq-item').forEach((el) => {
        const match = !q || (el.dataset.faqText || '').includes(q);
        el.hidden = !match;
        if (q && match) el.open = true;
      });
    });
  }

  // Count vehicles per category
  function categoryCounts() {
    const counts = { all: state.fleet.vehicles.length };
    for (const c of state.fleet.categories) counts[c] = 0;
    for (const v of state.fleet.vehicles) counts[v.category] = (counts[v.category] || 0) + 1;
    return counts;
  }

  // Bind encyclopedia filter event handlers
  function bindFleetControls() {
    const searchInput = document.getElementById('fleet-search');
    const sortSel = document.getElementById('fleet-sort');
    if (sortSel) sortSel.value = state.sortBy;

    if (searchInput) {
      searchInput.addEventListener('input', (e) => {
        state.filterQuery = e.target.value;
        renderFleetGrid();
      });
    }
    if (sortSel) {
      sortSel.addEventListener('change', (e) => {
        state.sortBy = e.target.value;
        renderFleetGrid();
      });
    }
  }

  // Render category buttons and fleet vehicle cards
  function renderFleetGrid() {
    const d = state.data;
    const ui = d.vehicleUi;
    const counts = categoryCounts();
    const row = document.getElementById('cat-filter-row');
    if (row) {
      const cats = ['all', ...state.fleet.categories];
      row.innerHTML = cats
        .map((c) => `<button type="button" class="cat-pill ${state.category === c ? 'active' : ''}" data-cat="${c}" role="tab" aria-selected="${state.category === c}">${esc(ui.categories[c])} <span class="cat-count">${counts[c] || 0}</span></button>`)
        .join('');
      row.querySelectorAll('.cat-pill').forEach((btn) => {
        btn.addEventListener('click', () => {
          state.category = btn.dataset.cat;
          renderFleetGrid();
        });
      });
    }

    const q = state.filterQuery.trim().toLowerCase();
    let list = state.fleet.vehicles.filter((v) => {
      if (state.category !== 'all' && v.category !== state.category) return false;
      if (!q) return true;
      const note = d.vehicleNotes[v.id] || {};
      const hay = [
        v.id,
        v.name,
        v.manufacturer,
        v.years,
        v.engine,
        v.licence,
        v.drivetrain,
        ui.categories[v.category],
        ui.bodyTypes[v.bodyType],
        ...(v.tags || []),
        note.where || '',
        note.note || '',
      ].join(' ').toLowerCase();
      return hay.includes(q);
    });

    if (state.sortBy === 'name') {
      list = [...list].sort((a, b) => a.name.localeCompare(b.name));
    } else if (state.sortBy === 'power') {
      list = [...list].sort((a, b) => (b.powerPs || 0) - (a.powerPs || 0));
    } else if (state.sortBy === 'mass') {
      list = [...list].sort((a, b) => (b.massKg || 0) - (a.massKg || 0));
    } else if (state.sortBy === 'speed') {
      list = [...list].sort((a, b) => (b.topSpeedKmh || 0) - (a.topSpeedKmh || 0));
    }

    const countEl = document.getElementById('fleet-count');
    if (countEl) {
      countEl.textContent = ui.showingCount
        .replace('{shown}', String(list.length))
        .replace('{total}', String(state.fleet.vehicles.length));
    }

    const grid = document.getElementById('vehicle-grid');
    if (!grid) return;

    if (!list.length) {
      grid.innerHTML = `<div class="empty-state" style="grid-column:1/-1"><p>${esc(ui.emptyState)}</p><button type="button" class="btn btn-sm" id="reset-fleet-btn">${esc(ui.resetFilters)}</button></div>`;
      const resetBtn = document.getElementById('reset-fleet-btn');
      if (resetBtn) {
        resetBtn.addEventListener('click', () => {
          state.category = 'all';
          state.filterQuery = '';
          const inp = document.getElementById('fleet-search');
          if (inp) inp.value = '';
          renderFleetGrid();
        });
      }
      return;
    }

    grid.innerHTML = list
      .map((v) => {
        const img = v.localThumb || previewUrl(v);
        const media = img
          ? `<img src="${esc(img)}" alt="${esc(v.name)}" loading="lazy" data-fallback-body="${esc(v.bodyType)}" />`
          : svgSilhouette(v.bodyType);
        const psText = v.powerPs ? `${v.powerPs} PS` : '—';
        const spdText = v.topSpeedKmh ? `${v.topSpeedKmh} km/h` : '—';
        const massText = v.massKg ? `${v.massKg.toLocaleString()} kg` : '—';
        return `
          <button type="button" class="veh-card" data-veh-id="${esc(v.id)}">
            <div class="veh-thumb">
              ${media}
              <div class="veh-thumb-badges">
                <span class="mini-badge badge-licence">${esc(v.licence)}</span>
                <span class="mini-badge ${v.drivable ? 'badge-drivable' : 'badge-ai'}">${esc(v.drivable ? ui.badges.drivable : ui.badges.aiScene)}</span>
              </div>
            </div>
            <div class="veh-body">
              <div class="veh-title">${esc(v.name)}</div>
              <div class="veh-sub">${esc(ui.bodyTypes[v.bodyType] || v.bodyType)} · ${esc(v.years)}</div>
              <div class="veh-specs-mini">
                <div class="mini-spec"><span class="mini-spec-v">${esc(psText)}</span><span class="mini-spec-k">PS</span></div>
                <div class="mini-spec"><span class="mini-spec-v">${esc(spdText)}</span><span class="mini-spec-k">Max</span></div>
                <div class="mini-spec"><span class="mini-spec-v">${esc(massText)}</span><span class="mini-spec-k">Mass</span></div>
              </div>
            </div>
          </button>
        `;
      })
      .join('');

    // Replace broken external image with a vector silhouette
    grid.querySelectorAll('img[data-fallback-body]').forEach((imgEl) => {
      imgEl.addEventListener('error', () => {
        const parent = imgEl.parentElement;
        if (!parent) return;
        const body = imgEl.dataset.fallbackBody || 'saloon';
        imgEl.remove();
        parent.insertAdjacentHTML('afterbegin', svgSilhouette(body));
      }, { once: true });
    });

    grid.querySelectorAll('.veh-card').forEach((card) => {
      card.addEventListener('click', () => openVehicleModal(card.dataset.vehId, true));
    });
  }

  // Controls and keybindings reference tabs
  function renderControlTabs() {
    const g = state.data.articles.graphics;
    const tabsEl = document.getElementById('control-tabs');
    const wrapEl = document.getElementById('control-table-wrap');
    if (!tabsEl || !wrapEl) return;

    const keys = Object.keys(g.controlTabs);
    if (!keys.includes(state.controlTab)) state.controlTab = keys[0];

    tabsEl.innerHTML = keys
      .map((k) => `<button type="button" class="control-tab ${state.controlTab === k ? 'active' : ''}" data-ctab="${k}" role="tab" aria-selected="${state.controlTab === k}">${esc(g.controlTabs[k])}</button>`)
      .join('');

    tabsEl.querySelectorAll('.control-tab').forEach((btn) => {
      btn.addEventListener('click', () => {
        state.controlTab = btn.dataset.ctab;
        renderControlTabs();
      });
    });

    const rows = g.controls[state.controlTab] || [];
    wrapEl.innerHTML = `
      <table>
        <tbody>
          ${rows.map((r) => `<tr><td style="width:240px"><kbd>${esc(r[0])}</kbd></td><td>${esc(r[1])}</td></tr>`).join('')}
        </tbody>
      </table>
    `;
  }

  // Detailed vehicle specifications modal
  function openVehicleModal(vehId, pushHash = false) {
    const veh = state.fleet.vehicles.find((v) => v.id === vehId);
    if (!veh) return;
    state.activeVehicleId = veh.id;

    if (pushHash) {
      try {
        window.history.replaceState(null, '', `${window.location.pathname}${window.location.search}#vehicles/${veh.id}`);
      } catch (_) {}
    }

    const d = state.data;
    const ui = d.vehicleUi;
    const f = ui.fields;
    const note = d.vehicleNotes[veh.id] || { where: '', note: '' };

    document.getElementById('modal-title').textContent = veh.name;
    document.getElementById('modal-subtitle').textContent = `${veh.manufacturer} · ${ui.bodyTypes[veh.bodyType] || veh.bodyType} · ${veh.years}`;

    const badges = [
      `<span class="mini-badge badge-licence">${esc(veh.licence)}</span>`,
      `<span class="mini-badge ${veh.drivable ? 'badge-drivable' : 'badge-ai'}">${esc(veh.drivable ? ui.badges.drivable : ui.badges.aiScene)}</span>`,
    ];
    if (veh.lod0Tris) badges.push(`<span class="mini-badge badge-licence">${esc(ui.badges.glb)} · ${veh.lod0Tris.toLocaleString()} tris</span>`);
    document.getElementById('modal-badges').innerHTML = badges.join('');

    // Studio render gallery (local + remote angles) or SVG silhouette fallback
    let galleryItems = [];
    if (veh.previewDir) {
      galleryItems = GALLERY_FILES.map((file, idx) => ({
        src: idx === 0 && veh.localThumb ? veh.localThumb : previewUrl(veh, file),
        label: ui.galleryViews[file] || file,
      }));
    } else if (Array.isArray(veh.localGallery) && veh.localGallery.length) {
      galleryItems = veh.localGallery.map((item) => ({
        src: item.file,
        label: ui.galleryViews[item.label] || item.label,
      }));
    } else if (veh.localThumb) {
      galleryItems = [{ src: veh.localThumb, label: ui.galleryViews.front34 || veh.name }];
    }

    let galleryHtml = '';
    if (galleryItems.length) {
      const thumbsHtml = galleryItems.length > 1
        ? `
          <div class="modal-thumbs" id="modal-thumbs">
            ${galleryItems.map((item, idx) => `
              <button type="button" class="modal-thumb-btn ${idx === 0 ? 'active' : ''}" data-idx="${idx}" data-img="${esc(item.src)}">
                <img src="${esc(item.src)}" alt="${esc(item.label)}" loading="lazy" />
                <span>${esc(item.label)}</span>
              </button>
            `).join('')}
          </div>
        `
        : '';
      galleryHtml = `
        <div class="modal-gallery">
          <div class="modal-stage" id="modal-stage">
            <img id="modal-stage-img" src="${esc(galleryItems[0].src)}" alt="${esc(veh.name)}" data-idx="0" data-fallback-body="${esc(veh.bodyType)}" />
          </div>
          ${thumbsHtml}
        </div>
      `;
    } else {
      galleryHtml = `
        <div class="modal-gallery">
          <div class="modal-stage">${svgSilhouette(veh.bodyType)}</div>
          <p style="font-size:0.82rem;color:var(--text-muted)">${esc(f.noPreviewNote)}</p>
        </div>
      `;
    }

    // Technical specifications block
    const specs = [
      [f.engine, veh.engine],
      [f.power, veh.powerPs ? `${veh.powerPs} PS` : '—'],
      veh.powersPs && veh.powersPs.length > 1 ? [f.powers, veh.powersPs.map((p) => `${p} PS`).join(' · ')] : null,
      veh.torqueNm ? [f.torque, `${veh.torqueNm} N·m`] : null,
      [f.gearbox, veh.gearbox],
      [f.drivetrain, veh.drivetrain],
      [f.mass, veh.massKg ? `${veh.massKg.toLocaleString()} kg` : '—'],
      [f.topSpeed, veh.topSpeedKmh ? `${veh.topSpeedKmh} km/h` : '—'],
      veh.accel0100 ? [f.accel, `${veh.accel0100} s`] : null,
      [f.dimensions, `${veh.lengthM} × ${veh.widthM} × ${veh.heightM} m`],
      veh.wheelbaseM ? [f.wheelbase, `${veh.wheelbaseM} m`] : null,
      veh.turningM ? [f.turning, `${veh.turningM} m`] : null,
      veh.trafficShare ? [f.trafficShare, `${veh.trafficShare}`] : null,
      veh.lod0Tris ? [f.lod0, `${veh.lod0Tris.toLocaleString()} tris (${veh.manifestId})`] : null,
    ].filter(Boolean);

    if (veh.speedCaps) {
      const parts = [];
      if (veh.speedCaps.rural) parts.push(`${f.rural}: ${veh.speedCaps.rural} km/h`);
      if (veh.speedCaps.motorway) parts.push(`${f.motorway}: ${veh.speedCaps.motorway} km/h`);
      if (veh.speedCaps.governed) parts.push(`${f.governed}: ${veh.speedCaps.governed} km/h`);
      if (parts.length) specs.push([f.speedCaps, parts.join(' · ')]);
    }

    let extraHtml = '';
    if (veh.offroadExtra) {
      const o = veh.offroadExtra;
      extraHtml = `
        <div>
          <h3 class="sub-heading" style="margin-top:0">${esc(f.offroadSpecs)}</h3>
          <div class="spec-grid">
            <div class="spec-box"><div class="spec-box-k">${esc(f.winch)}</div><div class="spec-box-v">${o.winchKn} kN</div></div>
            <div class="spec-box"><div class="spec-box-k">${esc(f.snorkel)}</div><div class="spec-box-v">${o.snorkelM} m</div></div>
            <div class="spec-box"><div class="spec-box-k">${esc(f.lowRange)}</div><div class="spec-box-v">${o.lowRatio}:1</div></div>
            <div class="spec-box"><div class="spec-box-k">${esc(f.travel)}</div><div class="spec-box-v">${Math.round(o.travelM * 100)} cm</div></div>
          </div>
        </div>
      `;
    } else if (veh.aircraftExtra) {
      const x = veh.aircraftExtra;
      extraHtml = `
        <div>
          <h3 class="sub-heading" style="margin-top:0">${esc(f.aircraftSpecs)}</h3>
          <div class="spec-grid">
            <div class="spec-box"><div class="spec-box-k">${esc(f.wingArea)}</div><div class="spec-box-v">${x.wingAreaM2} m²</div></div>
            <div class="spec-box"><div class="spec-box-k">${esc(f.stallClean)}</div><div class="spec-box-v">${x.stallCleanKmh} km/h</div></div>
            <div class="spec-box"><div class="spec-box-k">${esc(f.stallFlaps)}</div><div class="spec-box-v">${x.stallFlapsKmh} km/h</div></div>
            <div class="spec-box"><div class="spec-box-k">${esc(f.rotate)}</div><div class="spec-box-v">${x.rotateKmh} km/h</div></div>
            <div class="spec-box"><div class="spec-box-k">${esc(f.cruise)}</div><div class="spec-box-v">${x.cruiseKmh} km/h</div></div>
            <div class="spec-box"><div class="spec-box-k">${esc(f.vne)}</div><div class="spec-box-v">${x.vneKmh} km/h</div></div>
            <div class="spec-box"><div class="spec-box-k">${esc(f.fuel)}</div><div class="spec-box-v">${x.fuelL} L</div></div>
          </div>
        </div>
      `;
    }

    const showcaseUrl = veh.previewDir
      ? `${state.fleet.blendBaseUrl}/?lang=${d.lang}#showcases`
      : state.fleet.blendRepoUrl;

    document.getElementById('modal-body').innerHTML = `
      ${galleryHtml}
      <div class="modal-notes">
        <div class="info-card"><h3>${esc(f.whereFound)}</h3><p>${esc(note.where)}</p></div>
        <div class="info-card"><h3>${esc(f.highlights)}</h3><p>${esc(note.note)}</p></div>
      </div>
      <div class="spec-grid">
        ${specs.map(([k, v]) => `<div class="spec-box"><div class="spec-box-k">${esc(k)}</div><div class="spec-box-v">${esc(v)}</div></div>`).join('')}
      </div>
      ${extraHtml}
      <div class="modal-footer-links">
        <a class="btn btn-primary btn-sm" href="${esc(showcaseUrl)}" target="_blank" rel="noopener">${esc(veh.previewDir ? f.openBlendShowcase : f.openBlendRepo)}</a>
      </div>
    `;

    // Switch camera angles in the modal gallery & allow fullscreen lightbox zoom
    const stageImg = document.getElementById('modal-stage-img');
    if (stageImg) {
      stageImg.addEventListener('error', () => {
        const st = document.getElementById('modal-stage');
        if (st) st.innerHTML = svgSilhouette(veh.bodyType);
      }, { once: true });
      stageImg.addEventListener('click', () => {
        if (!galleryItems.length) return;
        const curIdx = parseInt(stageImg.dataset.idx || '0', 10) || 0;
        openLightbox(galleryItems.map((it) => ({ src: it.src, cap: `${veh.name} — ${it.label}` })), curIdx);
      });
    }
    document.querySelectorAll('#modal-thumbs .modal-thumb-btn').forEach((btn) => {
      btn.addEventListener('click', () => {
        const img = document.getElementById('modal-stage-img');
        if (img) {
          img.src = btn.dataset.img;
          img.dataset.idx = btn.dataset.idx || '0';
        }
        document.querySelectorAll('#modal-thumbs .modal-thumb-btn').forEach((b) => b.classList.remove('active'));
        btn.classList.add('active');
      });
    });

    const modal = document.getElementById('vehicle-modal');
    modal.hidden = false;
    document.body.style.overflow = 'hidden';
  }

  function closeVehicleModal() {
    const modal = document.getElementById('vehicle-modal');
    if (modal.hidden) return;
    modal.hidden = true;
    document.body.style.overflow = '';
    state.activeVehicleId = null;
    if (window.location.hash.startsWith('#vehicles/')) {
      try {
        window.history.replaceState(null, '', `${window.location.pathname}${window.location.search}#vehicles`);
      } catch (_) {}
    }
  }

  // Global quick search across articles and the full fleet
  function setupGlobalSearch() {
    const input = document.getElementById('global-search');
    const dd = document.getElementById('search-dropdown');

    function closeDropdown() {
      dd.hidden = true;
      dd.innerHTML = '';
    }

    input.addEventListener('input', () => {
      const q = input.value.trim().toLowerCase();
      if (!q || !state.data || !state.fleet) {
        closeDropdown();
        return;
      }

      const hits = [];
      const words = q.split(/\s+/).filter(Boolean);
      const matchesAll = (txt) => words.every((w) => txt.includes(w));

      // 1. Direct Q&A / FAQ hits (highest priority when asking a question!)
      if (state.data.articles.faq && Array.isArray(state.data.articles.faq.items)) {
        state.data.articles.faq.items.forEach((it, idx) => {
          const blob = `${it.cat} ${it.q} ${it.a}`.toLowerCase();
          if (matchesAll(blob)) {
            hits.push({
              type: 'faq',
              id: `faq-item-${idx}`,
              title: it.q,
              sub: it.a.slice(0, 96) + '…',
              tag: `Q&A · ${it.cat}`,
            });
          }
        });
      }

      // 2. Operator manuals & deep topic cards (rules drills, weather services, heavy ops)
      if (state.data.articles.special && Array.isArray(state.data.articles.special.manuals)) {
        state.data.articles.special.manuals.forEach((m, idx) => {
          const blob = `${m.badge} ${m.title} ${m.summary} ${(m.steps || []).join(' ')}`.toLowerCase();
          if (matchesAll(blob)) {
            hits.push({
              type: 'anchor',
              id: `special-manual-${idx}`,
              title: m.title,
              sub: m.summary.slice(0, 92) + '…',
              tag: m.badge,
            });
          }
        });
      }
      if (state.data.articles.weather && Array.isArray(state.data.articles.weather.serviceCards)) {
        state.data.articles.weather.serviceCards.forEach((c, idx) => {
          const blob = `${c.badge} ${c.title} ${c.body}`.toLowerCase();
          if (matchesAll(blob)) {
            hits.push({
              type: 'anchor',
              id: `weather-card-${idx}`,
              title: c.title,
              sub: c.body.slice(0, 92) + '…',
              tag: c.badge,
            });
          }
        });
      }
      if (state.data.articles['ui-map'] && Array.isArray(state.data.articles['ui-map'].pillars)) {
        state.data.articles['ui-map'].pillars.forEach((p, idx) => {
          const blob = `${p.badge} ${p.title} ${p.spec} ${p.body}`.toLowerCase();
          if (matchesAll(blob)) {
            hits.push({
              type: 'anchor',
              id: `ui-map-card-${idx}`,
              title: p.title,
              sub: p.body.slice(0, 92) + '…',
              tag: p.badge,
            });
          }
        });
      }
      if (state.data.articles['transit-watch'] && Array.isArray(state.data.articles['transit-watch'].modes)) {
        state.data.articles['transit-watch'].modes.forEach((m, idx) => {
          const blob = `${m.badge} ${m.title} ${m.spec} ${m.body}`.toLowerCase();
          if (matchesAll(blob)) {
            hits.push({
              type: 'anchor',
              id: `transit-watch-card-${idx}`,
              title: m.title,
              sub: m.body.slice(0, 92) + '…',
              tag: m.badge,
            });
          }
        });
      }
      if (state.data.articles.tech && Array.isArray(state.data.articles.tech.pillars)) {
        state.data.articles.tech.pillars.forEach((p, idx) => {
          const blob = `${p.badge} ${p.title} ${p.spec} ${p.body}`.toLowerCase();
          if (matchesAll(blob)) {
            hits.push({
              type: 'anchor',
              id: `tech-pillar-${idx}`,
              title: p.title,
              sub: p.body.slice(0, 92) + '…',
              tag: p.badge,
            });
          }
        });
      }
      if (state.data.articles.rules && Array.isArray(state.data.articles.rules.examRoutes)) {
        state.data.articles.rules.examRoutes.forEach((rt, idx) => {
          const blob = `${rt.badge} ${rt.title} ${rt.spec || ''} ${rt.body}`.toLowerCase();
          if (matchesAll(blob)) {
            hits.push({
              type: 'anchor',
              id: `rules-route-${idx}`,
              title: rt.title,
              sub: rt.body.slice(0, 92) + '…',
              tag: rt.badge,
            });
          }
        });
      }
      if (state.data.articles.mechanics && Array.isArray(state.data.articles.mechanics.wearGuiCards)) {
        state.data.articles.mechanics.wearGuiCards.forEach((c, idx) => {
          const blob = `${c.badge} ${c.title} ${c.spec || ''} ${c.body}`.toLowerCase();
          if (matchesAll(blob)) {
            hits.push({
              type: 'anchor',
              id: `mechanics-gui-${idx}`,
              title: c.title,
              sub: c.body.slice(0, 92) + '…',
              tag: c.badge,
            });
          }
        });
      }
      if (state.data.articles.graphics && Array.isArray(state.data.articles.graphics.uxCards)) {
        state.data.articles.graphics.uxCards.forEach((c, idx) => {
          const blob = `${c.badge} ${c.title} ${c.spec || ''} ${c.body}`.toLowerCase();
          if (matchesAll(blob)) {
            hits.push({
              type: 'anchor',
              id: `graphics-ux-${idx}`,
              title: c.title,
              sub: c.body.slice(0, 92) + '…',
              tag: c.badge,
            });
          }
        });
      }

      // 3. Search across all 17 article sections (including nested tables, tips, and technical terms)
      for (const id of SECTION_IDS) {
        const art = state.data.articles[id];
        if (!art) continue;
        const blob = `${state.data.nav[id]} ${JSON.stringify(art)}`.toLowerCase();
        if (matchesAll(blob)) {
          hits.push({
            type: 'section',
            id,
            title: art.title,
            sub: art.lead.slice(0, 88) + '…',
            tag: state.data.nav[id],
          });
        }
      }

      // 4. Search across all 61 vehicles
      for (const v of state.fleet.vehicles) {
        const note = state.data.vehicleNotes[v.id] || {};
        const blob = `${v.id} ${v.name} ${v.manufacturer} ${v.engine} ${v.licence} ${(v.tags || []).join(' ')} ${note.where || ''} ${note.note || ''}`.toLowerCase();
        if (matchesAll(blob)) {
          hits.push({
            type: 'vehicle',
            id: v.id,
            title: v.name,
            sub: `${v.engine} · ${v.licence}`,
            tag: state.data.vehicleUi.categories[v.category],
          });
        }
      }

      if (!hits.length) {
        dd.innerHTML = `<div class="search-empty">${esc(state.data.meta.searchNoResults)}</div>`;
      } else {
        dd.innerHTML = hits.slice(0, 14).map((h) => `
          <button type="button" class="search-hit" data-hit-type="${h.type}" data-hit-id="${esc(h.id)}">
            <div>
              <div class="search-hit-title">${esc(h.title)}</div>
              <div class="search-hit-sub">${esc(h.sub)}</div>
            </div>
            <span class="search-hit-tag">${esc(h.tag)}</span>
          </button>
        `).join('');

        dd.querySelectorAll('.search-hit').forEach((btn) => {
          btn.addEventListener('click', () => {
            closeDropdown();
            input.value = '';
            if (btn.dataset.hitType === 'vehicle') {
              openVehicleModal(btn.dataset.hitId, true);
            } else {
              const target = document.getElementById(btn.dataset.hitId);
              if (target) {
                if (target.tagName === 'DETAILS') {
                  target.hidden = false;
                  target.open = true;
                }
                target.scrollIntoView({ behavior: 'smooth', block: 'center' });
                target.classList.remove('search-highlight');
                void target.offsetWidth;
                target.classList.add('search-highlight');
              }
            }
          });
        });
      }
      dd.hidden = false;
    });

    document.addEventListener('click', (e) => {
      if (!document.getElementById('global-search-wrap').contains(e.target)) closeDropdown();
    });

    document.addEventListener('keydown', (e) => {
      if (e.key === '/' && document.activeElement !== input && !['INPUT', 'TEXTAREA', 'SELECT'].includes(document.activeElement?.tagName)) {
        e.preventDefault();
        input.focus();
      } else if (e.key === 'Escape') {
        closeDropdown();
        if (state.lightboxIdx >= 0) {
          closeLightbox();
        } else {
          closeVehicleModal();
          closeDrawer();
        }
      } else if (state.lightboxIdx >= 0 && e.key === 'ArrowLeft') {
        stepLightbox(-1);
      } else if (state.lightboxIdx >= 0 && e.key === 'ArrowRight') {
        stepLightbox(1);
      }
    });
  }

  // Mobile sidebar drawer
  function openDrawer() {
    document.getElementById('wiki-sidebar').classList.add('open');
    document.getElementById('drawer-backdrop').hidden = false;
    document.getElementById('mobile-menu-btn').setAttribute('aria-expanded', 'true');
  }

  function closeDrawer() {
    document.getElementById('wiki-sidebar').classList.remove('open');
    document.getElementById('drawer-backdrop').hidden = true;
    document.getElementById('mobile-menu-btn').setAttribute('aria-expanded', 'false');
  }

  // Keep CSS --header-h matched to the sticky header height without ResizeObserver feedback loops
  let lastHeaderHeight = 0;
  let headerSyncRaf = 0;
  function syncHeaderHeightNow() {
    headerSyncRaf = 0;
    const header = document.getElementById('top');
    if (!header) return;
    const h = Math.max(48, Math.min(220, Math.round(header.offsetHeight)));
    if (Math.abs(h - lastHeaderHeight) >= 2) {
      lastHeaderHeight = h;
      document.documentElement.style.setProperty('--header-h', `${h}px`);
    }
  }
  function syncHeaderHeight() {
    if (headerSyncRaf) return;
    if (typeof window.requestAnimationFrame === 'function') {
      headerSyncRaf = window.requestAnimationFrame(syncHeaderHeightNow);
    } else {
      syncHeaderHeightNow();
    }
  }

  // Highlight active section while scrolling (scrollspy)
  function updateScrollSpy() {
    const header = document.getElementById('top');
    const offset = (header ? header.getBoundingClientRect().height : 66) + 54;
    let activeId = SECTION_IDS[0];
    for (const id of SECTION_IDS) {
      const el = document.getElementById(id);
      if (el && el.getBoundingClientRect().top <= offset) activeId = id;
    }
    document.querySelectorAll('.sidebar-link').forEach((link) => {
      link.classList.toggle('active', link.dataset.section === activeId);
    });
  }

  // Handle hash links (#vehicles/<id> or #<section>)
  function handleHashRoute() {
    const raw = (window.location.hash || '').replace(/^#/, '');
    if (raw.startsWith('vehicles/')) {
      const id = raw.slice('vehicles/'.length);
      if (state.fleet && state.fleet.vehicles.some((v) => v.id === id)) {
        openVehicleModal(id, false);
        return;
      }
    }
    if (SECTION_IDS.includes(raw)) {
      const el = document.getElementById(raw);
      if (el) el.scrollIntoView();
    }
  }

  // Switch UI and article language
  async function setLanguage(lang, save = true) {
    if (!SUPPORTED_LANGS.includes(lang)) lang = 'en';
    state.lang = lang;
    if (save) persistLang(lang);
    state.data = await loadLangData(lang);
    renderChrome();
    syncHeaderHeight();
    renderArticles();
    if (state.activeVehicleId) openVehicleModal(state.activeVehicleId, false);
  }

  // Initialize SPA
  async function init() {
    setupThemeControls();
    syncHeaderHeight();
    try {
      window.addEventListener('resize', syncHeaderHeight, { passive: true });
      if (document.fonts && document.fonts.ready) {
        document.fonts.ready.then(syncHeaderHeight).catch(() => {});
      }
    } catch (_) {}
    try {
      await loadFleet();
      const initialLang = detectInitialLang();
      await setLanguage(initialLang, false);

      // Language switcher buttons
      document.querySelectorAll('.lang-btn').forEach((btn) => {
        btn.addEventListener('click', () => setLanguage(btn.dataset.lang, true));
      });

      // Modal and mobile menu buttons
      document.getElementById('modal-close').addEventListener('click', closeVehicleModal);
      document.getElementById('vehicle-modal').addEventListener('click', (e) => {
        if (e.target.id === 'vehicle-modal') closeVehicleModal();
      });
      document.getElementById('lightbox-close').addEventListener('click', closeLightbox);
      document.getElementById('lightbox-prev').addEventListener('click', () => stepLightbox(-1));
      document.getElementById('lightbox-next').addEventListener('click', () => stepLightbox(1));
      document.getElementById('wiki-lightbox').addEventListener('click', (e) => {
        if (e.target.id === 'wiki-lightbox') closeLightbox();
      });
      document.getElementById('modal-copy-link').addEventListener('click', async () => {
        const btn = document.getElementById('modal-copy-link');
        try {
          await navigator.clipboard.writeText(window.location.href);
          btn.textContent = state.data.meta.linkCopied;
          setTimeout(() => { btn.textContent = state.data.meta.copyLink; }, 1600);
        } catch (_) {}
      });

      document.getElementById('mobile-menu-btn').addEventListener('click', openDrawer);
      document.getElementById('sidebar-close').addEventListener('click', closeDrawer);
      document.getElementById('drawer-backdrop').addEventListener('click', closeDrawer);
      document.getElementById('sidebar-nav').addEventListener('click', (e) => {
        if (e.target.closest('.sidebar-link')) closeDrawer();
      });

      setupGlobalSearch();
      window.addEventListener('scroll', updateScrollSpy, { passive: true });
      window.addEventListener('hashchange', handleHashRoute);
      handleHashRoute();
    } catch (err) {
      const box = document.getElementById('wiki-content');
      if (box) box.innerHTML = `<div class="loading-box">Failed to load DriveSim Wiki: ${esc(err.message || err)}</div>`;
    }
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', init);
  } else {
    init();
  }
})();
