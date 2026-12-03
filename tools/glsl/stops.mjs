// SPDX-License-Identifier: AGPL-3.0-only
// The platforms of the stops (src/render/stopmodels.ts PLATFORM: kerb, tactile strip and slabs drawn by the shader
// from the attributes aPf and aSide) and the lit symbols of the tram and points signals (src/render/stopmodels.ts glows()): far off they grow and come a
// little towards the viewer, as a bright light glares.  (glows() is not exported: a signal's lamp carries it.)
export async function captures({ load }) {
  const { TramSignal, platform } = await load('src/render/stopmodels.ts');
  // (the material draws its page of symbols on a canvas when it is made: a canvas that draws nothing is enough
  // here – only the shader is taken)
  const had = globalThis.document;
  const ctx = new Proxy({}, { get: (t, k) => (k in t ? t[k] : () => ({ addColorStop() {}, width: 0 })), set: (t, k, v) => ((t[k] = v), true) });
  globalThis.document = { createElement: () => ({ width: 0, height: 0, getContext: () => ctx }) };
  try {
    const s = new TramSignal(false);
    const pf = platform([[0, 0, 0], [4, 0, 0]], 2, 0.2, 1);
    return [['platform', pf.material], ['signalGlow', s.head.children[1].material]];
  } finally {
    if (had === undefined) delete globalThis.document;
    else globalThis.document = had;
  }
}
