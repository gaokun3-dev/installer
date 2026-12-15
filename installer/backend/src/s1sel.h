/* gk3boot 的第一级开机时从哪一槽加载第二级、会不会启动 Android：按第一级的规则（gk3boot 的 efi/stage1/stage1.c，
 * README §4.2）在主机上求值，选槽用与第一级同一个函数 gk3_s1_select。修复引导（bootmgr）换上第一级之前用它确认
 * Android 还能启动；容器测试的 test/linux/s1eval.c 也编进这一份。只依赖 libgk3core。
 *
 * 只看外层经 gk3-android.conf 启动第一级的情形：条目里没有 gk3.hint 与 gk3.slot，提示槽取 GK3 记录里的 last_slot，
 * 没有就是 _a。不扣 tries：第一级在选出槽、确认第二级之后才扣，不改变这一次选出的槽。BCB 不看：它只决定第二级之后
 * 进 recovery 还是执行端，不影响第一级从哪一槽加载第二级。第一级加载失败、第二级返回的情形不在其内（要真的运行）。 */
#ifndef GK3W_S1SEL_H
#define GK3W_S1SEL_H

#include <stdint.h>

#include "gk3core.h"

typedef struct {
    gk3_sel_kind kind;          /* 最后一轮的选槽种类 */
    int slot;                   /* 第一级从这一槽的 second 段加载第二级（0 = _a，1 = _b）；-1：两槽都没有可用的第二级，
                                 * 第一级走终止路径 */
    unsigned hint;              /* 提示槽 */
    uint8_t merge;              /* 虚拟 A/B 的合并状态（消息无效时 GK3_MERGE_UNKNOWN） */
    unsigned marked;            /* 第一级因为没有可用的第二级而在 BCAB 里标为不可启动的槽：bit 0 = _a，bit 1 = _b */
    gk3_err bcab_err;           /* kind 为 GK3_SEL_BCAB_INVALID 时 BCAB 哪一项坏了 */
} gk3w_s1_result;

/* misc 是 misc 分区的前 GK3_MISC_READ_SIZE 字节；s2ok[k] 不为 0 表示 boot_<k> 的 second 段里有第一级认得的第二级。
 * 求值同第一级：选出的槽种类是 boot 而没有第二级时，在 BCAB 的副本里把它标为不可启动、重新选槽；BCAB 无效时先看提示槽、
 * 再看另一槽；两槽都不可启动（noslot）、合并中（merging）时先看选出的那一槽（active 槽），再看另一槽 */
void gk3w_s1_eval(const uint8_t *misc, const int s2ok[2], gk3w_s1_result *out);

/* 第一级按这个结果启动 Android：种类是 boot，或者 BCAB 无效（不写 BCAB，启动有第二级的那一槽）。noslot、merging 时
 * 第一级只为执行端加载第二级，Android 不启动；slot 为 -1 时走终止路径 */
int gk3w_s1_boots_android(const gk3w_s1_result *r);

/* 选槽种类的名字：boot、bcab_invalid、noslot、merging（同第一级交给第二级的 gk3.s1sel） */
const char *gk3w_s1_kind_name(gk3_sel_kind k);

#endif
