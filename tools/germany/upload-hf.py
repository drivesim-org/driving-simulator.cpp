#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""
Validate and upload packed seamless all-Germany macro-cells, world.json, and
backbone.bbn to Hugging Face Datasets (https://huggingface.co/datasets/drivesim/map-assets).

Safe by default: runs in --dry-run mode unless --push is explicitly passed.
Every run validates:
  1. world.json manifest schema and GridBits cell bitmask
  2. Every active macro-cell's MTI1 binary tile index (magic, count, sorting, bounds)
  3. Every tiles.tar HTTP Range byte slice (512B POSIX ustar header, checksum, size, payload magic)
  4. backbone.bbn (BBN1 magic, exact byte size, monotonic CSR offsets, valid turn destinations)

Examples:
  python3 tools/germany/upload-hf.py --dir /tmp/germany_out --dry-run
  HF_TOKEN=hf_xxx python3 tools/germany/upload-hf.py --dir /tmp/germany_out --push
"""

from __future__ import annotations

import argparse
import base64
import json
import math
import os
import re
import struct
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

DEFAULT_REPO = "drivesim/map-assets"
TAR_BLOCK = 512
MACRO_TILES = 32
MAX_LOCAL_IDX = MACRO_TILES * MACRO_TILES
GRID_OFFSET = 200000.0
MACRO_SIZE = 16000.0
MACRO_ID_BIAS = 256
MACRO_ID_STRIDE = 512
EURASIA_EAST_LIMIT_LON = 82.5

# WGS84 Lambert Conformal Conic (2SP) constants matching src/geo/proj.cpp & tools/germany/projection.mjs.
_WGS84_A = 6378137.0
_WGS84_F = 1.0 / 298.257223563
_WGS84_E2 = _WGS84_F * (2.0 - _WGS84_F)
_WGS84_E = math.sqrt(_WGS84_E2)


def _lcc_m(phi: float) -> float:
    s = math.sin(phi)
    return math.cos(phi) / math.sqrt(1.0 - _WGS84_E2 * s * s)


def _lcc_t(phi: float) -> float:
    es = _WGS84_E * math.sin(phi)
    return math.tan(math.pi * 0.25 - phi * 0.5) / (((1.0 - es) / (1.0 + es)) ** (_WGS84_E * 0.5))


_LCC_PHI1 = math.radians(47.0)
_LCC_PHI2 = math.radians(60.0)
_LCC_PHI0 = math.radians(51.2535)
_LCC_LAM0 = math.radians(9.4000)
_LCC_M1 = _lcc_m(_LCC_PHI1)
_LCC_M2 = _lcc_m(_LCC_PHI2)
_LCC_T1 = _lcc_t(_LCC_PHI1)
_LCC_T2 = _lcc_t(_LCC_PHI2)
_LCC_T0 = _lcc_t(_LCC_PHI0)
_LCC_N = (math.log(_LCC_M1) - math.log(_LCC_M2)) / (math.log(_LCC_T1) - math.log(_LCC_T2))
_LCC_F = _LCC_M1 / (_LCC_N * (_LCC_T1 ** _LCC_N))
_LCC_RHO0 = _WGS84_A * _LCC_F * (_LCC_T0 ** _LCC_N)


def lcc_eurasia_world_to_lat_lon(x: float, z: float) -> Tuple[float, float]:
    north = -z
    dy = _LCC_RHO0 - north
    rho = math.hypot(x, dy)
    if rho < 1e-9:
        return 90.0, 9.4000
    theta = math.atan2(x, dy)
    lam = _LCC_LAM0 + theta / _LCC_N
    t = (rho / (_WGS84_A * _LCC_F)) ** (1.0 / _LCC_N)
    phi = math.pi * 0.5 - 2.0 * math.atan(t)
    for _ in range(8):
        es = _WGS84_E * math.sin(phi)
        nxt = math.pi * 0.5 - 2.0 * math.atan(t * (((1.0 - es) / (1.0 + es)) ** (_WGS84_E * 0.5)))
        if abs(nxt - phi) < 1e-14:
            phi = nxt
            break
        phi = nxt
    lon = math.degrees(lam)
    while lon > 180.0:
        lon -= 360.0
    while lon < -180.0:
        lon += 360.0
    return math.degrees(phi), lon


def decode_grid_bits(cells_obj: dict) -> List[Tuple[int, int]]:
    for key in ("x0", "z0", "w", "h", "bits"):
        if key not in cells_obj:
            raise ValueError(f"world.json cells missing required field '{key}'")
    x0 = int(cells_obj["x0"])
    z0 = int(cells_obj["z0"])
    w = int(cells_obj["w"])
    h = int(cells_obj["h"])
    if w < 0 or h < 0:
        raise ValueError(f"Invalid cells dimensions w={w}, h={h}")
    raw = base64.b64decode(cells_obj["bits"]) if cells_obj["bits"] else b""
    coords: List[Tuple[int, int]] = []
    for j in range(h):
        for i in range(w):
            k = j * w + i
            bi = k >> 3
            if bi < len(raw) and (raw[bi] & (1 << (k & 7))) != 0:
                coords.append((x0 + i, z0 + j))
    return coords


def verify_ustar_header(header: bytes, expected_size: int, context: str) -> str:
    if len(header) != TAR_BLOCK:
        raise ValueError(f"{context}: short ustar header ({len(header)} bytes)")
    magic = header[257:262]
    if magic != b"ustar":
        raise ValueError(f"{context}: missing ustar magic (got {magic!r})")
    stored_sum_raw = header[148:156].rstrip(b"\x00 ").decode("ascii", errors="strict")
    stored_sum = int(stored_sum_raw, 8)
    calc_sum = sum(header[:148]) + 8 * 0x20 + sum(header[156:])
    if stored_sum != calc_sum:
        raise ValueError(f"{context}: ustar checksum mismatch (stored={stored_sum}, calc={calc_sum})")
    size_raw = header[124:136].rstrip(b"\x00 ").decode("ascii", errors="strict")
    tar_size = int(size_raw or "0", 8)
    if tar_size != expected_size:
        raise ValueError(f"{context}: ustar size={tar_size} != MTI1 size={expected_size}")
    return header[:100].split(b"\x00", 1)[0].decode("utf-8", errors="replace")


def verify_mti_and_tar(cell_dir: Path, mti_name: str, cell_key: str) -> Tuple[int, int, int]:
    mti_path = cell_dir / mti_name
    tar_path = cell_dir / "tiles.tar"
    if not mti_path.is_file():
        raise ValueError(f"cell {cell_key}: missing tile index {mti_path}")
    if not tar_path.is_file():
        raise ValueError(f"cell {cell_key}: missing tar archive {tar_path}")

    mti_bytes = mti_path.read_bytes()
    if len(mti_bytes) < 8 or mti_bytes[:4] != b"MTI1":
        raise ValueError(f"cell {cell_key}: invalid MTI1 magic in {mti_path}")
    count, reserved = struct.unpack_from("<HH", mti_bytes, 4)
    if reserved != 0:
        raise ValueError(f"cell {cell_key}: non-zero MTI1 reserved header ({reserved})")
    if count > MAX_LOCAL_IDX:
        raise ValueError(f"cell {cell_key}: MTI1 count {count} exceeds {MAX_LOCAL_IDX}")
    expected_mti_len = 8 + count * 10
    if len(mti_bytes) != expected_mti_len:
        raise ValueError(f"cell {cell_key}: MTI1 size {len(mti_bytes)} != expected {expected_mti_len}")

    tar_size = tar_path.stat().st_size
    prev_idx = -1
    with tar_path.open("rb") as tf:
        for i in range(count):
            local_idx, offset, size = struct.unpack_from("<HII", mti_bytes, 8 + i * 10)
            if local_idx >= MAX_LOCAL_IDX:
                raise ValueError(f"cell {cell_key}: localIdx {local_idx} out of range")
            if local_idx <= prev_idx:
                raise ValueError(f"cell {cell_key}: MTI1 records not strictly ascending at idx {local_idx}")
            prev_idx = local_idx
            if size == 0:
                raise ValueError(f"cell {cell_key}: zero-sized tile at localIdx {local_idx}")
            if offset < TAR_BLOCK or offset + size > tar_size:
                raise ValueError(
                    f"cell {cell_key}: Range slice [{offset}, {offset + size}) outside tiles.tar ({tar_size} B)"
                )
            tf.seek(offset - TAR_BLOCK)
            header = tf.read(TAR_BLOCK)
            entry_name = verify_ustar_header(header, size, f"cell {cell_key} localIdx={local_idx}")
            lead = tf.read(min(size, 4))
            is_gz = len(lead) >= 2 and lead[0] == 0x1F and lead[1] == 0x8B
            is_fsb = lead == b"FSB1"
            if not (is_gz or is_fsb):
                raise ValueError(
                    f"cell {cell_key} entry {entry_name}: unexpected tile payload magic {lead!r}"
                )

    return count, len(mti_bytes), tar_size


def verify_backbone(bb_path: Path) -> Tuple[int, int, int]:
    if not bb_path.is_file():
        raise ValueError(f"missing backbone file: {bb_path}")
    data = bb_path.read_bytes()
    if len(data) < 20 or data[:4] != b"BBN1":
        raise ValueError(f"{bb_path}: invalid BBN1 magic (got {data[:4]!r})")
    flags, n, m, reserved = struct.unpack_from("<IIII", data, 4)
    if reserved != 0:
        raise ValueError(f"{bb_path}: non-zero reserved field ({reserved})")
    has_global = (flags & 1) != 0
    expected = 20 + n * (30 + (4 if has_global else 0)) + 4 + m * 9
    if len(data) != expected:
        raise ValueError(f"{bb_path}: BBN1 byte length {len(data)} != expected {expected}")

    first_off = 20 + n * 26
    first = struct.unpack_from(f"<{n + 1}I", data, first_off)
    if first[0] != 0 or first[n] != m:
        raise ValueError(f"{bb_path}: invalid CSR first[0]={first[0]}, first[n]={first[n]} (m={m})")
    for i in range(n):
        if first[i] > first[i + 1]:
            raise ValueError(f"{bb_path}: non-monotonic CSR first[{i}]={first[i]} > first[{i + 1}]={first[i + 1]}")

    to_off = first_off + (n + 1) * 4 + (n * 4 if has_global else 0)
    if m > 0:
        to_arr = struct.unpack_from(f"<{m}I", data, to_off)
        for k, dst in enumerate(to_arr):
            if dst >= n:
                raise ValueError(f"{bb_path}: turn[{k}] target {dst} >= wayCount {n}")

    return n, m, len(data)


def validate_directory(
    root: Path,
    shard_id: Optional[str] = None,
    max_lon: Optional[float] = EURASIA_EAST_LIMIT_LON,
) -> dict:
    world_path = root / "world.json"
    if not world_path.is_file():
        raise ValueError(f"Missing manifest: {world_path}")
    manifest = json.loads(world_path.read_text(encoding="utf-8"))
    if not isinstance(manifest, dict) or not isinstance(manifest.get("cells"), dict):
        raise ValueError("world.json must be a JSON object with a 'cells' GridBits object")

    projection = manifest.get("projection") or "utm32n"
    if projection not in ("utm32n", "lcc_eurasia"):
        raise ValueError(f"world.json unsupported projection '{projection}' (expected utm32n or lcc_eurasia)")

    union_cells_list = decode_grid_bits(manifest["cells"])
    union_cells = set(union_cells_list)
    if not union_cells:
        raise ValueError("world.json declares 0 active macro-cells")

    shards = manifest.get("shards") or []
    if not isinstance(shards, list):
        raise ValueError("world.json 'shards' must be an array")
    selected_shard = None
    claimed_cells: Dict[Tuple[int, int], str] = {}
    shard_summaries: List[dict] = []
    seen_shard_ids = set()
    for sh in shards:
        if not isinstance(sh, dict):
            raise ValueError("world.json shard entry must be an object")
        sid = sh.get("id") or ""
        if not sid:
            raise ValueError("world.json shard entry missing non-empty 'id'")
        if sid in seen_shard_ids:
            raise ValueError(f"world.json duplicate shard id '{sid}'")
        seen_shard_ids.add(sid)
        if not sh.get("baseUrl"):
            raise ValueError(f"world.json shard '{sid}' missing baseUrl")
        sh_cells: List[Tuple[int, int]] = []
        if "cells" in sh and isinstance(sh["cells"], dict):
            sh_cells = decode_grid_bits(sh["cells"])
            for c in sh_cells:
                if c not in union_cells:
                    raise ValueError(
                        f"world.json shard '{sid}' declares cell {c[0]}_{c[1]} absent from top-level union 'cells'"
                    )
                if c in claimed_cells:
                    raise ValueError(
                        f"world.json cell {c[0]}_{c[1]} claimed by multiple shards ('{claimed_cells[c]}' and '{sid}')"
                    )
                claimed_cells[c] = sid
        shard_summaries.append(
            {
                "id": sid,
                "country": sh.get("country", manifest.get("defaultCountry", "DE")),
                "cells": len(sh_cells),
                "base_url": sh["baseUrl"],
            }
        )
        if shard_id and sid == shard_id:
            selected_shard = sh

    if shard_id and selected_shard is None:
        raise ValueError(f"world.json does not declare shard '{shard_id}'")

    countries = manifest.get("countries")
    if countries is not None:
        if not isinstance(countries, dict):
            raise ValueError("world.json 'countries' must be an object mapping mx_mz -> ISO-2")
        for ck, iso in countries.items():
            if not re.match(r"^-?\d+_-?\d+$", str(ck)):
                raise ValueError(f"world.json 'countries' has invalid cell key '{ck}'")
            if not isinstance(iso, str) or not re.match(r"^[A-Z]{2}$", iso):
                raise ValueError(f"world.json 'countries[{ck}]' must be uppercase ISO-2 code (got {iso!r})")

    mti_name = manifest.get("tileIndex") or "tiles.mti"
    if selected_shard is not None and isinstance(selected_shard.get("cells"), dict):
        cells = decode_grid_bits(selected_shard["cells"])
    else:
        cells = union_cells_list
    if not cells:
        raise ValueError("world.json declares 0 active macro-cells for target selection")

    total_tiles = 0
    total_mti_bytes = 0
    total_tar_bytes = 0
    files_to_upload: List[Path] = [world_path]
    allow_patterns: List[str] = ["world.json"]
    min_lon_seen = float("inf")
    max_lon_seen = float("-inf")

    for mx, mz in sorted(cells, key=lambda c: (c[1], c[0])):
        ck = f"{mx}_{mz}"
        if projection == "lcc_eurasia":
            if not (
                -MACRO_ID_BIAS <= mx < MACRO_ID_STRIDE - MACRO_ID_BIAS
                and -MACRO_ID_BIAS <= mz < MACRO_ID_STRIDE - MACRO_ID_BIAS
            ):
                raise ValueError(
                    f"cell {ck}: outside primary 512x512 pan-Eurasian ID frame [{-MACRO_ID_BIAS}..{MACRO_ID_STRIDE - MACRO_ID_BIAS - 1}]"
                )
            cx = (mx + 0.5) * MACRO_SIZE - GRID_OFFSET
            cz = (mz + 0.5) * MACRO_SIZE - GRID_OFFSET
            clat, clon = lcc_eurasia_world_to_lat_lon(cx, cz)
            min_lon_seen = min(min_lon_seen, clon)
            max_lon_seen = max(max_lon_seen, clon)
            if max_lon is not None and clon > max_lon:
                raise ValueError(
                    f"cell {ck}: center ({clat:.3f}N, {clon:.3f}E) exceeds eastern cutoff {max_lon}E (Novosibirsk excluded)"
                )

        cdir = root / "m" / ck
        t_count, mti_sz, tar_sz = verify_mti_and_tar(cdir, mti_name, ck)
        total_tiles += t_count
        total_mti_bytes += mti_sz
        total_tar_bytes += tar_sz
        files_to_upload.append(cdir / mti_name)
        files_to_upload.append(cdir / "tiles.tar")
        allow_patterns.append(f"m/{ck}/**")
        # Include optional per-cell chunks/meta/far if present.
        for extra_name in ("meta.json", "far.bin.gz"):
            extra_p = cdir / extra_name
            if extra_p.is_file():
                files_to_upload.append(extra_p)
        w_dir = cdir / "w"
        if w_dir.is_dir():
            for wf in sorted(w_dir.glob("*.json.gz")):
                files_to_upload.append(wf)

    bb_info = None
    bb_rel = manifest.get("backbone")
    if bb_rel:
        bb_path = root / bb_rel
        if bb_path.is_file():
            bb_n, bb_m, bb_sz = verify_backbone(bb_path)
            bb_info = {"path": bb_rel, "ways": bb_n, "turns": bb_m, "bytes": bb_sz}
            files_to_upload.append(bb_path)
            allow_patterns.append(bb_rel)
        else:
            raise ValueError(f"world.json references backbone '{bb_rel}', but {bb_path} does not exist")

    return {
        "cells": len(cells),
        "tiles": total_tiles,
        "mti_bytes": total_mti_bytes,
        "tar_bytes": total_tar_bytes,
        "backbone": bb_info,
        "files": files_to_upload,
        "allow_patterns": allow_patterns if shard_id else None,
        "base_url": manifest.get("baseUrl", ""),
        "projection": projection,
        "shards": len(shards),
        "shard_summaries": shard_summaries,
        "tile_index": mti_name,
        "lon_span": (min_lon_seen, max_lon_seen) if projection == "lcc_eurasia" else None,
    }


def push_to_hf(
    root: Path,
    repo_id: str,
    revision: str,
    commit_message: str,
    allow_patterns: Optional[List[str]] = None,
) -> None:
    token = os.environ.get("HF_TOKEN", "").strip()
    if not token:
        raise RuntimeError("HF_TOKEN environment variable is required when using --push.")
    try:
        from huggingface_hub import HfApi
    except ImportError as exc:
        raise RuntimeError(
            "huggingface_hub is required for --push. Install it with: pip install huggingface_hub"
        ) from exc

    api = HfApi(token=token)
    api.create_repo(repo_id=repo_id, repo_type="dataset", exist_ok=True)
    if (
        hasattr(api, "upload_large_folder")
        and not allow_patterns
        and sum(p.stat().st_size for p in root.rglob("*") if p.is_file()) > 512 * 1024 * 1024
    ):
        api.upload_large_folder(
            repo_id=repo_id,
            repo_type="dataset",
            folder_path=str(root),
            revision=revision,
        )
    else:
        api.upload_folder(
            repo_id=repo_id,
            repo_type="dataset",
            folder_path=str(root),
            revision=revision,
            commit_message=commit_message,
            allow_patterns=allow_patterns,
        )


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Verify and upload seamless Germany / pan-Eurasia macro-cells and backbone to Hugging Face Datasets."
    )
    parser.add_argument("--dir", required=True, help="Directory containing world.json, m/<mx>_<mz>/, and backbone.bbn")
    parser.add_argument("--repo", default=DEFAULT_REPO, help=f"Hugging Face dataset repo ID (default: {DEFAULT_REPO})")
    parser.add_argument("--shard", default=None, help="Optional world.json shard id to validate/upload exclusively")
    parser.add_argument(
        "--max-lon",
        type=float,
        default=EURASIA_EAST_LIMIT_LON,
        help=f"Eastern longitude cutoff in degrees for lcc_eurasia validation (default: {EURASIA_EAST_LIMIT_LON})",
    )
    parser.add_argument("--no-east-limit", action="store_true", help="Disable eastern longitude cutoff check")
    parser.add_argument("--revision", default="main", help="Target git branch/revision on Hugging Face (default: main)")
    parser.add_argument(
        "--message",
        default="Update seamless Eurasia macro-cells and backbone",
        help="Commit message for Hugging Face upload",
    )
    parser.add_argument("--dry-run", action="store_true", help="Verify manifest & binaries without uploading (default)")
    parser.add_argument("--push", action="store_true", help="Upload validated files to Hugging Face using HF_TOKEN")
    args = parser.parse_args()

    if args.push and args.dry_run:
        print("ERROR: --push and --dry-run are mutually exclusive.", file=sys.stderr)
        return 2

    root = Path(args.dir).resolve()
    effective_max_lon = None if args.no_east_limit else args.max_lon
    try:
        summary = validate_directory(root, shard_id=args.shard, max_lon=effective_max_lon)
    except Exception as exc:
        print(f"upload-hf: VALIDATION FAILED: {exc}", file=sys.stderr)
        return 1

    bb_str = "none"
    if summary["backbone"]:
        b = summary["backbone"]
        bb_str = f"{b['path']} ({b['ways']} ways, {b['turns']} turns, {b['bytes'] / 1024:.1f} KB)"

    print("upload-hf: VALIDATION OK")
    print(f"  root:       {root}")
    print(f"  repo:       https://huggingface.co/datasets/{args.repo} (rev: {args.revision})")
    print(f"  projection: {summary['projection']} (shards: {summary['shards']})")
    if summary["lon_span"] is not None:
        lo, hi = summary["lon_span"]
        cutoff_str = "disabled" if effective_max_lon is None else f"<= {effective_max_lon}E"
        print(f"  lon_span:   {lo:.2f}E .. {hi:.2f}E (eastern cutoff {cutoff_str})")
    print(f"  cells:      {summary['cells']} macro-cell(s) ({summary['tile_index']})")
    print(f"  tiles:      {summary['tiles']} tile(s) verified across all Range offsets & ustar headers")
    print(f"  payload:    tar={summary['tar_bytes'] / (1024 * 1024):.2f} MB, mti={summary['mti_bytes'] / 1024:.1f} KB")
    print(f"  backbone:   {bb_str}")
    if summary["shard_summaries"]:
        print("  shards:")
        for ss in summary["shard_summaries"]:
            mark = " *" if args.shard and ss["id"] == args.shard else ""
            print(f"    - {ss['id']:<22} country={ss['country']} cells={ss['cells']:<4} {ss['base_url']}{mark}")
    print(f"  files:      {len(summary['files'])} file(s) ready")

    if not args.push:
        print("upload-hf: DRY-RUN complete (pass --push with HF_TOKEN to upload).")
        return 0

    try:
        push_to_hf(
            root,
            args.repo,
            args.revision,
            args.message,
            allow_patterns=summary["allow_patterns"],
        )
    except Exception as exc:
        print(f"upload-hf: PUSH FAILED: {exc}", file=sys.stderr)
        return 1

    print(f"upload-hf: PUSH OK -> https://huggingface.co/datasets/{args.repo}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
