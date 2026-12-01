"""Zero-dependency stdio MCP server exposing SDF-Studio Direct Agent tools over JSON-RPC 2.0.

Talks NDJSON over binary stdin/stdout to a persistent `sdf_studio_cli.exe --mcp-worker`
subprocess, keeping D3D12 offscreen GPU lazy-initialized and draining stderr asynchronously
so Win32 pipes never deadlock.
"""

from __future__ import annotations

import argparse
from collections import deque
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
from typing import Any

SERVER_INFO = {
    "name": "sdf-studio",
    "version": "1.0.0",
}

SUPPORTED_PROTOCOL = "2024-11-05"

TOOLS: list[dict[str, Any]] = [
    {
        "name": "studio_doc_create",
        "description": "Create a new .sdfdoc scene file (blank, probe, or creature) with native z_up=true and atomic write.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string", "description": "Output .sdfdoc path (workspace-relative or absolute on M:)"},
                "preset": {"type": "string", "enum": ["blank", "probe", "creature"], "default": "blank"},
                "empty": {"type": "boolean", "default": True, "description": "For blank preset, start with 0 objects"},
                "creature_template": {"type": "string", "default": "gibbon"},
                "description": {"type": "string"},
                "overwrite": {"type": "boolean", "default": True},
            },
            "required": ["path"],
        },
    },
    {
        "name": "studio_doc_open_inspect",
        "description": "Open/inspect an .sdfdoc/.mcsg scene returning World Y-up bounding boxes (mm), object/op IDs, materials, and diagnostics.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "object_id": {"type": "integer", "description": "Optional object filter"},
                "include_ops": {"type": "boolean", "default": True},
                "include_materials": {"type": "boolean", "default": True},
            },
            "required": ["path"],
        },
    },
    {
        "name": "studio_doc_save",
        "description": "Validate and atomically save document to its current path or save_as_path (.sdfdoc or .mcsg).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "save_as_path": {"type": "string"},
                "format": {"type": "string", "enum": ["sdfdoc", "mcsg"]},
            },
            "required": ["path"],
        },
    },
    {
        "name": "studio_doc_undo_redo",
        "description": "Undo or redo steps in the cached document session.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "action": {"type": "string", "enum": ["status", "undo", "redo"], "default": "status"},
                "steps": {"type": "integer", "default": 1},
            },
            "required": ["path", "action"],
        },
    },
    {
        "name": "studio_apply_ops",
        "description": (
            "Execute an atomic transaction of modeling operations (create_object, create_folder, reparent_object, "
            "ungroup_folder, delete_object, duplicate_instance, make_unique, rename_object, set_object_props, add_op, "
            "update_op, delete_op, move_op, duplicate_op, wrap_group, bake_array, drop_to_floor, align_to_target). "
            "Uses World Y-up mm by default and supports client_id / object_ref / op_ref / parent_ref chaining inside one batch."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "label": {"type": "string", "default": "Apply Ops Batch"},
                "save": {"type": "boolean", "default": True},
                "isolate_shared_group": {"type": "boolean", "default": False},
                "allow_shared_group_edit": {"type": "boolean", "default": False},
                "operations": {
                    "type": "array",
                    "items": {"type": "object"},
                    "description": "Ordered array of operation objects with 'action' key",
                },
            },
            "required": ["path", "operations"],
        },
    },
    {
        "name": "studio_op_set_modifiers",
        "description": "Set CSG boolean mode, blend style/radius, bevel/round/hole/cone/shell/chamfer, m_flag mirror, kaleidoscope, planar slice, PaintCut, or mtl_slot on a CsgOpNode.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "object_id": {"type": "integer"},
                "op_id": {"type": "integer"},
                "mode": {"type": "string", "enum": ["union", "sub", "intersect", "inset", "rep"]},
                "blend_mm": {"type": "number"},
                "blend_style": {"type": "string", "enum": ["smooth", "chamfer", "inverted", "hard"]},
                "m_flag": {"type": "integer", "description": "World mirror bitmask (1=X, 2=Y, 4=Z)"},
                "lm_mask": {"type": "integer", "description": "Local symmetry bitmask"},
                "half_mask": {"type": "integer"},
                "paint_cut": {"type": "boolean"},
                "rgb": {"type": "array", "items": {"type": "integer"}, "minItems": 3, "maxItems": 3},
                "mtl_slot": {"type": "integer"},
                "save": {"type": "boolean", "default": True},
            },
            "required": ["path", "object_id", "op_id"],
        },
    },
    {
        "name": "studio_op_set_contour",
        "description": "Create or configure 2D extruded/revolved contour primitives (bpoly, svg, chr, circle).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "object_id": {"type": "integer"},
                "op_id": {"type": "integer", "default": 0},
                "kind": {"type": "string", "enum": ["bpoly", "svg", "chr", "circle"]},
                "sweep": {"type": "string", "enum": ["", "revolve", "torus"]},
                "verts_2d": {"type": "array", "items": {"type": "array", "items": {"type": "number"}}},
                "closed": {"type": "boolean", "default": True},
                "svg_d": {"type": "string"},
                "text": {"type": "string"},
                "font": {"type": "string"},
                "angle_deg": {"type": "number"},
                "pos_yup": {"type": "array", "items": {"type": "number"}},
                "euler_deg_yup": {"type": "array", "items": {"type": "number"}},
                "size_mm": {"type": "array", "items": {"type": "number"}},
                "save": {"type": "boolean", "default": True},
            },
            "required": ["path", "object_id", "kind"],
        },
    },
    {
        "name": "studio_op_set_gear",
        "description": "Create or edit a parametric mechanical gear (SpurHelical, Herringbone, InternalRing, Rack) with hub, keyway, web recess, and lightening holes.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "object_id": {"type": "integer"},
                "op_id": {"type": "integer", "default": 0},
                "mode": {"type": "string"},
                "pos_yup": {"type": "array", "items": {"type": "number"}},
                "euler_deg_yup": {"type": "array", "items": {"type": "number"}},
                "gear": {"type": "object", "description": "GearParams: teeth, kind, profile, pitch_radius_mm, tooth_height_mm, thickness_mm, bore_radius_mm, has_hub, lighten_holes, etc."},
                "save": {"type": "boolean", "default": True},
            },
            "required": ["path", "object_id"],
        },
    },
    {
        "name": "studio_tube_edit",
        "description": (
            "Create or update a 3D Tube/PipePath/CoilSpring/WireBundle (7x7 steel rope, braided hose) with cross-section, "
            "corrugation, pipe joints, fittings, and optional anchor_start / anchor_end SDF surface auto-seating."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "object_id": {"type": "integer"},
                "op_id": {"type": "integer", "default": 0},
                "primitive": {"type": "string", "enum": ["tube", "pipe"], "default": "tube"},
                "curve_mode": {"type": "string", "enum": ["BezierCubic", "PipePath", "CatmullRom", "Polyline"], "default": "CatmullRom"},
                "curve_is_3d": {"type": "boolean", "default": True},
                "closed": {"type": "boolean", "default": False},
                "pipe_fillet_mm": {"type": "number"},
                "struct_mode": {"type": "string", "enum": ["Solid", "CoilSpring", "WireBundle"]},
                "points": {"type": "array", "items": {"type": "object"}},
                "anchor_start": {"type": "object", "description": "{target_object_id, hint_world_yup, embed_mm, auto_fitting_kind}"},
                "anchor_end": {"type": "object", "description": "{target_object_id, hint_world_yup, embed_mm, auto_fitting_kind}"},
                "section": {"type": "object"},
                "bundle": {"type": "object"},
                "coil": {"type": "object"},
                "corrugation": {"type": "object"},
                "fittings": {"type": "array", "items": {"type": "object"}},
                "pipe_auto_joints": {"type": "boolean"},
                "pipe_joint_kind": {"type": "string"},
                "m_flag": {"type": "integer"},
                "save": {"type": "boolean", "default": True},
            },
            "required": ["path", "object_id"],
        },
    },
    {
        "name": "studio_kitbash_list",
        "description": "List built-in and user kitbash library assets with categories, scale policy, pivot kind, mount axis, and World Y-up bounding sizes.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "category_prefix": {"type": "string"},
                "query": {"type": "string"},
                "include_bounds": {"type": "boolean", "default": True},
            },
        },
    },
    {
        "name": "studio_kitbash_insert",
        "description": "Insert a kitbash part into the scene as a new object or merged CSG op, with optional CPU SDF surface ray-snap/closest-point landing.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "asset_id": {"type": "string"},
                "as_new_object": {"type": "boolean", "default": True},
                "target_object_id": {"type": "integer", "default": 0},
                "placement": {"type": "string", "enum": ["origin", "world_pose", "surface_ray", "surface_closest"], "default": "origin"},
                "ray_origin_yup": {"type": "array", "items": {"type": "number"}},
                "ray_dir_yup": {"type": "array", "items": {"type": "number"}},
                "target_hint_yup": {"type": "array", "items": {"type": "number"}},
                "world_pos_yup": {"type": "array", "items": {"type": "number"}},
                "world_normal_yup": {"type": "array", "items": {"type": "number"}},
                "euler_deg_yup": {"type": "array", "items": {"type": "number"}},
                "exclude_object_ids": {"type": "array", "items": {"type": "integer"}},
                "scale_is_target_mm": {"type": "boolean", "default": False},
                "scale_value": {"type": "number", "default": 1.0},
                "embed_mm": {"type": "number", "default": 0.0},
                "twist_deg": {"type": "number", "default": 0.0},
                "name": {"type": "string"},
                "save": {"type": "boolean", "default": True},
            },
            "required": ["path", "asset_id"],
        },
    },
    {
        "name": "studio_kitbash_save",
        "description": "Save a modeled object or single op into assets/kitbash_user/ as a reusable kitbash component.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "object_id": {"type": "integer"},
                "op_id": {"type": "integer", "default": 0},
                "single_op_mode": {"type": "boolean", "default": False},
                "meta": {"type": "object"},
            },
            "required": ["path", "object_id", "meta"],
        },
    },
    {
        "name": "studio_material_set",
        "description": "Create/update PBR & procedural shader slots (or apply presets: Plastic, CarPaint, Chrome, Gold, Brushed, Glass, Wax/SSS, Neon, Velvet, Toon, WearMtl, Carbon) and assign to objects/ops.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "slot": {"type": "integer", "default": -1, "description": "-1 allocates new slot"},
                "preset": {"type": ["string", "integer"]},
                "params": {"type": "object"},
                "assign_objects": {"type": "array"},
                "assign_ops": {"type": "array"},
                "save": {"type": "boolean", "default": True},
            },
            "required": ["path"],
        },
    },
    {
        "name": "studio_surface_probe",
        "description": "Exact CPU SDF raycast, closest_point projection, or sdf_eval queries in World Y-up mm (respects full CSG and Contour2D).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "queries": {"type": "array", "items": {"type": "object"}},
            },
            "required": ["path", "queries"],
        },
    },
    {
        "name": "studio_qa",
        "description": "Run mathematical 360° assembly QA: grounded BFS connectivity, floating parts + fix vectors, seating vs excessive collisions, hollow cavity accuracy, tube endpoint seating, and mirror seam checks.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "floor_y_mm": {"type": "number", "default": 0.0},
                "floor_tol_mm": {"type": "number", "default": 1.5},
                "gap_tol_mm": {"type": "number", "default": 1.5},
                "collision_tol_mm": {"type": "number", "default": 8.0},
                "samples_per_body": {"type": "integer", "default": 192},
                "check_tube_endpoints": {"type": "boolean", "default": True},
                "check_mirror_seams": {"type": "boolean", "default": True},
                "grounded_object_ids": {"type": "array", "items": {"type": "integer"}},
            },
            "required": ["path"],
        },
    },
    {
        "name": "studio_render",
        "description": "Render headless GPU frames (Clay, Shaded, Normals, or PathRender + OIDN) across ortho/iso/turntable_360/close-up object views + stitched contact_sheet.png.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "out_dir": {"type": "string"},
                "views": {"type": "array", "description": "Strings (front/back/left/right/top/iso_front_right/iso_back_left/turntable_360) or {name, focus_object_id|eye_yup} objects"},
                "width": {"type": "integer", "default": 1024},
                "height": {"type": "integer", "default": 1024},
                "debug_view": {"type": "string", "enum": ["Clay", "Shaded", "Normals", "PathRender"], "default": "Shaded"},
                "ibl_preset": {"type": "integer", "default": 0, "description": "0=Sky+Sun, 1=Venice Sunset, 2=River Road"},
                "ibl_path": {"type": "string"},
                "target_spp": {"type": "integer", "default": 32},
                "use_oidn": {"type": "boolean", "default": True},
                "make_contact_sheet": {"type": "boolean", "default": True},
                "render_env": {"type": "object"},
            },
            "required": ["path", "out_dir"],
        },
    },
    {
        "name": "studio_export_obj",
        "description": "Export scene to watertight Dual Contouring QEF Wavefront .OBJ on CPU (includes Contour2D/Gear/Tube curves).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "out_obj_path": {"type": "string"},
                "spacing_mm": {"type": "number", "default": 0.35},
                "qef_lambda": {"type": "number", "default": 0.01},
                "write_normals": {"type": "boolean", "default": True},
            },
            "required": ["path", "out_obj_path"],
        },
    },
    {
        "name": "studio_hot_reload",
        "description": "Push saved .sdfdoc into a running desktop SDF-Studio instance across Windows stations via loopback HTTP + X-SDF-Token.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "port": {"type": "integer", "default": 0},
                "pid": {"type": "integer", "default": 0},
                "refocus_camera": {"type": "boolean", "default": False},
                "force_if_dirty": {"type": "boolean", "default": False},
            },
            "required": ["path"],
        },
    },
    {
        "name": "studio_worker_control",
        "description": "Inspect worker status or call action='release_gpu' to free D3D12 VRAM before running CTest or other GPU workloads.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {"type": "string", "enum": ["status", "release_gpu", "shutdown"], "default": "status"},
            },
        },
    },
]


class WorkerBridge:
    def __init__(self, workspace: Path, cli_path: Path) -> None:
        self.workspace = workspace
        self.cli_path = cli_path
        self._lock = threading.Lock()
        self._proc: subprocess.Popen[bytes] | None = None
        self._stderr_ring: deque[str] = deque(maxlen=200)
        self._seq = 0

    def _drain_stderr(self, pipe: Any) -> None:
        try:
            for raw in iter(pipe.readline, b""):
                txt = raw.decode("utf-8", errors="replace").rstrip("\r\n")
                if txt:
                    self._stderr_ring.append(txt)
        except Exception:
            pass

    def _ensure_worker(self) -> subprocess.Popen[bytes]:
        if self._proc is not None and self._proc.poll() is None:
            return self._proc
        tmp_dir = self.workspace / ".work" / "tmp"
        tmp_dir.mkdir(parents=True, exist_ok=True)
        env = os.environ.copy()
        env["TEMP"] = str(tmp_dir)
        env["TMP"] = str(tmp_dir)
        env["TMPDIR"] = str(tmp_dir)
        if not self.cli_path.exists():
            raise FileNotFoundError(f"sdf_studio_cli.exe not found at {self.cli_path}")
        self._proc = subprocess.Popen(
            [str(self.cli_path), "--workspace", str(self.workspace), "--mcp-worker"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            cwd=str(self.workspace),
            env=env,
            bufsize=0,
        )
        t = threading.Thread(target=self._drain_stderr, args=(self._proc.stderr,), daemon=True)
        t.start()
        return self._proc

    def call(self, command: str, args: dict[str, Any]) -> dict[str, Any]:
        with self._lock:
            last_err = ""
            for attempt in range(2):
                proc = self._ensure_worker()
                self._seq += 1
                req_id = self._seq
                payload = (json.dumps({"id": req_id, "command": command, "args": args}, ensure_ascii=False) + "\n").encode("utf-8")
                try:
                    assert proc.stdin is not None and proc.stdout is not None
                    proc.stdin.write(payload)
                    proc.stdin.flush()
                    res = None
                    while True:
                        line = proc.stdout.readline()
                        if not line:
                            rc = proc.poll()
                            tail = " | ".join(list(self._stderr_ring)[-5:])
                            last_err = f"Worker EOF (rc={rc}): {tail}"
                            self._proc = None
                            break
                        stripped = line.strip()
                        if not stripped:
                            continue
                        if not stripped.startswith(b"{"):
                            self._stderr_ring.append(stripped.decode("utf-8", errors="replace"))
                            continue
                        res = json.loads(stripped.decode("utf-8"))
                        break
                    if res is None:
                        continue
                    res.pop("id", None)
                    return res
                except Exception as exc:
                    last_err = str(exc)
                    self._proc = None
            return {"ok": False, "code": "worker_failure", "error": last_err}

    def close(self) -> None:
        with self._lock:
            if self._proc is not None and self._proc.poll() is None:
                try:
                    assert self._proc.stdin is not None
                    self._proc.stdin.write(b'{"id":0,"command":"studio_worker_control","args":{"action":"shutdown"}}\n')
                    self._proc.stdin.flush()
                    self._proc.wait(timeout=3)
                except Exception:
                    self._proc.kill()
            self._proc = None


def read_mcp_message(stream: Any) -> tuple[dict[str, Any] | None, str]:
    while True:
        first = stream.readline()
        if not first:
            return None, "eof"
        stripped = first.strip()
        if not stripped:
            continue
        if stripped.startswith(b"{"):
            return json.loads(stripped.decode("utf-8")), "ndjson"

        headers: dict[str, str] = {}
        line = first
        while line not in (b"\r\n", b"\n", b""):
            decoded = line.decode("ascii", errors="replace").strip()
            if ":" in decoded:
                k, v = decoded.split(":", 1)
                headers[k.strip().lower()] = v.strip()
            line = stream.readline()
            if not line:
                return None, "eof"
        length = int(headers.get("content-length", "0"))
        if length <= 0:
            continue
        body = stream.read(length)
        if not body or len(body) < length:
            return None, "eof"
        return json.loads(body.decode("utf-8")), "framed"


def write_mcp_message(stream: Any, payload: dict[str, Any], framing: str) -> None:
    raw = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    if framing == "ndjson":
        stream.write(raw + b"\n")
    else:
        stream.write(f"Content-Length: {len(raw)}\r\n\r\n".encode("ascii") + raw)
    stream.flush()


def handle_rpc(req: dict[str, Any], bridge: WorkerBridge) -> dict[str, Any] | None:
    method = req.get("method", "")
    req_id = req.get("id")
    params = req.get("params") or {}

    if method == "notifications/initialized" or req_id is None:
        return None
    if method == "initialize":
        proto = params.get("protocolVersion") or SUPPORTED_PROTOCOL
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {
                "protocolVersion": proto,
                "capabilities": {"tools": {"listChanged": False}},
                "serverInfo": SERVER_INFO,
            },
        }
    if method == "ping":
        return {"jsonrpc": "2.0", "id": req_id, "result": {}}
    if method == "tools/list":
        return {"jsonrpc": "2.0", "id": req_id, "result": {"tools": TOOLS}}
    if method == "tools/call":
        name = params.get("name", "")
        args = params.get("arguments") or {}
        if not any(t["name"] == name for t in TOOLS):
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "error": {"code": -32601, "message": f"Unknown tool: {name}"},
            }
        res = bridge.call(name, args)
        is_err = not bool(res.get("ok", False))
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {
                "content": [{"type": "text", "text": json.dumps(res, ensure_ascii=False)}],
                "isError": is_err,
            },
        }
    return {
        "jsonrpc": "2.0",
        "id": req_id,
        "error": {"code": -32601, "message": f"Method not implemented: {method}"},
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="SDF-Studio Zero-Dependency Stdio MCP Server")
    parser.add_argument("--workspace", default=r"M:\Neyrosety\Conept-Art-3D-Modeler")
    parser.add_argument("--cli", default=os.environ.get("SDF_STUDIO_CLI", ""))
    args = parser.parse_args()

    ws = Path(args.workspace).resolve()
    cli = Path(args.cli) if args.cli else (ws / "build" / "bin" / "Release" / "sdf_studio_cli.exe")
    if not cli.exists():
        alt = ws / "build" / "Release" / "sdf_studio_cli.exe"
        if alt.exists():
            cli = alt

    bridge = WorkerBridge(ws, cli)
    try:
        while True:
            msg, framing = read_mcp_message(sys.stdin.buffer)
            if msg is None:
                break
            resp = handle_rpc(msg, bridge)
            if resp is not None:
                write_mcp_message(sys.stdout.buffer, resp, framing)
    finally:
        bridge.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
