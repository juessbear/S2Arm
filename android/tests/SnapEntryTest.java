package org.s2arm.android;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

/** SnapEntry 纯逻辑：开关文件、恢复请求对号、菜单模型、恢复结果分类、展示取值。 */
public final class SnapEntryTest {
    private static int checks;

    private static void check(boolean ok, String label) {
        checks++;
        if (!ok) throw new AssertionError(label);
    }

    private static void write(File f, String s) throws Exception {
        Files.write(f.toPath(), s.getBytes(StandardCharsets.UTF_8));
    }

    private static String rows(List<SnapEntry.Row> m) {
        StringBuilder b = new StringBuilder();
        for (SnapEntry.Row r : m) b.append(b.length() == 0 ? "" : ",").append(r.item).append(r.enabled ? "+" : "-");
        return b.toString();
    }

    // 文本照 runtime/src/snapshot.c s2a_snap_result_note / s2a_snap_result_midway 原样
    private static final String R_OK = "结果\t恢复成功\n";
    private static final String R_MOVED = "结果\t需要确认\n分类\t存档已变\n给玩家\t存这个快照之后，游戏又存过档\n";
    private static final String R_OLD = "结果\t拒绝\n分类\t旧版快照\n给玩家\t这一版接不上\n";
    private static final String R_WHERE = "结果\t拒绝\n分类\t落点不同\n给玩家\t这里接不上\n";
    private static final String R_BROKEN = "结果\t失败\n分类\t快照不完整或损坏\n给玩家\t这个快照读不了\n";
    private static final String R_MIDWAY = "结果\t失败\n分类\t恢复中途失败\n给玩家\t回到这一刻没成功\n时刻\t1700000000\n";

    public static void main(String[] args) throws Exception {
        File tmp = Files.createTempDirectory("snapentry").toFile();

        // 开关文件
        check(SnapEntry.enabled(tmp) == SnapEntry.DEFAULT_ON, "no file -> default");
        File mode = new File(tmp, SnapEntry.MODE_FILE);
        write(mode, "1\n");
        check(SnapEntry.enabled(tmp), "1\\n");
        write(mode, "0");
        check(!SnapEntry.enabled(tmp), "0");
        write(mode, " 1 ");
        check(SnapEntry.enabled(tmp), "padded 1");
        write(mode, "yes");
        check(SnapEntry.enabled(tmp) == SnapEntry.DEFAULT_ON, "yes -> default");
        SnapEntry.setEnabled(tmp, true);
        check(SnapEntry.enabled(tmp), "setEnabled true");
        SnapEntry.setEnabled(tmp, false);
        check(new File(tmp, SnapEntry.MODE_FILE).exists() && !SnapEntry.enabled(tmp), "setEnabled false");
        String[] left = tmp.list();
        check(left != null && left.length == 1 && left[0].equals(SnapEntry.MODE_FILE), "no temp residue");
        check("1".equals(SnapEntry.modeEnv(true)) && "0".equals(SnapEntry.modeEnv(false)), "modeEnv");
        check(new File("/s/x", SnapEntry.DIR).equals(SnapEntry.dir(new File("/s/x"))), "dir");

        // 菜单
        check(SnapEntry.menu(-1).isEmpty(), "menu(-1)");
        check(SnapEntry.menu(0).isEmpty(), "menu(0)");
        check("SAVE+".equals(rows(SnapEntry.menu(1))), "menu(1) " + rows(SnapEntry.menu(1)));
        check("SAVE+,RESTORE+,DELETE+".equals(rows(SnapEntry.menu(1 | 8 | 32))), "menu 1|8|32");
        check("SAVE+,RESTORE-,DELETE-".equals(rows(SnapEntry.menu(1 | 8 | 16 | 32))), "menu busy");
        check("SAVE_OFF_ADDRESS-".equals(rows(SnapEntry.menu(2))), "menu(2)");
        check("SAVE_OFF_LOGCAP-,RESTORE+,DELETE+".equals(rows(SnapEntry.menu(4 | 8 | 32))), "menu logcap");
        check("RESTORE+,DELETE+".equals(rows(SnapEntry.menu(32))), "menu(32)");
        check(SnapEntry.restoreWhileOff(32), "restoreWhileOff(32)");
        check(!SnapEntry.restoreWhileOff(1 | 8 | 32), "restoreWhileOff(1|8|32)");
        check(!SnapEntry.restoreWhileOff(1), "restoreWhileOff(1)");

        // 恢复请求
        String t = SnapEntry.requestText("n0nce", "010015100B514000", true);
        check("v1\tn0nce\t010015100B514000\t1\n".equals(t), "requestText");
        check("v1\tn0nce\t010015100B514000\t0\n".equals(SnapEntry.requestText("n0nce", "010015100B514000", false)), "requestText 0");
        SnapEntry.Request rq = SnapEntry.parseRequest(t, "n0nce", "010015100B514000");
        check(rq != null && rq.rollback, "parse rollback=1");
        rq = SnapEntry.parseRequest(SnapEntry.requestText("n0nce", "T", false), "n0nce", "T");
        check(rq != null && !rq.rollback, "parse rollback=0");
        check(SnapEntry.parseRequest(t, "other", "010015100B514000") == null, "nonce differs");
        check(SnapEntry.parseRequest(t, "n0nce", "0100000000000000") == null, "title differs");
        check(SnapEntry.parseRequest("v2\tn0nce\tT\t1\n", "n0nce", "T") == null, "version");
        check(SnapEntry.parseRequest("v1\tn0nce\tT\n", "n0nce", "T") == null, "missing column");
        check(SnapEntry.parseRequest("v1\tn0nce\tT\t2\n", "n0nce", "T") == null, "bad flag");
        check(SnapEntry.parseRequest(null, "n0nce", "T") == null, "null text");
        check(SnapEntry.parseRequest(t, null, "010015100B514000") == null, "null nonce");
        check(SnapEntry.parseRequest("v1\t\t010015100B514000\t1\n", "", "010015100B514000") == null, "empty nonce");   // 空随机串两边都空也不认
        check(SnapEntry.parseRequest("v1\tn0nce\t\t1\n", "n0nce", "") == null, "empty title");

        // 恢复结果
        check(SnapEntry.parseResult(R_OK) == SnapEntry.Outcome.OK, "OK");
        check(SnapEntry.parseResult(R_MOVED) == SnapEntry.Outcome.NEEDS_CONFIRM, "NEEDS_CONFIRM");
        check(SnapEntry.parseResult(R_OLD) == SnapEntry.Outcome.OLD, "OLD");
        check(SnapEntry.parseResult(R_WHERE) == SnapEntry.Outcome.ELSEWHERE, "ELSEWHERE");
        check(SnapEntry.parseResult(R_BROKEN) == SnapEntry.Outcome.BROKEN, "BROKEN");
        check(SnapEntry.parseResult(R_MIDWAY) == SnapEntry.Outcome.MIDWAY, "MIDWAY");
        check(SnapEntry.parseResult("") == SnapEntry.Outcome.UNKNOWN, "empty");
        check(SnapEntry.parseResult(null) == SnapEntry.Outcome.UNKNOWN, "null result");
        check(SnapEntry.parseResult("结果\t失败\n分类\t没见过的\n") == SnapEntry.Outcome.UNKNOWN, "unknown category");

        // when / bytes
        File d = new File(tmp, "d");
        check(d.mkdir(), "mkdir");
        check(SnapEntry.when(d) == 0, "when empty");
        File th = new File(d, "thumb.png"), al = new File(d, "a_last.png"), mf = new File(d, "manifest.tsv");
        write(th, "aaa");
        write(al, "bbbb");
        write(mf, "ccccc");
        check(th.setLastModified(3000000L) && al.setLastModified(2000000L) && mf.setLastModified(1000000L), "setLastModified");
        check(SnapEntry.when(d) == 3000000L, "when thumb");
        check(SnapEntry.bytes(d) == 12, "bytes " + SnapEntry.bytes(d));
        check(th.delete(), "rm thumb");
        check(SnapEntry.when(d) == 2000000L, "when a_last");
        check(al.delete(), "rm a_last");
        check(SnapEntry.when(d) == 1000000L, "when manifest");
        check(SnapEntry.bytes(d) == 5, "bytes after rm");
        check(SnapEntry.bytes(new File(tmp, "nope")) == 0, "bytes missing dir");

        // 存到一半被结束（U7-B）：发请求前写标记（记请求时刻），拿到结果或我们自己正常收局时删；下次开游戏读一次、删掉
        File st = new File(tmp, "state"); check(st.mkdir(), "mkdir state");
        File sd = SnapEntry.dir(st), flag = new File(st, SnapEntry.SAVING_FILE);
        check(SnapEntry.SAVING_FILE.startsWith(SnapEntry.DIR), "saving flag is a snapshot* name (deleted with the game's snapshots)");
        check(!SnapEntry.takeKilledSave(sd), "no flag -> nothing to say");
        SnapEntry.markSaving(sd, 5000000L);
        check(flag.isFile(), "markSaving writes the flag");
        SnapEntry.clearSaving(sd);
        check(!flag.exists() && !SnapEntry.takeKilledSave(sd), "clearSaving removes it: nothing to say");
        SnapEntry.markSaving(sd, 5000000L);
        check(SnapEntry.takeKilledSave(sd), "flag left, no snapshot -> the save was cut off");
        check(!flag.exists() && !SnapEntry.takeKilledSave(sd), "said once: flag consumed");
        check(sd.mkdir(), "mkdir snapshot");
        File sth = new File(sd, "thumb.png"); write(sth, "t");
        check(sth.setLastModified(4000000L), "older snapshot");
        SnapEntry.markSaving(sd, 5000000L);
        check(SnapEntry.takeKilledSave(sd) && !flag.exists(), "only an older snapshot -> the save was cut off");
        check(sth.setLastModified(5000000L), "snapshot as new as the request");
        SnapEntry.markSaving(sd, 5000000L);
        check(!SnapEntry.takeKilledSave(sd) && !flag.exists(), "snapshot not older than the request -> it finished (killed before the result was read): nothing to say");
        write(flag, "garbage");
        check(!SnapEntry.takeKilledSave(sd) && !flag.exists(), "unreadable flag -> nothing to say, consumed");

        System.out.println("SnapEntryTest: " + checks + " checks ok");
    }
}
