#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
LocalSend 3DS Lite - v6 修复补丁：
1. transfer_engine.c 槽位分配失败时先降单块再保底槽位，并与实际生效块大小对齐
2. 清理 bridge_srv.c 冗余 _zInK 变量及 localsend_srv.c 冗余 LS_DIRS/LS_DIR_CNT 常量
用法:
    cd /home/repos/localsend3ds-lite
    python3 apply_fix_v6.py
    make
"""

from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parent
SRC = ROOT / "source"


def patch_transfer_engine():
    p = SRC / "transfer_engine.c"
    t = p.read_text(encoding="utf-8")

    old_fallback = """        bool sawMemFail = false, sawThFail = false;
        for(int si = (int)slotIdx; si >= CFG_NSLOT_2; si--) {
            u32 slots = g_cfgNetSlotCounts[si];
            s->storage = (u8*)memalign(0x1000, (size_t)slots * s->blockSize);
            if(!s->storage) { sawMemFail = true; continue; }
            s->slotCount = slots;
            s->writerThread = threadCreate(writer_thread_fn, s, 0x10000, 0x20, 0, false);
            if(s->writerThread) {
                s->asyncEnabled = true;
                if(tele) tele->queueSlots = slots;
                break;
            }
            sawThFail = true;
            free(s->storage); s->storage = NULL; s->slotCount = 0;
        }

        if(s->asyncEnabled) {
            if(s->slotCount < reqSlots) {
                fb_report_add(&rep, "槽位:%lu->%lu(%s)",
                    (unsigned long)reqSlots, (unsigned long)s->slotCount,
                    (sawThFail && !sawMemFail) ? "线程不足" : "内存不足");
            }
        } else {
            /* 16/8/4/2 全失败 -> 逐级回落到 0槽(直通) */
            if(!alloc_direct_block(s, &rep)) {
                snprintf(errOut, errSize, "Slot OOM (0槽128K失败)");
                te_session_end(s, false, totalSize, errOut, errSize);
                return false;
            }
            fb_report_add(&rep, "槽位:%lu->0直通(%s)",
                (unsigned long)reqSlots,
                (sawThFail && !sawMemFail) ? "线程不足" : "内存不足");
        }"""

    new_fallback = """        bool sawMemFail = false, sawThFail = false;
        u32 origBlk = s->blockSize;
        u32 curBlk = origBlk;
        while(!s->asyncEnabled) {
            for(int si = (int)slotIdx; si >= CFG_NSLOT_2; si--) {
                u32 slots = g_cfgNetSlotCounts[si];
                s->storage = (u8*)memalign(0x1000, (size_t)slots * curBlk);
                if(!s->storage) { sawMemFail = true; continue; }
                s->blockSize = curBlk;
                s->slotCount = slots;
                s->writerThread = threadCreate(writer_thread_fn, s, 0x10000, 0x20, 0, false);
                if(s->writerThread) {
                    s->asyncEnabled = true;
                    if(tele) tele->queueSlots = slots;
                    break;
                }
                sawThFail = true;
                free(s->storage); s->storage = NULL; s->slotCount = 0;
            }
            if(s->asyncEnabled || curBlk <= 128 * 1024) break;
            curBlk /= 2;
        }

        if(s->asyncEnabled) {
            if(s->blockSize < origBlk) {
                fb_report_add(&rep, "单块:%luK->%luK(连续内存不足)",
                    (unsigned long)(origBlk / 1024), (unsigned long)(s->blockSize / 1024));
            }
            if(s->slotCount < reqSlots) {
                fb_report_add(&rep, "槽位:%lu->%lu(%s)",
                    (unsigned long)reqSlots, (unsigned long)s->slotCount,
                    (sawThFail && !sawMemFail) ? "线程不足" : "内存不足");
            }
        } else {
            s->blockSize = origBlk;
            if(!alloc_direct_block(s, &rep)) {
                snprintf(errOut, errSize, "Slot OOM (0槽128K失败)");
                te_session_end(s, false, totalSize, errOut, errSize);
                return false;
            }
            fb_report_add(&rep, "槽位:%lu->0直通(%s)",
                (unsigned long)reqSlots,
                (sawThFail && !sawMemFail) ? "线程不足" : "内存不足");
        }"""

    if new_fallback not in t:
        assert old_fallback in t, "未找到 transfer_engine.c 槽位回落块"
        t = t.replace(old_fallback, new_fallback, 1)
        p.write_text(t, encoding="utf-8")
        print("[更新] source/transfer_engine.c: 槽位分配先降单块再降槽位")
    else:
        print("[跳过] source/transfer_engine.c 已包含新回落逻辑")


def patch_bridge_and_localsend():
    bp = SRC / "bridge_srv.c"
    bt = bp.read_text(encoding="utf-8")
    zin_line = "            u32 _zInK = g_cfgZlibInBytes[g_settings.netZlibInIdx < CFG_ZIN_COUNT ? g_settings.netZlibInIdx : CFG_ZIN_32K] / 1024;\n"
    if zin_line in bt:
        bt = bt.replace(zin_line, "", 1)
        bp.write_text(bt, encoding="utf-8")
        print("[清理] source/bridge_srv.c: 移除冗余 _zInK")

    lp = SRC / "localsend_srv.c"
    lt = lp.read_text(encoding="utf-8")
    ls_dirs_block = 'static const char* const LS_DIRS[] = {"sdmc:/LocalSend","sdmc:/","sdmc:/3ds","sdmc:/roms","sdmc:/luma/titles"};\n#define LS_DIR_CNT (sizeof(LS_DIRS)/sizeof(LS_DIRS[0]))\n'
    if ls_dirs_block in lt:
        lt = lt.replace(ls_dirs_block, "", 1)
        lp.write_text(lt, encoding="utf-8")
        print("[清理] source/localsend_srv.c: 移除冗余 LS_DIRS/LS_DIR_CNT")


def main():
    if not SRC.exists():
        print(f"[错误] 找不到目录: {SRC}")
        sys.exit(1)
    patch_transfer_engine()
    patch_bridge_and_localsend()
    print("\n[完成] v6 修复已写入，请执行 make 编译。")


if __name__ == "__main__":
    main()

