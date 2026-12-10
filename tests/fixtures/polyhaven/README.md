Answers of Poly Haven's public API (api.polyhaven.com), recorded 2026-12-09 and cut down to what the tests read:
`/info/<slug>`, `/files/<slug>`, `/assets?t=models&c=furniture` (six entries), `/assets?t=textures` (eight entries), `/categories/models`.
The data is Poly Haven's, CC0-1.0 (https://polyhaven.com/license). The tests answer the game's calls from these
files; no test reaches polyhaven.com, and none of their models or pictures is here (the bytes served under the
recorded addresses are the test's own fixtures of tests/fixtures/assets).

Issue #10 (tests/polyhaven_metal_test.cpp): `info_rollershutter_window_01.json`, `files_rollershutter_window_01.json`
(its 1k glTF only, recorded 2026-12-10) and in `rollershutter_window_01/` that model's own files – the `.gltf` and
`.bin` as Poly Haven serves them, its four pictures made 64 × 64 (CC0-1.0, https://polyhaven.com/a/rollershutter_window_01).

2.6.13, lane trees (tests/polyhaven_trees.h – tests/editor_treemodel_test.cpp, tests/game_trees_realmap_test.cpp), recorded
2026-12-10: `assets_models_trees.json` (five of the category "trees") and `assets_models_plants.json` (three of "plants"),
`info_shrub_sorrel_01.json`, `files_shrub_sorrel_01.json` and `files_jacaranda_tree.json` (their 1k glTF only – the
jacaranda's 215 MB are named, never fetched), and in `shrub_sorrel_01/` that model's own `.gltf` and `.bin` as Poly Haven
serves them, its three pictures made 64 × 64 (CC0-1.0, https://polyhaven.com/a/shrub_sorrel_01).
