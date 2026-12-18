/**
 * @file shake.h
 * @brief QMC5883P 三轴快速往返摇动检测（纯 C11 算法，不依赖 ESP 或硬件驱动）
 *
 * 典型用法：
 *   shake_t state = {0};  // 必须零初始化
 *   if (shake_feed(&state, now_ms, x, y, z)) {
 *       // 本次调用刚确认了一次快速往返摇动
 *   }
 *
 * 每次取得 QMC5883P 原始三轴样本后调用一次 shake_feed()，标称周期 40 ms。
 * 算法跟踪一个缓慢变化的磁场基线，把“样本 - 基线”作为残余矢量：
 *   1. 残余幅度超过进入阈值才算一次明显摆动；
 *   2. 相邻两次明显摆动的矢量方向必须近似相反（方向反转阈值）；
 *   3. 至少 3 次方向交替，且全部发生在时间窗口内，才返回 true。
 * 触发只返回一次 true，随后进入约 2 s 冷却。时间比较全部使用 uint32_t
 * 无符号差值，因此支持毫秒时间戳自然回绕。算法只用整数运算，无堆分配。
 */
#ifndef SHAKE_H
#define SHAKE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ======================= 集中的可调阈值 ======================= */

/* QMC5883P 在 8 G 量程下的原始灵敏度，用于把 mG 阈值换算为 LSB。 */
#define SHAKE_LSB_PER_G                 3750

/* 明显摆动的进入/释放幅度阈值，单位毫高斯（1000 mG = 1 G）。
 * 两者之间的迟滞用于区分“回到基线附近”和“仍处在一次大摆动中”。 */
#define SHAKE_ON_THRESHOLD_MG           120
#define SHAKE_RELEASE_THRESHOLD_MG      45
#define SHAKE_ON_THRESHOLD_LSB          ((SHAKE_LSB_PER_G * SHAKE_ON_THRESHOLD_MG) / 1000)
#define SHAKE_RELEASE_THRESHOLD_LSB     ((SHAKE_LSB_PER_G * SHAKE_RELEASE_THRESHOLD_MG) / 1000)

/* 至少需要 3 次方向交替的明显摆动才会触发（必须 >= 3）。 */
#define SHAKE_MIN_SWINGS                3u

/* 从本序列第一次摆动到确认摆动的最大时间；超出则本序列作废。 */
#define SHAKE_SEQUENCE_WINDOW_MS        1000u

/* 触发后的冷却时间，约 2 s；期间不识别新的摇动。 */
#define SHAKE_COOLDOWN_MS               2000u

/* 样本间隔超过该值视为长断采：重建基线并清空摆动序列。
 * 标称 40 ms 样本下，200 ms 即允许连续丢失约 5 个样本。 */
#define SHAKE_MAX_SAMPLE_GAP_MS         200u

/* 方向反转判据：cos(夹角) <= -SHAKE_REVERSAL_NUM / SHAKE_REVERSAL_DEN。
 * 1/2 表示新矢量偏离“正相反方向”不超过 60 度（夹角至少 120 度）。 */
#define SHAKE_REVERSAL_NUM              1
#define SHAKE_REVERSAL_DEN              2

/* 基线慢速跟踪参数：
 *   baseline += clamp((sample - baseline) / DIVISOR, -MAX_STEP, +MAX_STEP)
 * 上限可避免大幅摆动或孤立尖峰把基线带偏，同时仍能跟随缓慢姿态漂移。 */
#define SHAKE_BASELINE_DIVISOR          16
#define SHAKE_BASELINE_MAX_STEP_LSB     64

/* ======================= 对外状态与接口 ======================= */

/* 除零初始化外，以下字段均由 shake_feed() 维护，调用者不要直接修改。 */
typedef struct {
    int32_t baseline[3];     /* 三轴慢速基线（LSB），数值始终位于 int16 原始量程内 */
    int32_t last_vec[3];     /* 本序列上一次有效摆动所用的残余矢量 */
    int32_t first_vec[3];    /* 本序列第一次有效摆动所用的残余矢量 */
    uint32_t last_ms;        /* 上一次调用的时间戳 */
    uint32_t sequence_ms;    /* 本序列第一次有效摆动的时刻 */
    uint32_t cooldown_ms;    /* 最近一次触发的时刻 */
    uint16_t swing_count;    /* 本序列已确认的方向交替摆动次数 */
    bool initialized;        /* 已用首个样本建立基线 */
    bool armed;              /* 残余已回落到释放阈值内，可把非反向的大摆动当作新起点 */
    bool cooling;            /* 冷却期进行中 */
} shake_t;

/**
 * 送入一个三轴原始样本。
 *
 * @param state  检测状态；必须由调用者零初始化（如 shake_t s = {0};）。
 *               传入 NULL 时安全返回 false。
 * @param now_ms 采样时刻（毫秒），可自然回绕；正常采样应单调递增。
 * @param x,y,z  QMC5883P 的 int16 原始读数。
 * @return 仅当本次调用刚好确认一次快速往返摇动时返回 true，每次摇动只返回一次。
 */
bool shake_feed(shake_t *state, uint32_t now_ms, int16_t x, int16_t y, int16_t z);

#ifdef __cplusplus
}
#endif

#endif /* SHAKE_H */
