import argparse
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request

BASE_URL = os.environ.get("SDF_TESTER_URL", "http://127.0.0.1:8792")


def req_json(path: str, method: str = "GET", payload=None, timeout: float = 180.0):
    data = None
    headers = {}
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json; charset=utf-8"
    req = urllib.request.Request(BASE_URL + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", errors="replace")
        try:
            return json.loads(body)
        except Exception:
            return {"ok": False, "error": f"HTTP {e.code}: {body}"}


def make_grid_copy(png_path: str):
    try:
        import cv2
    except ImportError:
        return None
    img = cv2.imread(png_path, cv2.IMREAD_COLOR)
    if img is None:
        return None
    h, w = img.shape[:2]
    over = img.copy()
    for x in range(0, w, 50):
        major = (x % 100 == 0)
        col = (255, 220, 60) if major else (110, 140, 160)
        cv2.line(over, (x, 0), (x, h), col, 1)
        if major and x > 0:
            cv2.putText(over, str(x), (x + 2, 16), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (0, 255, 255), 1)
    for y in range(0, h, 50):
        major = (y % 100 == 0)
        col = (255, 220, 60) if major else (110, 140, 160)
        cv2.line(over, (0, y), (w, y), col, 1)
        if major and y > 0:
            cv2.putText(over, str(y), (4, y - 3), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (0, 255, 255), 1)
    blended = cv2.addWeighted(img, 0.78, over, 0.22, 0.0)
    root, ext = os.path.splitext(png_path)
    out = f"{root}_grid{ext}"
    cv2.imwrite(out, blended)
    return out


def cmd_state(_args):
    res = req_json("/state")
    print(json.dumps(res, ensure_ascii=False, indent=2))
    return 0 if res.get("ok") else 1


def cmd_ui(args):
    q = urllib.parse.quote(args.query or "")
    extra = "&all=1" if args.all else ""
    res = req_json(f"/ui?q={q}{extra}")
    if not res.get("ok"):
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return 1
    if args.json:
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return 0
    for w in res.get("widgets", []):
        r = [round(v, 1) for v in w["rect"]]
        cx, cy = round(w["cx"], 1), round(w["cy"], 1)
        chk = " [CHK]" if w.get("checked") else ""
        dis = " [DIS]" if w.get("disabled") else ""
        vis = "" if w.get("visible") else " [CLIPPED]"
        dlbl = w.get("display_label") or w.get("label") or ""
        role = w.get("role") or ""
        val = w.get("value") or ""
        asset = w.get("asset_id") or ""
        meta = []
        if role:
            meta.append(f"role={role}")
        if val:
            meta.append(f"val={val!r}")
        if asset:
            meta.append(f"asset={asset!r}")
        if w.get("object_id"):
            meta.append(f"oid={w['object_id']}")
        if w.get("op_id"):
            meta.append(f"op={w['op_id']}")
        meta_s = (" {" + " ".join(meta) + "}") if meta else ""
        raw_s = f" raw={w['raw']!r}" if (w.get("raw") and w["raw"] != dlbl) else ""
        print(f"[{w['window']}] {dlbl!r}{raw_s} ({cx}, {cy}) rect={r}{chk}{dis}{vis}{meta_s}")
    return 0


def run_steps(steps):
    grid_targets = []
    for st in steps:
        if isinstance(st, dict) and st.get("op") == "screenshot" and st.get("grid"):
            grid_targets.append(st["path"])
    res = req_json("/act", method="POST", payload={"steps": steps})
    for gp in grid_targets:
        if os.path.exists(gp):
            gout = make_grid_copy(gp)
            if gout:
                res["grid_overlay"] = gout
    print(json.dumps(res, ensure_ascii=False, indent=2))
    return 0 if res.get("ok") else 1


def cmd_act(args):
    if args.file:
        with open(args.file, "r", encoding="utf-8-sig") as f:
            raw = f.read()
    else:
        raw = args.json
    obj = json.loads(raw)
    if isinstance(obj, list):
        steps = obj
    elif isinstance(obj, dict) and "steps" in obj:
        steps = obj["steps"]
    else:
        steps = [obj]
    return run_steps(steps)


def cmd_click(args):
    step = {
        "op": "click_widget",
        "label": args.label,
        "exact": bool(args.exact),
        "index": args.index,
        "button": args.button,
        "ctrl": bool(args.ctrl),
        "shift": bool(args.shift),
        "alt": bool(args.alt),
        "double": bool(args.double),
    }
    if args.window:
        step["window"] = args.window
    return run_steps([step])


def cmd_set_num(args):
    step = {
        "op": "set_numeric_widget",
        "label": args.label,
        "value": args.value,
        "exact": bool(args.exact),
        "index": args.index,
    }
    if args.window:
        step["window"] = args.window
    return run_steps([step])


def cmd_scroll(args):
    step = {
        "op": "scroll_widget",
        "delta": args.delta,
        "max_steps": args.max_steps,
        "exact": bool(args.exact),
    }
    if args.window:
        step["window"] = args.window
    if args.label:
        step["label"] = args.label
    return run_steps([step])


def cmd_key(args):
    return run_steps([{
        "op": "key",
        "key": args.key_name,
        "ctrl": bool(args.ctrl),
        "shift": bool(args.shift),
        "alt": bool(args.alt),
        "hold_frames": args.hold,
    }])


def cmd_type(args):
    return run_steps([{
        "op": "type",
        "text": args.text,
        "select_all": bool(args.select_all),
        "enter": not args.no_enter,
    }])


def cmd_wait_idle(args):
    return run_steps([{"op": "wait_idle", "max_frames": args.max_frames, "render": True}])


def cmd_shot(args):
    return run_steps([
        {"op": "wait", "frames": args.wait, "render": True},
        {"op": "screenshot", "path": args.path, "wait_frames": 2, "grid": args.grid},
    ])


def cmd_save_render(args):
    return run_steps([{"op": "save_render_png", "path": args.path, "target_spp": args.spp}])


def cmd_export_obj(args):
    return run_steps([{
        "op": "export_obj",
        "path": args.path,
        "spacing_mm": args.spacing_mm,
        "timeout_ms": args.timeout_ms,
    }])


def main():
    global BASE_URL
    p = argparse.ArgumentParser(description="SDF-Studio Real-UI Tester Client")
    p.add_argument("--url", default=None, help="Override SDF_TESTER_URL (e.g. http://127.0.0.1:8792)")
    sub = p.add_subparsers(dest="cmd", required=True)

    p_st = sub.add_parser("state", help="Get UI state snapshot (objects, stack, tabs, camera, windows)")
    p_st.set_defaults(func=cmd_state)

    p_ui = sub.add_parser("ui", help="Inspect live ImGui widgets with semantic labels and rects")
    p_ui.add_argument("query", nargs="?", default="")
    p_ui.add_argument("--all", action="store_true")
    p_ui.add_argument("--json", action="store_true")
    p_ui.set_defaults(func=cmd_ui)

    p_act = sub.add_parser("act", help="Execute a raw JSON step or steps list via /act")
    p_act.add_argument("json", nargs="?")
    p_act.add_argument("--file", "-f")
    p_act.set_defaults(func=cmd_act)

    p_cl = sub.add_parser("click", help="Click a named UI widget")
    p_cl.add_argument("label")
    p_cl.add_argument("--window", default="")
    p_cl.add_argument("--exact", action="store_true")
    p_cl.add_argument("--index", type=int, default=0)
    p_cl.add_argument("--button", type=int, default=0)
    p_cl.add_argument("--ctrl", action="store_true")
    p_cl.add_argument("--shift", action="store_true")
    p_cl.add_argument("--alt", action="store_true")
    p_cl.add_argument("--double", action="store_true")
    p_cl.set_defaults(func=cmd_click)

    p_sn = sub.add_parser("set-num", help="Ctrl+Click numeric Drag/Slider widget, enter exact number, press Enter")
    p_sn.add_argument("label")
    p_sn.add_argument("value")
    p_sn.add_argument("--window", default="")
    p_sn.add_argument("--exact", action="store_true")
    p_sn.add_argument("--index", type=int, default=0)
    p_sn.set_defaults(func=cmd_set_num)

    p_sc = sub.add_parser("scroll", help="Scroll a window/child pane (optionally until widget label becomes visible)")
    p_sc.add_argument("--window", default="")
    p_sc.add_argument("--label", default="")
    p_sc.add_argument("--delta", type=float, default=-3.0)
    p_sc.add_argument("--max-steps", type=int, default=16)
    p_sc.add_argument("--exact", action="store_true")
    p_sc.set_defaults(func=cmd_scroll)

    p_ky = sub.add_parser("key", help="Send keyboard key event")
    p_ky.add_argument("key_name")
    p_ky.add_argument("--ctrl", action="store_true")
    p_ky.add_argument("--shift", action="store_true")
    p_ky.add_argument("--alt", action="store_true")
    p_ky.add_argument("--hold", type=int, default=1)
    p_ky.set_defaults(func=cmd_key)

    p_tp = sub.add_parser("type", help="Send text characters into active text field")
    p_tp.add_argument("text")
    p_tp.add_argument("--select-all", action="store_true")
    p_tp.add_argument("--no-enter", action="store_true")
    p_tp.set_defaults(func=cmd_type)

    p_wi = sub.add_parser("wait-idle", help="Advance UI/render frames until GPU engine has no pending bricks")
    p_wi.add_argument("--max-frames", type=int, default=64)
    p_wi.set_defaults(func=cmd_wait_idle)

    p_sh = sub.add_parser("shot", help="Capture viewport+UI screenshot PNG")
    p_sh.add_argument("path")
    p_sh.add_argument("--wait", type=int, default=3)
    p_sh.add_argument("--grid", action="store_true")
    p_sh.set_defaults(func=cmd_shot)

    p_sr = sub.add_parser("save-render", help="Accumulate target SPP (e.g. PathRender) and save clean viewport PNG")
    p_sr.add_argument("path")
    p_sr.add_argument("--spp", type=int, default=64)
    p_sr.set_defaults(func=cmd_save_render)

    p_eo = sub.add_parser("export-obj", help="Export Dual-Contouring OBJ mesh through Studio")
    p_eo.add_argument("path")
    p_eo.add_argument("--spacing-mm", type=float, default=0.35)
    p_eo.add_argument("--timeout-ms", type=int, default=120000)
    p_eo.set_defaults(func=cmd_export_obj)

    args = p.parse_args()
    if args.url:
        BASE_URL = args.url.rstrip("/")
    sys.exit(args.func(args))


if __name__ == "__main__":
    main()
