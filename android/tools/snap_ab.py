#!/usr/bin/env python3
"""即时存档开关两臂读数汇总：--off 关臂局目录… --on 开臂局目录…，判「可缺省开 / 缺省关 / 判不了」。

局目录 = android/tools/run_game.py 的产出（frames.tsv / run-manifest.json / thermal.txt / battery.txt / host_logs/）。
读数口径照 android/AGENTS.md §5：平均帧率、超 1.5 倍目标帧间隔的帧占比、最差 5% 窗口帧率、
长帧超出目标间隔的总时长（每分钟秒数）、每帧 CPU 毫秒；每局标热状态和充电。
末行打 JSON：{"verdict", "metrics": {名: {off, on, off_range, on_range}}, "why", "runs": {off / on: [每局 {dir, thermal_status, charging, powered, battery_temp_c}]}}。

用法：python3 android/tools/snap_ab.py --off 局目录… --on 局目录… [--target 30|60] [--skip 60]
"""
import argparse, glob, json, math, os, re, statistics, sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import game_fps   # target()：host.log 里游戏请求的交换间隔 / 帧率表 / 真值表

# ---- Q1 拍板（2026-12-21，主人选 A：无人段读数不退步就缺省开；判据看数前定死，看过数据后不改）----
# 两款游戏各自比，开 / 关各 3 局取中位；四条同时满足才可缺省开。不设「区间重叠就算过」的口子。
MIN_RUNS = 3              # 每臂至少局数
HOT_THERMAL = 3           # 任一局 Thermal Status ≥ 3 判不了
LONG_FRAME_FACTOR = 1.5   # 「长帧」= 帧间隔 > 1.5 × 目标间隔（AGENTS §5）
LOW_FPS_DIV = 1.5         # 关臂平均帧率 < 目标 ÷ 1.5：占比项数的是常态节奏，② 改用长帧超出总时长（AGENTS §5）
Q1_FPS_DROP_MAX = 0.01    # ① 平均帧率中位降幅 ≤ 1%
Q1_LONG_PCT_ADD_MAX = 0.5  # ② 长帧占比开臂中位 ≤ 关臂中位 + 0.5 个百分点
Q1_LONG_TIME_MUL_MAX = 1.1  # ② 改用时：长帧超出总时长开臂中位 ≤ 关臂中位 × 1.1
Q1_WORST5_MIN_RATIO = 0.95  # ③ 最差 5% 窗口帧率开臂中位 ≥ 关臂中位 × 0.95
Q1_CPU_UP_MAX = 0.05      # ④ 每帧 CPU 时间中位增幅 ≤ 5%
MIN_COVER = 0.95          # frames.tsv 只收窗内最大的一块帧日志；覆盖率（run_game 记的 frame_log.cover.ratio）<0.95 的局，
#                           每帧 CPU（整窗 CPU ÷ 表内帧数）和 1 秒窗帧数（没帧的段读成 0 帧窗）都被带偏，判不了
SKIP_DEFAULT = 60         # run_game 的采集窗从「Game startup accepted」就开始，含加载：丢掉前 60 秒
# 最差 5% 窗口（Q1 定义）：采集窗按出图时间切成连续 1 秒的窗，丢掉最后不满 1 秒的那个，
# 取各窗帧数的第 5 百分位（最近秩）。
WORST_PCT = 0.05


class CannotJudge(Exception):
    pass


def worst5(counts):
    """各 1 秒窗帧数的第 5 百分位（最近秩：升序第 ceil(0.05 × N) 个）。"""
    c = sorted(counts)
    return c[max(1, math.ceil(WORST_PCT * len(c))) - 1]


def kept_frames(ts_ns, w0_ns, skip_s):
    """丢掉采集窗前 skip_s 秒的帧。"""
    cut = w0_ns + skip_s * 1_000_000_000
    return [t for t in ts_ns if t >= cut], cut


def _read(path):
    try:
        with open(path, errors="replace") as f:
            return f.read()
    except OSError:
        return None


def _target_of(run_dir):
    logs = sorted(glob.glob(os.path.join(run_dir, "host_logs", "host-*.log")))
    try:   # run_game 记了归属的，只读本局（session=unproven 是同 PID 的别局文件，026f024f8 wonder/on-2）；旧局目录没记就全读
        priv = json.loads(_read(os.path.join(run_dir, "run-manifest.json")) or "{}").get("private_logs")
    except ValueError:
        priv = None
    if priv is not None:
        bad = {p.get("name") for p in priv if p.get("session") == "unproven"}
        logs = [p for p in logs if os.path.basename(p) not in bad]
    text = "".join(_read(p) or "" for p in logs)
    fps, why, ok = game_fps.target(text, seg=True)   # 安卓直连只有「分时（目标帧率）」行，没有「帧节拍」行
    if not ok:
        raise CannotJudge(f"{run_dir}：{why}。先看 {run_dir}/host_logs/ 有没有本局的 host-*.log（run-manifest.json 的 "
                          "private_logs 里 session=bound 的那个）：没有就是 run_game 没拉回私有日志，重跑这一局；"
                          "有但没有这两种行，是局太短（不到 5 秒）或包早于这两行。确认游戏帧率后可用 --target 30|60 指定")
    return fps


def load_run(run_dir):
    rows = (_read(os.path.join(run_dir, "frames.tsv")) or "").splitlines()[1:]
    ts = [int(r.split("\t")[1]) for r in rows if r.count("\t") >= 1]
    try:
        manifest = json.loads(_read(os.path.join(run_dir, "run-manifest.json")) or "{}")
    except ValueError:
        manifest = {}
    thermal = re.search(r"Thermal Status:\s*(-?\d+)", _read(os.path.join(run_dir, "thermal.txt")) or "")
    battery = _read(os.path.join(run_dir, "battery.txt")) or ""
    temp = re.search(r"temperature:\s*(-?\d+)", battery)
    powered = re.findall(r"(AC|USB|Wireless|Dock) powered:\s*true", battery)
    win = manifest.get("frame_window_us")
    cover = (manifest.get("frame_log") or {}).get("cover")
    return {
        "cover_ratio": cover.get("ratio") if isinstance(cover, dict) else None,
        "w1_ns": win[1] * 1000 if win else (ts[-1] if ts else 0),
        "has_thermal": os.path.exists(os.path.join(run_dir, "thermal.txt")),
        "has_battery": "powered:" in battery,
        "dir": run_dir, "ts": ts, "cpu": manifest.get("cpu"), "pss_kb": manifest.get("pss_kb"),
        "w0_ns": win[0] * 1000 if win else (ts[0] if ts else 0),
        "thermal": int(thermal.group(1)) if thermal else None,
        "charging": bool(powered), "powered": powered,
        "temp_c": int(temp.group(1)) / 10 if temp else None,
    }


def analyze(run, target, skip_s):
    """一局的读数 dict；帧数不够判不了抛 CannotJudge。"""
    kept, cut = kept_frames(run["ts"], run["w0_ns"], skip_s)
    if len(kept) < 3:
        raise CannotJudge(f"{run['dir']}：丢掉前 {skip_s} 秒后只剩 {len(kept)} 帧")
    iv = [(b - a) / 1e6 for a, b in zip(kept, kept[1:])]     # 毫秒
    if sum(iv) <= 0:
        raise CannotJudge(f"{run['dir']}：丢掉前 {skip_s} 秒后帧时间戳没有前进")
    tgt_ms = 1000.0 / target
    long_n = sum(1 for x in iv if x > LONG_FRAME_FACTOR * tgt_ms)
    t0 = cut     # 1 秒窗从丢弃线起切（kept 全部 ≥ cut）
    # 完整 1 秒窗数算到采集窗末尾（不是最后一帧）：窗尾的停顿读成 0 帧窗；不满 1 秒的最后一窗丢掉
    n_win = int((max(run["w1_ns"], kept[-1]) - t0) // 1_000_000_000)
    if n_win < 1:
        raise CannotJudge(f"{run['dir']}：丢掉前 {skip_s} 秒后不足 1 秒，没有完整的 1 秒窗")
    counts = [0] * n_win
    for t in kept:
        k = int((t - t0) // 1_000_000_000)
        if k < n_win:
            counts[k] += 1
    m = {
        "avg_fps": len(iv) * 1000.0 / sum(iv),
        "long_frame_pct": 100.0 * long_n / len(iv),
        "long_frame_count": float(long_n),
        "worst5_fps": float(worst5(counts)),
        "long_over_s_per_min": sum(max(0.0, x - tgt_ms) for x in iv) / 1000.0 * 60.0 / (sum(iv) / 1000.0),
        "pss_mb": run["pss_kb"] / 1024.0 if run["pss_kb"] is not None else None,
        "thermal_status": run["thermal"],
        "battery_temp_c": run["temp_c"],
    }
    cpu = run["cpu"]
    if isinstance(cpu, dict) and "error" not in cpu and {"start", "end", "clk_tck"} <= set(cpu):
        # CPU 时间是整个采集窗的，帧数也按整个采集窗（不丢加载段），两者同口径
        m["cpu_ms_per_frame"] = ((cpu["end"] - cpu["start"]) * 1000.0 / cpu["clk_tck"]
                                 / max(1, len(run["ts"])))
    else:
        m["cpu_ms_per_frame"] = None
        m["cpu_error"] = cpu["error"] if isinstance(cpu, dict) and "error" in cpu else "run-manifest.json 没有 cpu 字段"
    return m


def _med(vals):
    vals = [v for v in vals if v is not None]
    return statistics.median(vals) if vals else None


def _rng(vals):
    vals = [v for v in vals if v is not None]
    return [min(vals), max(vals)] if vals else None


def _r(x):
    return round(x, 4) if isinstance(x, float) else x


def judge(off_dirs, on_dirs, target=None, skip_s=SKIP_DEFAULT):
    arms = {"off": off_dirs, "on": on_dirs}
    tags = {}   # 每局的热状态 / 充电 / 电池温度（设计 §6：每局都标），判不了时也列
    for name, dirs in arms.items():
        if len(dirs) < MIN_RUNS:
            return {"verdict": "判不了", "metrics": {}, "runs": tags,
                    "why": f"{'关' if name == 'off' else '开'}臂只有 {len(dirs)} 局，至少要 {MIN_RUNS} 局"}
    try:
        runs = {n: [load_run(d) for d in dirs] for n, dirs in arms.items()}
        tags = {n: [{"dir": r["dir"], "thermal_status": r["thermal"], "charging": r["charging"], "powered": r["powered"],
                     "battery_temp_c": r["temp_c"]} for r in rs] for n, rs in runs.items()}
        allruns = runs["off"] + runs["on"]
        hot = [r["dir"] for r in allruns if r["thermal"] is not None and r["thermal"] >= HOT_THERMAL]
        if hot:
            raise CannotJudge(f"Thermal Status ≥ {HOT_THERMAL} 的局：{', '.join(hot)}，机器太热，读数不可比")
        if len({r["charging"] for r in allruns}) > 1:
            raise CannotJudge("两臂（或同臂各局）充电状态不同：" + "；".join(
                f"{r['dir']}={'充电' if r['charging'] else '放电'}" for r in allruns))
        for r in allruns:
            if r["cover_ratio"] is None:
                raise CannotJudge(f"{r['dir']}：run-manifest.json 没有 frame_log.cover.ratio（帧表覆盖率未知）")
            if r["cover_ratio"] < MIN_COVER:
                raise CannotJudge(f"{r['dir']}：帧表只覆盖采集窗的 {r['cover_ratio']:.0%}（< {MIN_COVER:.0%}），"
                                  "每帧 CPU 和最差 5% 窗口都被带偏")
        for r in allruns:
            if not r["has_thermal"] or r["thermal"] is None:
                raise CannotJudge(f"{r['dir']}：thermal.txt 缺失或没有 Thermal Status 行，热状态未知")
            if not r["has_battery"]:
                raise CannotJudge(f"{r['dir']}：battery.txt 缺失或没有 powered 行，充电状态未知")
        targets = {target} if target else {_target_of(r["dir"]) for r in allruns}
        if len(targets) > 1:
            raise CannotJudge(f"各局目标帧率不一致：{sorted(targets)}（可用 --target 指定）")
        tgt = float(targets.pop())
        per = {n: [analyze(r, tgt, skip_s) for r in rs] for n, rs in runs.items()}
        bad = [m["cpu_error"] for ms in per.values() for m in ms if m["cpu_ms_per_frame"] is None]
        if bad:
            raise CannotJudge(f"每帧 CPU 判不了：{bad[0]}")
    except CannotJudge as e:
        return {"verdict": "判不了", "metrics": {}, "why": str(e), "runs": tags}

    names = ("avg_fps", "long_frame_pct", "long_frame_count", "worst5_fps", "long_over_s_per_min",
             "cpu_ms_per_frame", "pss_mb", "thermal_status", "battery_temp_c")
    metrics, med = {}, {}
    for n in names:
        col = {a: [m[n] for m in per[a]] for a in per}
        metrics[n] = {"off": _r(_med(col["off"])), "on": _r(_med(col["on"])),
                      "off_range": [_r(x) for x in _rng(col["off"]) or []] or None,
                      "on_range": [_r(x) for x in _rng(col["on"]) or []] or None}
        med[n] = (_med(col["off"]), _med(col["on"]))

    fails, notes = [], []
    (f_off, f_on) = med["avg_fps"]
    drop = (f_off - f_on) / f_off
    if drop > Q1_FPS_DROP_MAX + 1e-9:
        fails.append(f"① 平均帧率中位降幅 {drop * 100:.2f}% > {Q1_FPS_DROP_MAX * 100:g}%（关 {f_off:.2f} → 开 {f_on:.2f}）")
    if f_off < tgt / LOW_FPS_DIV:
        notes.append(f"关臂平均帧率中位 {f_off:.2f} < 目标 {tgt:g} ÷ {LOW_FPS_DIV:g}：② 改用「长帧超出总时长」")
        lo, ln = med["long_over_s_per_min"]
        if ln > lo * Q1_LONG_TIME_MUL_MAX + 1e-9:
            fails.append(f"② 长帧超出总时长开臂中位 {ln:.3f} 秒/分 > 关臂中位 {lo:.3f} × {Q1_LONG_TIME_MUL_MAX:g}")
    else:
        po, pn = med["long_frame_pct"]
        if pn > po + Q1_LONG_PCT_ADD_MAX + 1e-9:
            fails.append(f"② 超 {LONG_FRAME_FACTOR:g} 倍目标帧间隔的帧占比开臂中位 {pn:.2f}% > 关臂中位 {po:.2f}% + {Q1_LONG_PCT_ADD_MAX:g} 个百分点")
    wo, wn = med["worst5_fps"]
    if wn < wo * Q1_WORST5_MIN_RATIO - 1e-9:
        fails.append(f"③ 最差 5% 窗口帧率开臂中位 {wn:.2f} < 关臂中位 {wo:.2f} × {Q1_WORST5_MIN_RATIO:g}")
    co, cn = med["cpu_ms_per_frame"]
    up = (cn - co) / co if co else (0.0 if cn == 0 else float("inf"))
    if up > Q1_CPU_UP_MAX + 1e-9:
        fails.append(f"④ 每帧 CPU 时间中位增幅 {up * 100:.2f}% > {Q1_CPU_UP_MAX * 100:g}%（关 {co:.3f} → 开 {cn:.3f} ms）")
    if fails:
        return {"verdict": "缺省关", "metrics": metrics, "why": "；".join(fails + notes), "runs": tags}
    return {"verdict": "可缺省开", "metrics": metrics,
            "why": "；".join(["Q1 四条门槛（①帧率 ②长帧 ③最差 5% 窗口 ④每帧 CPU）都过"] + notes), "runs": tags}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--off", nargs="+", required=True, metavar="局目录")
    ap.add_argument("--on", nargs="+", required=True, metavar="局目录")
    ap.add_argument("--target", type=float, choices=(30, 60), help="目标帧率；缺省从各局 host_logs 判")
    ap.add_argument("--skip", type=float, default=SKIP_DEFAULT, help="丢掉采集窗前几秒（缺省 60，含加载）")
    a = ap.parse_args(argv)
    res = judge(a.off, a.on, a.target, a.skip)
    for n, m in res["metrics"].items():
        print(f"{n}\t关 {m['off']} {m['off_range']}\t开 {m['on']} {m['on_range']}")
    print(f"{res['verdict']}：{res['why']}")
    print(json.dumps(res, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
