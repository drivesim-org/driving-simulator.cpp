Answers of Poly Haven's public API (api.polyhaven.com), recorded 2026-12-09 and cut down to what the tests read:
`/info/<slug>`, `/files/<slug>`, `/assets?t=models&c=furniture` (six entries), `/assets?t=textures` (eight entries), `/categories/models`.
The data is Poly Haven's, CC0-1.0 (https://polyhaven.com/license). The tests answer the game's calls from these
files; no test reaches polyhaven.com, and none of their models or pictures is here (the bytes served under the
recorded addresses are the test's own fixtures of tests/fixtures/assets).
