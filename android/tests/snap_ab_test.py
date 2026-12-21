#!/usr/bin/env python3
"""android/tools/snap_ab.py 宿主单测：合成局目录（frames.tsv / run-manifest.json / thermal.txt / battery.txt），
按 Q1-A（无人段读数不退步）四条门槛判开关两臂。用例：
  steady-60 两臂稳定 → 可缺省开 | on-hitches 开臂每秒插 2 帧 60 ms → 占比项不过 | on-cpu 开臂每帧 CPU 多 10% |
  fps-overlap 开臂中位低 3%、区间重叠仍不过 | worst5 最差 5% 窗口等于手算值 | skip 前 60 秒加载段不计 |
  two-runs 一臂 2 局判不了 | hot Thermal Status 3 判不了 | charge 两臂充电状态不同判不了 | low-fps 关臂低于目标 ÷ 1.5 改比长帧超出总时长 |
  runs 每局的热状态、充电（哪路供电）、电池温度逐局列进 JSON（设计 §6）|
  android-seg 安卓直连只有「分时（目标帧率）」行，不给 --target 按占时取交换间隔 | unproven run_game 记成 session=unproven 的 host.log 不读。
负对照（脚本内变异）：最差 5% 改取平均 → worst5 必须红；--skip 不生效 → skip 必须红；逐局标签丢了供电来源 → runs 必须红；
  不读分时行 → android-seg 必须红；不看 private_logs 归属 → unproven 必须红。
"""
import contextlib, importlib.util, io, json, math, os, shutil, subprocess, sys, tempfile, unittest
from pathlib import Path
from unittest import mock

ANDROID = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("snap_ab", ANDROID / "tools" / "snap_ab.py")
snap_ab = importlib.util.module_from_spec(spec)
spec.loader.exec_module(snap_ab)

S = 1_000_000_000
W0_US = 5_000_000          # 采集窗起点（boot_us）
FRAMES_HEADER = "frame\tpresent_ns\tpresent_us\twall_us\tdisp_us\tdisp_seq\n"


def steady(seconds, fps=60, start_ns=0):
    """稳定 fps：每秒恰好 fps 帧，末尾补 seconds 整点那一帧（使最后一个完整 1 秒窗算完整）。"""
    ts = [start_ns + s * S + round(i * S / fps) for s in range(seconds) for i in range(fps)]
    return ts + [start_ns + seconds * S]


def per_second(counts, start_ns=0):
    """第 s 秒放 counts[s] 帧（秒内等距），末尾补一帧到整点。"""
    ts = [start_ns + s * S + round(i * S / n) for s, n in enumerate(counts) for i in range(n)]
    return ts + [start_ns + len(counts) * S]


def write_run(root, name, ts, cpu_ms_per_frame=4.0, clk=100, thermal=0, ac=False, pss_kb=300_000,
              temp=350, host_fps=None, cpu_error=None, with_cpu=True, tail_s=0, cover=None,
              thermal_file=True, battery_file=True, host_text=None, private_logs=None):
    """ts = 帧出图时间（ns，相对采集窗起点）；采集窗从 W0_US 起，窗末 = 最后一帧 + tail_s 秒（窗尾停顿）。
    cover = 帧表覆盖率（缺省按 run_game.write_frames 的算法：首尾帧跨度 ÷ 窗长）；"absent" = 不写这个字段。
    host_text = {文件名: 内容} 原样写进 host_logs/；private_logs = run-manifest.json 的 private_logs（run_game 记的归属）。"""
    d = Path(root) / name
    d.mkdir(parents=True)
    base = W0_US * 1000
    rows = [FRAMES_HEADER]
    for j in range(len(ts)):      # 每个 ts 一行（测试里不丢首帧，窗内帧数就是 ts 的个数）
        t = base + ts[j]
        gap = (ts[j] - ts[j - 1]) // 1000 if j else 0
        rows.append(f"{j}\t{t}\t{gap}\t{gap}\t\t\n")
    (d / "frames.tsv").write_text("".join(rows))
    w1_rel_us = ts[-1] // 1000 + 1 + tail_s * 1_000_000
    man = {"frame_window_us": [W0_US, W0_US + w1_rel_us], "pss_kb": pss_kb}
    if private_logs is not None:
        man["private_logs"] = private_logs
    if cover != "absent":
        ratio = cover if cover is not None else round((ts[-1] - ts[0]) / 1000 / w1_rel_us, 4)
        man["frame_log"] = {"cover": {"ratio": ratio}}
    if cpu_error:
        man["cpu"] = {"error": cpu_error}
    elif with_cpu:
        ticks = round(cpu_ms_per_frame * len(ts) * clk / 1000)
        man["cpu"] = {"pid": 4243, "start": 1000, "end": 1000 + ticks, "clk_tck": clk}
    (d / "run-manifest.json").write_text(json.dumps(man))
    if thermal_file:
        (d / "thermal.txt").write_text(f"IsStatusOverride: false\nThermal Status: {thermal}\n")
    if battery_file:
        (d / "battery.txt").write_text(f"Current Battery Service state:\n  AC powered: {str(ac).lower()}\n"
                                       f"  USB powered: false\n  temperature: {temp}\n")
    if host_fps is not None:
        (d / "host_logs").mkdir()
        (d / "host_logs" / "host-1-1-ab.log").write_text(
            f"[gal] 帧节拍：交换间隔 1，每帧 {1000 / host_fps:.1f} ms（{host_fps} 帧/秒）\n")
    for fn, text in (host_text or {}).items():
        (d / "host_logs").mkdir(exist_ok=True)
        (d / "host_logs" / fn).write_text(text)
    return str(d)


def seg_lines(spans):
    """安卓直连 rp_present.c 每 5 秒打的「分时（目标帧率）」行（格式照 graphics/nvn/replay/rp_fps_seg.h）：spans = [(交换间隔, 秒数)]。"""
    out, t = [], 100.0
    for itv, dur in spans:
        fps = 60 / max(itv, 1)
        out.append(f"[s2a] nvk present: 分时（目标帧率）：第 1/1 段 {t:.3f}–{t + dur:.3f} 秒（{dur:.2f} 秒）："
                   f"游戏申请交换间隔 {itv}（目标 {fps:.1f} 帧/秒、帧间隔 {1000 / fps:.1f} 毫秒）；"
                   f"上屏 {round(fps * dur)} 帧、实际 {fps:.1f} 帧/秒、达标 100%；超过目标间隔 1.5 倍 0 帧、超过 100 毫秒 0 帧\n")
        t += dur
    return "".join(out)


def inject_hitches(seconds, per_sec=2, long_ms=60, fps=60):
    """每秒 per_sec 个 long_ms 长帧，其余帧等距补满该秒（该秒的帧数少于 fps）。"""
    ts, t = [0], 0
    while t < seconds * S:
        sec_end = (t // S + 1) * S
        for _ in range(per_sec):
            t += long_ms * 1_000_000
            ts.append(t)
        step = S // fps
        while t + step < sec_end:
            t += step
            ts.append(t)
        t = sec_end
        ts.append(t)
    return ts


class SnapAbTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="s2a-snapab-")
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def arm(self, tag, make, n=3):
        return [write_run(self.tmp, f"{tag}{i}", *make(i)[:1], **make(i)[1]) for i in range(n)]

    def judge(self, off, on, **kw):
        kw.setdefault("target", 60)
        return snap_ab.judge(off, on, **kw)

    # ---- 基本判定 ----
    def test_steady_60_both_arms_can_default_on(self):
        off = self.arm("off", lambda i: (steady(90), {}))
        on = self.arm("on", lambda i: (steady(90), {}))
        r = self.judge(off, on)
        self.assertEqual("可缺省开", r["verdict"], r["why"])
        self.assertAlmostEqual(60.0, r["metrics"]["avg_fps"]["off"], delta=0.05)
        self.assertEqual(60.0, r["metrics"]["worst5_fps"]["on"])
        self.assertAlmostEqual(4.0, r["metrics"]["cpu_ms_per_frame"]["on"], delta=0.1)
        self.assertAlmostEqual(300_000 / 1024, r["metrics"]["pss_mb"]["on"], places=2)
        self.assertEqual(0.0, r["metrics"]["long_frame_pct"]["on"])
        self.assertEqual(35.0, r["metrics"]["battery_temp_c"]["off"])
        for k in ("off", "on", "off_range", "on_range"):
            self.assertIn(k, r["metrics"]["avg_fps"])

    def test_on_hitches_fails_long_frame_share(self):
        off = self.arm("off", lambda i: (steady(90), {}))
        on = self.arm("on", lambda i: (inject_hitches(90), {}))
        r = self.judge(off, on)
        self.assertEqual("缺省关", r["verdict"])
        self.assertIn("1.5 倍", r["why"])
        self.assertGreater(r["metrics"]["long_frame_count"]["on"], 0)

    def test_on_cpu_ten_percent_more_fails(self):
        off = self.arm("off", lambda i: (steady(90), {"cpu_ms_per_frame": 4.0}))
        on = self.arm("on", lambda i: (steady(90), {"cpu_ms_per_frame": 4.4}))
        r = self.judge(off, on)
        self.assertEqual("缺省关", r["verdict"])
        self.assertIn("④", r["why"])
        self.assertNotIn("①", r["why"])

    def test_cpu_five_percent_more_is_ok(self):
        off = self.arm("off", lambda i: (steady(90), {"cpu_ms_per_frame": 4.0}))
        on = self.arm("on", lambda i: (steady(90), {"cpu_ms_per_frame": 4.16}))   # +4%
        self.assertEqual("可缺省开", self.judge(off, on)["verdict"])

    def test_fps_overlap_does_not_pass(self):
        # 开臂平均帧率中位低 3%（58.2 对 60），逐局区间 [57.6, 60.0] 与关臂 [59.9, 60.1] 重叠：没有「重叠就算过」
        off_fps = (59.9, 60.0, 60.1)
        on_fps = (60.0, 58.2, 57.6)
        off = [write_run(self.tmp, f"off{i}", [round(k * S / f) for k in range(int(90 * f) + 1)]) for i, f in enumerate(off_fps)]
        on = [write_run(self.tmp, f"on{i}", [round(k * S / f) for k in range(int(90 * f) + 1)]) for i, f in enumerate(on_fps)]
        r = self.judge(off, on)
        m = r["metrics"]["avg_fps"]
        self.assertLessEqual(m["on_range"][0], m["off_range"][1])
        self.assertGreaterEqual(m["on_range"][1], m["off_range"][0])      # 区间确实重叠
        self.assertEqual("缺省关", r["verdict"])
        self.assertIn("①", r["why"])

    # ---- 读数口径 ----
    def test_worst5_matches_hand_calc(self):
        # 20 个完整 1 秒窗，只有第 5 秒掉到 30 帧：N=20，最近秩 ceil(0.05×20)=1 → 升序第 1 个 = 30
        counts = [60] * 20
        counts[5] = 30
        run = write_run(self.tmp, "w20", per_second(counts))
        m = snap_ab.analyze(snap_ab.load_run(run), 60, 0)
        self.assertEqual(30.0, m["worst5_fps"])
        # 40 个窗里同样只有一个窗 30 帧：ceil(0.05×40)=2 → 升序第 2 个 = 60（一个窗不到 5%，不算最差 5%）
        counts = [60] * 40
        counts[7] = 30
        run = write_run(self.tmp, "w40", per_second(counts))
        m = snap_ab.analyze(snap_ab.load_run(run), 60, 0)
        self.assertEqual(60.0, m["worst5_fps"])
        # 末尾不满 1 秒的窗丢掉：19 个完整窗（60 帧）+ 末尾 0.5 秒（只有 10 帧）→ 没有掉出 60
        ts = steady(19)[:-1] + [19 * S + round(i * S / 20) for i in range(10)]
        run = write_run(self.tmp, "wtail", ts)
        m = snap_ab.analyze(snap_ab.load_run(run), 60, 0)
        self.assertEqual(60.0, m["worst5_fps"])

    def test_worst5_percentile_helper(self):
        self.assertEqual(30, snap_ab.worst5([60] * 19 + [30]))
        self.assertEqual(60, snap_ab.worst5([60] * 39 + [30]))
        self.assertEqual(7, snap_ab.worst5([7]))      # 窗数少于 20 时取最小值

    def test_skip_drops_loading_window(self):
        # 前 60 秒全是 200 ms 的帧（加载），之后 30 秒稳定 60 帧
        load = [i * 200_000_000 for i in range(300)]
        ts = load + [60 * S + t for t in steady(30)]
        run = write_run(self.tmp, "skip", ts)
        m = snap_ab.analyze(snap_ab.load_run(run), 60, 60)
        self.assertAlmostEqual(60.0, m["avg_fps"], delta=0.05)
        self.assertEqual(0.0, m["long_frame_pct"])
        self.assertEqual(60.0, m["worst5_fps"])
        m0 = snap_ab.analyze(snap_ab.load_run(run), 60, 0)
        self.assertLess(m0["avg_fps"], 30)
        # 命令行缺省 --skip 60
        off = [write_run(self.tmp, f"so{i}", ts) for i in range(3)]
        on = [write_run(self.tmp, f"sn{i}", ts) for i in range(3)]
        self.assertEqual("可缺省开", snap_ab.judge(off, on, 60)["verdict"])

    def test_target_from_host_log(self):
        off = self.arm("off", lambda i: (steady(90, 30), {"host_fps": 30}))
        on = self.arm("on", lambda i: (steady(90, 30), {"host_fps": 30}))
        r = snap_ab.judge(off, on)            # 不给 target：从 host_logs 判
        self.assertEqual("可缺省开", r["verdict"], r["why"])
        self.assertEqual(0.0, r["metrics"]["long_frame_pct"]["off"])    # 30 帧档 33 ms 不超 50 ms

    def test_target_unreadable_cannot_judge(self):
        off = self.arm("off", lambda i: (steady(90), {}))
        on = self.arm("on", lambda i: (steady(90), {}))
        r = snap_ab.judge(off, on)
        self.assertEqual("判不了", r["verdict"])
        self.assertIn("帧节拍", r["why"])
        # 能照做的提示：说清两种行都没有、先查哪儿、怎么手工指定
        for want in ("分时（目标帧率）", "host_logs", "private_logs", "--target 30|60"):
            self.assertIn(want, r["why"])

    # 026f024f8 P1 真机 12 局（安卓直连）：host.log 只有 rp_present.c 的「分时（目标帧率）」行，没有苹果 host_adapt.m 打的「帧节拍」行
    def test_target_from_android_segment_lines(self):
        blip = {"host-1-7-a.log": seg_lines([(1, 5.0), (2, 0.2), (1, 4.8), (2, 0.3), (1, 5.0)])}  # 间隔 1 为主、偶尔单帧切 2：按占时取 1
        off = self.arm("off", lambda i: (steady(90), {"host_text": blip}))
        on = self.arm("on", lambda i: (steady(90), {"host_text": blip}))
        r = snap_ab.judge(off, on)            # 不给 target
        self.assertEqual("可缺省开", r["verdict"], r["why"])
        self.assertAlmostEqual(60.0, r["metrics"]["avg_fps"]["off"], delta=0.05)
        half = {"host-1-7-a.log": seg_lines([(2, 5.0), (1, 0.5), (2, 5.0)])}
        d = write_run(self.tmp, "half", steady(90, 30), host_text=half)
        self.assertEqual(30.0, snap_ab._target_of(d))

    def test_unproven_host_log_not_read(self):
        # run_game 把 mtime / uuid 对不上的同 PID 私有日志记成 session=unproven（026f024f8 wonder/on-2）：不算本局
        logs = {"host-1-9-old.log": "[gal] 帧节拍：交换间隔 2，每帧 33.3 ms（30 帧/秒）\n",
                "host-1-9-new.log": seg_lines([(1, 5.0)])}
        priv = [{"name": "host-1-9-old.log", "session": "unproven"}, {"name": "host-1-9-new.log", "session": "bound"}]
        d = write_run(self.tmp, "mixed", steady(90), host_text=logs, private_logs=priv)
        self.assertEqual(60.0, snap_ab._target_of(d))
        d2 = write_run(self.tmp, "nomanifest", steady(90), host_text=logs)   # 旧局目录没有 private_logs：照旧全读
        self.assertEqual(30.0, snap_ab._target_of(d2))

    # ---- 判不了 ----
    def test_two_runs_in_one_arm_cannot_judge(self):
        off = self.arm("off", lambda i: (steady(90), {}), n=2)
        on = self.arm("on", lambda i: (steady(90), {}))
        r = self.judge(off, on)
        self.assertEqual("判不了", r["verdict"])
        self.assertIn("2 局", r["why"])

    def test_hot_run_cannot_judge(self):
        off = self.arm("off", lambda i: (steady(90), {"thermal": 3 if i == 1 else 0}))
        on = self.arm("on", lambda i: (steady(90), {}))
        r = self.judge(off, on)
        self.assertEqual("判不了", r["verdict"])
        self.assertIn("Thermal", r["why"])

    def test_charge_state_differs_cannot_judge(self):
        off = self.arm("off", lambda i: (steady(90), {"ac": True}))
        on = self.arm("on", lambda i: (steady(90), {"ac": False}))
        r = self.judge(off, on)
        self.assertEqual("判不了", r["verdict"])
        self.assertIn("充电", r["why"])

    def test_cpu_error_cannot_judge_cpu(self):
        off = self.arm("off", lambda i: (steady(90), {}))
        on = self.arm("on", lambda i: (steady(90), {"cpu_error": "采集窗内 pkg:game 换了进程"} if i == 0 else {}))
        r = self.judge(off, on)
        self.assertEqual("判不了", r["verdict"])
        self.assertIn("CPU", r["why"])

    def test_partial_frame_coverage_cannot_judge(self):
        # frames.tsv 只收到窗内一块帧日志：覆盖率 50% → 判不了，why 带比例
        off = self.arm("off", lambda i: (steady(90), {}))
        on = self.arm("on", lambda i: (steady(90), {"cover": 0.5 if i == 2 else None}))
        r = self.judge(off, on)
        self.assertEqual("判不了", r["verdict"])
        self.assertIn("覆盖", r["why"])
        self.assertIn("50%", r["why"])
        # 刚好 0.95 放行
        on_ok = self.arm("onok", lambda i: (steady(90), {"cover": 0.95}))
        self.assertEqual("可缺省开", self.judge(off, on_ok)["verdict"])

    def test_missing_cover_cannot_judge(self):
        off = self.arm("off", lambda i: (steady(90), {}))
        on = self.arm("on", lambda i: (steady(90), {"cover": "absent"}))
        r = self.judge(off, on)
        self.assertEqual("判不了", r["verdict"])
        self.assertIn("覆盖率未知", r["why"])

    def test_tail_stall_counts_as_empty_windows(self):
        # 采集窗 100 秒，帧在第 97 秒就停了（停顿 3 秒 < 5%，覆盖率 0.97 放行）：
        # 丢前 60 秒后 40 个窗，末 3 个是 0 帧窗 → 3/40 > 5%，最近秩 ceil(0.05×40)=2 → 最差 5% 窗口 = 0
        run = write_run(self.tmp, "tail", steady(97), tail_s=3)
        m = snap_ab.analyze(snap_ab.load_run(run), 60, 60)
        self.assertEqual(0.0, m["worst5_fps"])
        # 窗末没停顿的同一份帧：不受影响
        run = write_run(self.tmp, "notail", steady(97))
        self.assertEqual(60.0, snap_ab.analyze(snap_ab.load_run(run), 60, 60)["worst5_fps"])
        # 判决层：开臂有窗尾停顿 → ③ 不过
        off = self.arm("off", lambda i: (steady(100), {}))
        on = self.arm("on", lambda i: (steady(97), {"tail_s": 3}))
        r = self.judge(off, on)
        self.assertEqual("缺省关", r["verdict"])
        self.assertIn("③", r["why"])

    def test_missing_thermal_or_battery_cannot_judge(self):
        on = self.arm("on", lambda i: (steady(90), {}))
        off = self.arm("off", lambda i: (steady(90), {"thermal_file": False}))
        r = self.judge(off, on)
        self.assertEqual(("判不了", True), (r["verdict"], "thermal.txt" in r["why"]))
        off = self.arm("offb", lambda i: (steady(90), {"battery_file": False}))
        r = self.judge(off, on)
        self.assertEqual(("判不了", True), (r["verdict"], "battery.txt" in r["why"]))

    def test_zero_span_frames_cannot_judge(self):
        run = write_run(self.tmp, "flat", [0, 0, 0, 0])
        with self.assertRaises(snap_ab.CannotJudge):
            snap_ab.analyze(snap_ab.load_run(run), 60, 0)

    # ---- 低帧率改比长帧超出总时长 ----
    def test_low_fps_switches_to_long_frame_time(self):
        # 目标 60，关臂只有 30 帧：每帧都超 25 ms，占比恒 100%，不是卡顿
        off = self.arm("off", lambda i: (steady(90, 30), {}))
        on = self.arm("on", lambda i: (steady(90, 30), {}))
        r = self.judge(off, on)
        self.assertEqual("可缺省开", r["verdict"], r["why"])
        self.assertIn("改用", r["why"])
        self.assertEqual(100.0, r["metrics"]["long_frame_pct"]["on"])
        # 开臂多出每秒 2 个 60 ms 长帧：占比仍 100%（比不出），改比的长帧超出总时长判红
        on_bad = self.arm("onb", lambda i: (inject_hitches(90, fps=30), {}))
        r = self.judge(off, on_bad)
        self.assertEqual("缺省关", r["verdict"])
        self.assertIn("长帧超出总时长", r["why"])
        self.assertIn("改用", r["why"])

    # ---- 每局标热状态和充电（设计 §6）----
    def test_runs_are_tagged_with_thermal_and_charging(self):
        off = self.arm("off", lambda i: (steady(90), {"thermal": i, "ac": True, "temp": 300 + i}))
        on = self.arm("on", lambda i: (steady(90), {"thermal": 2 - i, "ac": True, "temp": 310 + i}))
        r = self.judge(off, on)
        self.assertEqual("可缺省开", r["verdict"], r["why"])
        self.assertEqual([{"dir": off[i], "thermal_status": i, "charging": True, "powered": ["AC"], "battery_temp_c": 30.0 + i / 10} for i in range(3)],
                         r["runs"]["off"])
        self.assertEqual([2, 1, 0], [x["thermal_status"] for x in r["runs"]["on"]])
        # 判不了的也逐局列（热的那局看得到是哪一局）
        hot = self.arm("hot", lambda i: (steady(90), {"thermal": 3 if i == 1 else 0}))
        r = self.judge(hot, on)
        self.assertEqual("判不了", r["verdict"])
        self.assertEqual([0, 3, 0], [x["thermal_status"] for x in r["runs"]["off"]])
        self.assertEqual([False] * 3, [x["charging"] for x in r["runs"]["off"]])
        self.assertEqual([[]] * 3, [x["powered"] for x in r["runs"]["off"]])

    # ---- 命令行 ----
    def test_cli_last_line_is_json(self):
        off = self.arm("off", lambda i: (steady(90), {}))
        on = self.arm("on", lambda i: (steady(90), {}))
        p = subprocess.run([sys.executable, str(ANDROID / "tools" / "snap_ab.py"), "--target", "60",
                            "--off", *off, "--on", *on], capture_output=True, text=True)
        self.assertEqual(0, p.returncode, p.stderr)
        res = json.loads(p.stdout.strip().splitlines()[-1])
        self.assertEqual({"verdict", "metrics", "why", "runs"}, set(res))
        self.assertEqual(3, len(res["runs"]["on"]))
        self.assertEqual("可缺省开", res["verdict"])


def negative_controls():
    """【负对照】变异后对应用例必须红：证明用例咬得住。"""
    def red(test_name, patch):
        suite = unittest.TestSuite([SnapAbTest(test_name)])
        res = unittest.TestResult()
        with patch:
            suite.run(res)
        return bool(res.failures or res.errors)

    ok = True
    # 最差 5% 窗口改成取平均
    if not red("test_worst5_matches_hand_calc", mock.patch.object(snap_ab, "worst5", lambda c: sum(c) / len(c))):
        print("负对照失败：最差 5% 改取平均后 worst5 仍绿"); ok = False
    # --skip 不生效（丢弃线退回采集窗起点）
    ignore_skip = lambda ts, w0, skip: ([t for t in ts if t >= w0], w0)
    if not red("test_skip_drops_loading_window", mock.patch.object(snap_ab, "kept_frames", ignore_skip)):
        print("负对照失败：skip 不生效后 skip 仍绿"); ok = False
    # 逐局标签不带供电来源（只留充电真假）
    real_load = snap_ab.load_run
    no_powered = lambda d: dict(real_load(d), powered=[])
    if not red("test_runs_are_tagged_with_thermal_and_charging", mock.patch.object(snap_ab, "load_run", no_powered)):
        print("负对照失败：逐局标签丢了供电来源仍绿"); ok = False
    # 不读安卓「分时（目标帧率）」行（退回 026f024f8 的只认「帧节拍」行）
    real_target = snap_ab.game_fps.target
    if not red("test_target_from_android_segment_lines",
               mock.patch.object(snap_ab.game_fps, "target", lambda hl, seg=False: real_target(hl))):
        print("负对照失败：不读分时行后安卓直连用例仍绿"); ok = False
    # 不看 private_logs 归属（别局 unproven 文件也读）
    if not red("test_unproven_host_log_not_read", mock.patch.object(snap_ab.json, "loads", lambda t: {})):
        print("负对照失败：不看归属后 unproven 用例仍绿"); ok = False
    return ok


if __name__ == "__main__":
    if len(sys.argv) == 1:
        res = unittest.main(exit=False, verbosity=2).result
        print("【负对照开始】", flush=True)    # 变异按设计红的输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
        nc = negative_controls()
        print("【负对照结束】", flush=True)
        sys.exit(0 if res.wasSuccessful() and nc else 1)
    unittest.main()
