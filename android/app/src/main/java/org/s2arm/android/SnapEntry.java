package org.s2arm.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;

/** 游戏内即时存档入口的纯逻辑（不 import android.*）。 */
final class SnapEntry {
    static final String EXTRA = "org.s2arm.android.SNAP_RESTORE";
    static final String REQUEST_FILE = "snap_restore_request";
    static final String MODE_FILE = "snapshot.mode";
    static final String DIR = "snapshot";
    static final String RESULT_FILE = "snap_result.tsv";
    /** 存档在跑的标记（statePath 下，和快照同一组 snapshot* 名字，删游戏时一起删）：发请求前写、内容是请求时刻；
     *  拿到结果或我们自己正常收局时删。下次开游戏还在 = 上一局存到一半被结束了（a76db89f8 U7：系统杀掉了存档中的进程）。 */
    static final String SAVING_FILE = DIR + ".saving";
    /** 缺省关：026f024f8 P1/P2 每款开关各 3 局取中位，PICO PARK 每帧 CPU 8.65 → 9.11 ms（+5.37%），超 5% 门槛。 */
    static final boolean DEFAULT_ON = false;

    private SnapEntry() {}

    private static String read(File f) {
        try { return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8); }
        catch (IOException e) { return null; }
    }

    static boolean enabled(File filesDir) { String v = read(new File(filesDir, MODE_FILE));
        if (v != null) { v = v.trim(); if (v.equals("1")) return true; if (v.equals("0")) return false; }
        return DEFAULT_ON;
    }
    static void setEnabled(File filesDir, boolean on) throws IOException { File tmp = new File(filesDir, MODE_FILE + ".tmp");
        Files.write(tmp.toPath(), modeEnv(on).getBytes(StandardCharsets.UTF_8));
        Files.move(tmp.toPath(), new File(filesDir, MODE_FILE).toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
    }
    static String modeEnv(boolean on) { return on ? "1" : "0"; }
    static File dir(File statePath) { return new File(statePath, DIR); }

    enum Item { SAVE, SAVE_OFF_ADDRESS, SAVE_OFF_LOGCAP, RESTORE, DELETE }

    static final class Row {
        final Item item;
        final boolean enabled;
        Row(Item item, boolean enabled) { this.item = item; this.enabled = enabled; }
    }

    static List<Row> menu(int state) { List<Row> rows = new ArrayList<>();
        if (state < 0) return rows;
        if ((state & 1) != 0) rows.add(new Row(Item.SAVE, true));
        else if (((state >> 1) & 3) == 1) rows.add(new Row(Item.SAVE_OFF_ADDRESS, false));
        else if (((state >> 1) & 3) == 2) rows.add(new Row(Item.SAVE_OFF_LOGCAP, false));
        if ((state & 32) != 0) {   // 有完整快照：恢复与删除不看开关（Q8-A），正在存 / 恢复时不可点
            boolean idle = (state & 16) == 0;
            rows.add(new Row(Item.RESTORE, idle));
            rows.add(new Row(Item.DELETE, idle));
        }
        return rows;
    }
    static boolean restoreWhileOff(int state) { return (state & 32) != 0 && (state & 8) == 0; }

    static final class Request {
        final boolean rollback;
        Request(boolean rollback) { this.rollback = rollback; }
    }

    static String requestText(String nonce, String titleId, boolean rollback) { return "v1\t" + nonce + "\t" + titleId + "\t" + (rollback ? "1" : "0") + "\n"; }
    static Request parseRequest(String text, String nonce, String titleId) { if (text == null || nonce == null || titleId == null || nonce.isEmpty() || titleId.isEmpty()) return null;
        String[] c = text.split("\t", -1);
        if (c.length != 4 || !c[0].equals("v1") || !c[1].equals(nonce) || !c[2].equals(titleId)) return null;
        String f = c[3].trim();
        if (f.equals("1")) return new Request(true);
        if (f.equals("0")) return new Request(false);
        return null;
    }

    enum Outcome { OK, NEEDS_CONFIRM, OLD, ELSEWHERE, BROKEN, MIDWAY, UNKNOWN }

    static Outcome parseResult(String tsv) { if (tsv == null) return Outcome.UNKNOWN;
        String result = null, cat = null;
        for (String line : tsv.split("\n")) {
            int tab = line.indexOf('\t');
            if (tab < 0) continue;
            String k = line.substring(0, tab), v = line.substring(tab + 1).trim();
            if (k.equals("结果") && result == null) result = v;
            else if (k.equals("分类") && cat == null) cat = v;
        }
        if ("恢复成功".equals(result)) return Outcome.OK;
        if (cat == null) return Outcome.UNKNOWN;
        switch (cat) {   // 分类串照 runtime/src/snapshot.c s2a_snap_result_note / s2a_snap_result_midway
            case "存档已变": return Outcome.NEEDS_CONFIRM;
            case "旧版快照": return Outcome.OLD;
            case "落点不同": return Outcome.ELSEWHERE;
            case "快照不完整或损坏": return Outcome.BROKEN;
            case "恢复中途失败": return Outcome.MIDWAY;
            default: return Outcome.UNKNOWN;
        }
    }
    private static File savingFile(File dir) { return new File(dir.getParentFile(), SAVING_FILE); }
    static void markSaving(File dir, long at) throws IOException { Files.write(savingFile(dir).toPath(), ("v1\t" + at + "\n").getBytes(StandardCharsets.UTF_8)); }
    static void clearSaving(File dir) { //noinspection ResultOfMethodCallIgnored: 不在也是要的状态
        savingFile(dir).delete();
    }
    /** 开游戏时调一次：有标记就删掉（只说一次）。回 true = 上一局存到一半被结束、这一刻没存上；
     *  快照不比请求旧（存完了，只是结果还没读到进程就没了）或标记读不懂，回 false。 */
    static boolean takeKilledSave(File dir) {
        File f = savingFile(dir);
        String t = read(f);
        if (t == null) return false;
        clearSaving(dir);
        String[] p = t.trim().split("\t");
        long at;
        try { if (p.length != 2 || !p[0].equals("v1")) return false; at = Long.parseLong(p[1]); }
        catch (NumberFormatException bad) { return false; }
        return when(dir) < at;
    }
    static long when(File dir) { // 同 ios/vpad.m snap_thumb：thumb.png、a_last.png，最后 manifest.tsv
        for (String n : new String[] {"thumb.png", "a_last.png", "manifest.tsv"}) {
            File f = new File(dir, n);
            if (f.isFile()) return f.lastModified();
        }
        return 0;
    }
    static long bytes(File dir) { File[] fs = dir.listFiles();
        long sum = 0;
        if (fs == null) return 0;
        for (File f : fs) {
            if (Files.isSymbolicLink(f.toPath()) || !f.isFile()) continue;
            sum += f.length();
        }
        return sum;
    }
}
