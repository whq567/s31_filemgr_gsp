/**
 * @file shake.c
 * @brief QMC5883P 快速往返摇动检测的纯整数实现。
 *
 * 设计要点：
 *  - 残余矢量 = 当前样本 - 慢速基线。基线每样本最多移动 64 LSB，因此摇动和
 *    孤立尖峰不会把基线带偏，而缓慢的姿态漂移仍会被跟上。
 *  - 用幅度平方做阈值比较；用 64 位点积判方向、用整数平方根求矢量长度，
 *    残余各分量绝对值不超过 65535，所有中间量均不会溢出。
 *  - 一旦出现方向近似相反的、达到幅度阈值的残余矢量，就认为发生了一次反向
 *    摆动，不要求中间必须采到“低于释放阈值”的样本。这样 40 ms 稀疏采样下，
 *    大幅度快速摆动即使跳过零点附近也能正常计数。
 *  - 第三次及以后的反向摆动还要求与首次摆动大致同向，用来排除沿单一方向
 *    持续旋转的慢转；方向反转失败或未反转但已回到基线的显著摆动会重新开始
 *    候选序列。
 *  - 冷却、序列窗口和长断采全部使用 uint32_t 无符号时间差，天然支持回绕。
 */
#include "shake.h"

#include <stddef.h>

/* 集中阈值的合法性检查，配置错误在编译期暴露。 */
_Static_assert(SHAKE_MIN_SWINGS >= 3u, "SHAKE_MIN_SWINGS must be at least 3");
_Static_assert(SHAKE_MIN_SWINGS <= UINT16_MAX, "SHAKE_MIN_SWINGS does not fit in shake_t");
_Static_assert(SHAKE_ON_THRESHOLD_LSB > SHAKE_RELEASE_THRESHOLD_LSB,
               "shake ON threshold must exceed RELEASE threshold");
_Static_assert(SHAKE_RELEASE_THRESHOLD_LSB > 0, "shake RELEASE threshold must be positive");
_Static_assert(SHAKE_SEQUENCE_WINDOW_MS > 0u, "shake sequence window must be positive");
_Static_assert(SHAKE_REVERSAL_NUM > 0, "shake reversal numerator must be positive");
_Static_assert(SHAKE_REVERSAL_DEN >= SHAKE_REVERSAL_NUM,
               "shake reversal ratio must not exceed 1");
_Static_assert(SHAKE_BASELINE_DIVISOR > 0, "shake baseline divisor must be positive");
_Static_assert(SHAKE_BASELINE_MAX_STEP_LSB > 0, "shake baseline step must be positive");

/* 三轴矢量的长度平方。v[i] 的取值范围是 [-65535, 65535]。 */
static uint64_t shake_norm2(const int32_t v[3])
{
    uint64_t n = 0u;
    unsigned i;

    for (i = 0u; i < 3u; ++i) {
        const int64_t c = (int64_t)v[i];
        n += (uint64_t)(c * c);
    }
    return n;
}

/* 三轴矢量的点积，最坏量级约 3 * 65535^2，远小于 int64_t 上限。 */
static int64_t shake_dot(const int32_t a[3], const int32_t b[3])
{
    int64_t dot = 0;
    unsigned i;

    for (i = 0u; i < 3u; ++i) {
        dot += (int64_t)a[i] * (int64_t)b[i];
    }
    return dot;
}

/* 整数平方根（向下取整）。逐位法，只依赖整数运算。 */
static uint64_t shake_isqrt(uint64_t value)
{
    uint64_t remainder = value;
    uint64_t root = 0u;
    uint64_t bit = UINT64_C(1) << 62;

    while (bit > remainder) {
        bit >>= 2;
    }
    while (bit != 0u) {
        if (remainder >= root + bit) {
            remainder -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

/* 判断 b 是否与 a 近似反向：点积为负，且 cos(夹角) <= -NUM/DEN。 */
static bool shake_is_reversed(const int32_t a[3], const int32_t b[3])
{
    const int64_t dot = shake_dot(a, b);
    uint64_t opposite;
    uint64_t a_len;
    uint64_t b_len;

    if (dot >= 0) {
        return false;
    }

    /* dot 的绝对值远小于 INT64_MIN 的绝对值，取负不会溢出。 */
    opposite = (uint64_t)(-dot);
    a_len = shake_isqrt(shake_norm2(a));
    b_len = shake_isqrt(shake_norm2(b));

    /* 使用向下取整的长度，只会让判据极其轻微地变宽松，不影响整数安全性。 */
    return opposite * (uint64_t)SHAKE_REVERSAL_DEN >=
           (uint64_t)SHAKE_REVERSAL_NUM * a_len * b_len;
}

/* 判断 b 是否与 a 大致同向（夹角小于 90 度），用于检查第三次摆动。 */
static bool shake_is_aligned(const int32_t a[3], const int32_t b[3])
{
    return shake_dot(a, b) > 0;
}

/* 基线单步修正量：先除以 DIVISOR，再限幅到 +/-MAX_STEP。 */
static int32_t shake_baseline_step(int32_t delta)
{
    const int32_t max_step = (int32_t)SHAKE_BASELINE_MAX_STEP_LSB;
    int32_t step = delta / (int32_t)SHAKE_BASELINE_DIVISOR;

    if (step > max_step) {
        step = max_step;
    } else if (step < -max_step) {
        step = -max_step;
    }
    return step;
}

/* 以当前样本重建基线，并丢弃所有未完成的摆动序列（不影响冷却状态）。 */
static void shake_restart_baseline(shake_t *state, const int32_t sample[3], uint32_t now_ms)
{
    unsigned i;

    for (i = 0u; i < 3u; ++i) {
        state->baseline[i] = sample[i];
        state->last_vec[i] = 0;
        state->first_vec[i] = 0;
    }
    state->last_ms = now_ms;
    state->sequence_ms = 0u;
    state->swing_count = 0u;
    state->armed = true;
}

/* 以当前残余矢量开启一个新的摆动候选序列（计数为 1）。 */
static void shake_start_sequence(shake_t *state, const int32_t vec[3], uint32_t now_ms)
{
    unsigned i;

    for (i = 0u; i < 3u; ++i) {
        state->first_vec[i] = vec[i];
        state->last_vec[i] = vec[i];
    }
    state->sequence_ms = now_ms;
    state->swing_count = 1u;
    state->armed = false;
}

bool shake_feed(shake_t *state, uint32_t now_ms, int16_t x, int16_t y, int16_t z)
{
    int32_t sample[3];
    int32_t residual[3];
    uint64_t mag2;
    uint64_t on_sq;
    uint64_t release_sq;
    uint32_t dt;
    unsigned i;

    if (state == NULL) {
        return false;
    }

    sample[0] = (int32_t)x;
    sample[1] = (int32_t)y;
    sample[2] = (int32_t)z;

    on_sq = (uint64_t)SHAKE_ON_THRESHOLD_LSB * (uint64_t)SHAKE_ON_THRESHOLD_LSB;
    release_sq = (uint64_t)SHAKE_RELEASE_THRESHOLD_LSB *
                 (uint64_t)SHAKE_RELEASE_THRESHOLD_LSB;

    /* 首次调用只建立基线，不产生检测结果。 */
    if (!state->initialized) {
        state->cooling = false;
        state->cooldown_ms = 0u;
        shake_restart_baseline(state, sample, now_ms);
        state->initialized = true;
        return false;
    }

    dt = now_ms - state->last_ms;

    /* 长断采：旧基线和半截摆动序列都已不可信；保留冷却计时，
     * 这样断采前后仍不会绕过冷却。 */
    if (dt > (uint32_t)SHAKE_MAX_SAMPLE_GAP_MS) {
        shake_restart_baseline(state, sample, now_ms);
        if (state->cooling &&
            (uint32_t)(now_ms - state->cooldown_ms) >= (uint32_t)SHAKE_COOLDOWN_MS) {
            state->cooling = false;
        }
        return false;
    }

    state->last_ms = now_ms;

    /* 先取相对旧基线的残余，再让基线缓慢逼近当前样本。
     * 样本与基线都在 int16 范围内，残余绝对值不超过 65535，int32 足够。 */
    for (i = 0u; i < 3u; ++i) {
        residual[i] = sample[i] - state->baseline[i];
    }
    mag2 = shake_norm2(residual);

    for (i = 0u; i < 3u; ++i) {
        const int32_t delta = sample[i] - state->baseline[i];
        state->baseline[i] += shake_baseline_step(delta);
    }

    /* 冷却期间只继续更新基线和“已回到基线附近”标记，不计摆动。 */
    if (state->cooling) {
        if ((uint32_t)(now_ms - state->cooldown_ms) < (uint32_t)SHAKE_COOLDOWN_MS) {
            if (mag2 <= release_sq) {
                state->armed = true;
            }
            return false;
        }
        state->cooling = false;
        state->swing_count = 0u;
    }

    /* 一轮候选摆动的总时长超限：丢弃该轮，当前样本仍可作为新序列的起点。 */
    if (state->swing_count != 0u &&
        (uint32_t)(now_ms - state->sequence_ms) > (uint32_t)SHAKE_SEQUENCE_WINDOW_MS) {
        state->swing_count = 0u;
    }

    /* 低于释放阈值：回到基线附近，允许之后用非反向的大摆动重新开始序列。 */
    if (mag2 <= release_sq) {
        state->armed = true;
        return false;
    }

    /* 幅度不足进入阈值，不构成“明显摆动”。 */
    if (mag2 < on_sq) {
        return false;
    }

    /* 当前没有候选序列：把这个明显摆动记为第 1 次。 */
    if (state->swing_count == 0u) {
        shake_start_sequence(state, residual, now_ms);
        return false;
    }

    /* 幅度已足够，但方向没有近似反转。只有信号先回到基线附近时，才把它
     * 当作一个新的起始摆动；否则它只是同一次大摆动中的后续采样，忽略。 */
    if (!shake_is_reversed(state->last_vec, residual)) {
        if (state->armed) {
            shake_start_sequence(state, residual, now_ms);
        }
        return false;
    }

    /* 第 3 次摆动必须与第 1 次大致同向，排除沿一个方向持续旋转的“慢转”。
     * 若方向反转但不满足同向，则从当前摆动重新开始候选序列。 */
    if (state->swing_count == 2u && !shake_is_aligned(state->first_vec, residual)) {
        shake_start_sequence(state, residual, now_ms);
        return false;
    }

    for (i = 0u; i < 3u; ++i) {
        state->last_vec[i] = residual[i];
    }
    state->swing_count = (uint16_t)(state->swing_count + 1u);
    state->armed = false;

    if (state->swing_count >= (uint16_t)SHAKE_MIN_SWINGS) {
        state->swing_count = 0u;
        state->armed = false;
        state->cooling = true;
        state->cooldown_ms = now_ms;
        return true;
    }

    return false;
}
