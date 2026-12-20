/**
 * @file shake_test.c
 * @brief shake_feed() 的主机侧 C11 单元测试（不依赖 ESP-IDF、无堆分配）。
 *
 * 覆盖：
 *  - 正例：2 次不触发、第 3 次触发、三维矢量反向、40 ms 稀疏采样下
 *    跳过释放阈值的快速大幅摆动、接近窗口边界的快速摆动。
 *  - 反例：静止、随机噪声、幅度不足、同向/正交摆动、单次 180 度转向、
 *    连续慢速旋转、孤立尖峰、两次摆动、慢速摆动超出时间窗口、长断采。
 *  - 边界：冷却 2 s 内阻止触发并在到期后恢复、时间戳回绕、长断采边界、
 *    int16 极值以及 64 位中间量不溢出。
 */
#include "shake.h"

#include <stdint.h>
#include <stdio.h>

#define TEST_PERIOD_MS   40u
#define TEST_BASE_X      ((int16_t)600)
#define TEST_BASE_Y      ((int16_t)-400)
#define TEST_BASE_Z      ((int16_t)250)

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        ++g_checks;                                                           \
        if (!(cond)) {                                                        \
            ++g_failures;                                                     \
            fprintf(stderr, "FAIL %s:%u: %s\n", __FILE__, (unsigned)__LINE__, \
                    #cond);                                                   \
        }                                                                     \
    } while (0)

static uint32_t lcg_next(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

/* 送入一个样本，并把测试时钟推进一个标称采样周期 40 ms。 */
static bool feed(shake_t *state, uint32_t *now_ms,
                 int16_t x, int16_t y, int16_t z)
{
    const bool result = shake_feed(state, *now_ms, x, y, z);
    *now_ms += TEST_PERIOD_MS;
    return result;
}

/*
 * 播放 lobes 次干净的方波式摆动：每次先送 base + 正/负 amplitude，
 * 再送一个 base 样本，最后可插入 idle_samples 个 base 静止样本。
 * 状态必须已经用首个 base 样本初始化过。返回整段过程中 true 的次数。
 */
static unsigned play_lobes(shake_t *state, uint32_t *now_ms,
                           int16_t bx, int16_t by, int16_t bz,
                           int16_t ax, int16_t ay, int16_t az,
                           unsigned lobes, unsigned idle_samples)
{
    unsigned triggers = 0u;
    unsigned i;

    for (i = 0u; i < lobes; ++i) {
        const int32_t sign = ((i & 1u) == 0u) ? 1 : -1;
        const int16_t x = (int16_t)((int32_t)bx + sign * (int32_t)ax);
        const int16_t y = (int16_t)((int32_t)by + sign * (int32_t)ay);
        const int16_t z = (int16_t)((int32_t)bz + sign * (int32_t)az);
        unsigned k;

        if (feed(state, now_ms, x, y, z)) {
            ++triggers;
        }
        if (feed(state, now_ms, bx, by, bz)) {
            ++triggers;
        }
        for (k = 0u; k < idle_samples; ++k) {
            if (feed(state, now_ms, bx, by, bz)) {
                ++triggers;
            }
        }
    }
    return triggers;
}

static void test_null_and_static(void)
{
    shake_t state = {0};
    uint32_t now_ms = 0u;
    unsigned triggers = 0u;
    unsigned i;

    CHECK(shake_feed(NULL, 0u, 1, 2, 3) == false);
    CHECK(shake_feed(NULL, UINT32_MAX, INT16_MIN, INT16_MAX, 0) == false);

    /* 首次调用只建基线；随后长期静止不得触发。 */
    CHECK(feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    for (i = 0u; i < 500u; ++i) {
        if (feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z)) {
            ++triggers;
        }
    }
    CHECK(triggers == 0u);
}

static void test_noise_does_not_trigger(void)
{
    shake_t state = {0};
    uint32_t now_ms = 0u;
    uint32_t seed = 0x12345678u;
    const int32_t noise = (int32_t)(SHAKE_ON_THRESHOLD_LSB / 2);
    const uint32_t span = (uint32_t)(2 * noise + 1);
    unsigned triggers = 0u;
    unsigned i;

    CHECK(feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    for (i = 0u; i < 3000u; ++i) {
        const int32_t nx =
            (int32_t)((lcg_next(&seed) >> 8) % span) - noise;
        const int32_t ny =
            (int32_t)((lcg_next(&seed) >> 8) % span) - noise;
        const int32_t nz =
            (int32_t)((lcg_next(&seed) >> 8) % span) - noise;
        const int16_t x = (int16_t)((int32_t)TEST_BASE_X + nx);
        const int16_t y = (int16_t)((int32_t)TEST_BASE_Y + ny);
        const int16_t z = (int16_t)((int32_t)TEST_BASE_Z + nz);

        if (feed(&state, &now_ms, x, y, z)) {
            ++triggers;
        }
    }
    CHECK(triggers == 0u);
}

static void test_two_swings_do_not_trigger_but_third_does(void)
{
    const int16_t amp = (int16_t)(2 * SHAKE_ON_THRESHOLD_LSB);
    const int16_t xplus = (int16_t)(TEST_BASE_X + amp);
    shake_t state = {0};
    uint32_t now_ms = 0u;
    unsigned triggers;

    CHECK(feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);

    triggers = play_lobes(&state, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          amp, 0, 0, 2u, 0u);
    CHECK(triggers == 0u);

    /* 紧接着的第 3 次反向摆动应当立即触发。 */
    CHECK(feed(&state, &now_ms, xplus, TEST_BASE_Y, TEST_BASE_Z) == true);
}

static void test_vector_direction_rules(void)
{
    const int16_t amp = (int16_t)(2 * SHAKE_ON_THRESHOLD_LSB);
    const int16_t vx = amp;
    const int16_t vy = (int16_t)(((int32_t)amp * 2) / 3);
    const int16_t vz = (int16_t)(-(((int32_t)amp * 5) / 6));
    static const int16_t dirs[3][3] = {
        {1, 0, 0},
        {0, 1, 0},
        {0, 0, 1}
    };
    shake_t state = {0};
    uint32_t now_ms = 0u;
    unsigned triggers = 0u;
    unsigned event;

    /* 沿任意三维矢量 v、-v、v 摆动，属于真正的方向反转。 */
    CHECK(feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    triggers = play_lobes(&state, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          vx, vy, vz, 3u, 0u);
    CHECK(triggers == 1u);

    /* 幅度很大但依次朝 +X、+Y、+Z 转 90 度，不是反向摆动。 */
    state = (shake_t){0};
    now_ms = 0u;
    triggers = 0u;
    CHECK(feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    for (event = 0u; event < 12u; ++event) {
        const unsigned axis = event % 3u;
        const int16_t dx = (int16_t)((int32_t)amp * dirs[axis][0]);
        const int16_t dy = (int16_t)((int32_t)amp * dirs[axis][1]);
        const int16_t dz = (int16_t)((int32_t)amp * dirs[axis][2]);
        const int16_t x = (int16_t)((int32_t)TEST_BASE_X + dx);
        const int16_t y = (int16_t)((int32_t)TEST_BASE_Y + dy);
        const int16_t z = (int16_t)((int32_t)TEST_BASE_Z + dz);

        if (feed(&state, &now_ms, x, y, z)) {
            ++triggers;
        }
        if (feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z)) {
            ++triggers;
        }
    }
    CHECK(triggers == 0u);
}

static void test_below_amplitude_does_not_trigger(void)
{
    const int16_t under = (int16_t)((SHAKE_ON_THRESHOLD_LSB * 3) / 4);
    shake_t state = {0};
    uint32_t now_ms = 0u;
    unsigned triggers;

    CHECK(SHAKE_ON_THRESHOLD_LSB > SHAKE_RELEASE_THRESHOLD_LSB);
    CHECK(SHAKE_MIN_SWINGS >= 3u);

    CHECK(feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    triggers = play_lobes(&state, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          under, 0, 0, 8u, 0u);
    CHECK(triggers == 0u);
}

static void test_single_turn_does_not_trigger(void)
{
    shake_t state = {0};
    uint32_t now_ms = 0u;
    unsigned triggers = 0u;
    unsigned i;

    /* 先在 +X 方向保持，再用 400 ms 平滑转到 -X 方向并保持。 */
    for (i = 0u; i < 20u; ++i) {
        if (feed(&state, &now_ms, 2000, 0, 0)) {
            ++triggers;
        }
    }
    for (i = 1u; i <= 10u; ++i) {
        const int16_t x = (int16_t)(2000 - 400 * (int32_t)i);
        if (feed(&state, &now_ms, x, 0, 0)) {
            ++triggers;
        }
    }
    for (i = 0u; i < 100u; ++i) {
        if (feed(&state, &now_ms, -2000, 0, 0)) {
            ++triggers;
        }
    }
    CHECK(triggers == 0u);
}

static void test_slow_rotation_does_not_trigger(void)
{
    /* 16 个方向的 Q15 单位圆表；相邻方向线性插值，每 40 ms 转 2.8125 度，
     * 即约 70 度/秒，连续旋转 3 圈。 */
    static const int16_t circle_q15[16][2] = {
        {32767, 0},       {30274, 12539},   {23170, 23170},   {12539, 30274},
        {0, 32767},       {-12539, 30274},  {-23170, 23170},  {-30274, 12539},
        {-32767, 0},      {-30274, -12539}, {-23170, -23170}, {-12539, -30274},
        {0, -32767},      {12539, -30274},  {23170, -23170},  {30274, -12539}
    };
    const uint32_t substeps = 8u;
    const uint32_t steps = 16u * substeps * 3u;
    shake_t state = {0};
    uint32_t now_ms = 0u;
    unsigned triggers = 0u;
    uint32_t step;

    for (step = 0u; step < steps; ++step) {
        const uint32_t index = (step / substeps) % 16u;
        const uint32_t next = (index + 1u) % 16u;
        const int32_t sub = (int32_t)(step % substeps);
        const int32_t qx = (int32_t)circle_q15[index][0] +
            (((int32_t)circle_q15[next][0] - (int32_t)circle_q15[index][0]) * sub) /
                (int32_t)substeps;
        const int32_t qy = (int32_t)circle_q15[index][1] +
            (((int32_t)circle_q15[next][1] - (int32_t)circle_q15[index][1]) * sub) /
                (int32_t)substeps;
        const int16_t x = (int16_t)((qx * 2200) / 32767);
        const int16_t y = (int16_t)((qy * 2200) / 32767);

        if (shake_feed(&state, now_ms, x, y, (int16_t)300)) {
            ++triggers;
        }
        now_ms += TEST_PERIOD_MS;
    }
    CHECK(triggers == 0u);
}

static void test_isolated_spikes_do_not_trigger(void)
{
    shake_t state = {0};
    uint32_t now_ms = 0u;
    unsigned triggers = 0u;
    unsigned i;

    CHECK(feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    for (i = 0u; i < 40u; ++i) {
        if (feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z)) {
            ++triggers;
        }
    }
    CHECK(feed(&state, &now_ms, INT16_MAX, INT16_MAX, INT16_MIN) == false);
    for (i = 0u; i < 200u; ++i) {
        if (feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z)) {
            ++triggers;
        }
    }
    CHECK(triggers == 0u);

    /* 反方向的单个极值尖峰同样不得触发。 */
    state = (shake_t){0};
    now_ms = 0u;
    triggers = 0u;
    CHECK(feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    for (i = 0u; i < 40u; ++i) {
        if (feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z)) {
            ++triggers;
        }
    }
    CHECK(feed(&state, &now_ms, INT16_MIN, INT16_MIN, INT16_MAX) == false);
    for (i = 0u; i < 200u; ++i) {
        if (feed(&state, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z)) {
            ++triggers;
        }
    }
    CHECK(triggers == 0u);
}

static void test_sequence_window(void)
{
    const int16_t amp = (int16_t)(2 * SHAKE_ON_THRESHOLD_LSB);
    shake_t fast = {0};
    shake_t slow = {0};
    uint32_t now_ms = 0u;
    unsigned triggers;

    /* 每 6 个样本摆动一次：首次到第三次约 480 ms，在 1000 ms 窗口内。 */
    CHECK(feed(&fast, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    triggers = play_lobes(&fast, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          amp, 0, 0, 3u, 4u);
    CHECK(triggers == 1u);

    /* 每 14 个样本摆动一次：首次到第三次约 1120 ms，超出窗口，不得触发。 */
    now_ms = 0u;
    CHECK(feed(&slow, &now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    triggers = play_lobes(&slow, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          amp, 0, 0, 5u, 12u);
    CHECK(triggers == 0u);
}

static void test_long_sample_gap_resets(void)
{
    const int16_t amp = (int16_t)(2 * SHAKE_ON_THRESHOLD_LSB);
    const int16_t xplus = (int16_t)(TEST_BASE_X + amp);
    const int16_t xminus = (int16_t)(TEST_BASE_X - amp);
    shake_t state = {0};
    shake_t edge = {0};
    uint32_t after_gap;
    uint32_t now_ms;

    /* 先完成两次反向摆动，再用超过阈值的间隔断采；序列必须作废。 */
    CHECK(shake_feed(&state, 1000u, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&state, 1040u, xplus, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&state, 1080u, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&state, 1120u, xminus, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&state, 1160u, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);

    after_gap = 1160u + (uint32_t)SHAKE_MAX_SAMPLE_GAP_MS + 1u;
    CHECK(shake_feed(&state, after_gap, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);

    now_ms = after_gap + TEST_PERIOD_MS;
    CHECK(shake_feed(&state, now_ms, xplus, TEST_BASE_Y, TEST_BASE_Z) == false);
    now_ms += TEST_PERIOD_MS;
    CHECK(shake_feed(&state, now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    now_ms += TEST_PERIOD_MS;
    CHECK(shake_feed(&state, now_ms, xminus, TEST_BASE_Y, TEST_BASE_Z) == false);
    now_ms += TEST_PERIOD_MS;
    CHECK(shake_feed(&state, now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    now_ms += TEST_PERIOD_MS;
    CHECK(shake_feed(&state, now_ms, xplus, TEST_BASE_Y, TEST_BASE_Z) == true);

    /* 恰好等于间隔阈值不算长断采：第三次反向摆动仍可完成并触发。 */
    CHECK(shake_feed(&edge, 5000u, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&edge, 5040u, xplus, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&edge, 5080u, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&edge, 5120u, xminus, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&edge, 5160u, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&edge, 5160u + (uint32_t)SHAKE_MAX_SAMPLE_GAP_MS,
                     xplus, TEST_BASE_Y, TEST_BASE_Z) == true);
}

static void test_cooldown_blocks_then_expires(void)
{
    const int16_t amp = (int16_t)(2 * SHAKE_ON_THRESHOLD_LSB);
    const int16_t xplus = (int16_t)(TEST_BASE_X + amp);
    const int16_t xminus = (int16_t)(TEST_BASE_X - amp);
    const uint32_t trigger_ms = 10200u;
    shake_t state = {0};
    uint32_t now_ms;
    unsigned triggers;

    CHECK(shake_feed(&state, 10000u, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&state, 10040u, xplus, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&state, 10080u, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&state, 10120u, xminus, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&state, 10160u, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    CHECK(shake_feed(&state, 10200u, xplus, TEST_BASE_Y, TEST_BASE_Z) == true);

    /* 冷却期内完整播放 3 次反向摆动，必须全部被压制。 */
    now_ms = 10240u;
    CHECK(shake_feed(&state, now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    now_ms += TEST_PERIOD_MS;
    triggers = play_lobes(&state, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          amp, 0, 0, 3u, 0u);
    CHECK(triggers == 0u);
    CHECK((uint32_t)(now_ms - trigger_ms) < (uint32_t)SHAKE_COOLDOWN_MS);

    /* 用静止样本走到冷却结束；期间不得触发。 */
    while ((uint32_t)(now_ms - trigger_ms) < (uint32_t)SHAKE_COOLDOWN_MS) {
        CHECK(shake_feed(&state, now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
        now_ms += TEST_PERIOD_MS;
    }
    CHECK((uint32_t)(now_ms - trigger_ms) >= (uint32_t)SHAKE_COOLDOWN_MS);

    /* 冷却到期后的下一次完整摆动重新触发。 */
    triggers = play_lobes(&state, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          amp, 0, 0, 3u, 0u);
    CHECK(triggers == 1u);
}

static void test_timestamp_wrap_sequence(void)
{
    const int16_t amp = (int16_t)(2 * SHAKE_ON_THRESHOLD_LSB);
    const uint32_t start = UINT32_MAX - 100u;
    shake_t state = {0};
    uint32_t now_ms = start + TEST_PERIOD_MS;
    unsigned triggers;

    CHECK(shake_feed(&state, start, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    triggers = play_lobes(&state, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          amp, 0, 0, 3u, 0u);
    CHECK(triggers == 1u);
    /* 三次摆动跨越了 UINT32_MAX -> 0，时间窗口与样本间隔仍须正确。 */
    CHECK(now_ms < start);
}

static void test_cooldown_across_timestamp_wrap(void)
{
    const int16_t amp = (int16_t)(2 * SHAKE_ON_THRESHOLD_LSB);
    const uint32_t trigger_ms = UINT32_MAX - 500u;
    const uint32_t start = trigger_ms - 200u;
    shake_t state = {0};
    uint32_t now_ms = start + TEST_PERIOD_MS;
    unsigned triggers;

    CHECK(shake_feed(&state, start, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
    triggers = play_lobes(&state, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          amp, 0, 0, 3u, 0u);
    CHECK(triggers == 1u);

    /* 把测试时钟推进到冷却期中段（尚未回绕）。 */
    while ((uint32_t)(now_ms - trigger_ms) < 480u) {
        CHECK(shake_feed(&state, now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
        now_ms += TEST_PERIOD_MS;
    }

    /* 这一次完整摇动正好跨过时间戳回绕点，仍在冷却期内，不得触发。 */
    triggers = play_lobes(&state, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          amp, 0, 0, 3u, 0u);
    CHECK(triggers == 0u);
    CHECK((uint32_t)(now_ms - trigger_ms) < (uint32_t)SHAKE_COOLDOWN_MS);
    CHECK(now_ms < trigger_ms);

    /* 继续静止直到冷却结束，再用一次完整摇动确认恢复触发。 */
    while ((uint32_t)(now_ms - trigger_ms) < (uint32_t)SHAKE_COOLDOWN_MS) {
        CHECK(shake_feed(&state, now_ms, TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z) == false);
        now_ms += TEST_PERIOD_MS;
    }
    triggers = play_lobes(&state, &now_ms,
                          TEST_BASE_X, TEST_BASE_Y, TEST_BASE_Z,
                          amp, 0, 0, 3u, 0u);
    CHECK(triggers == 1u);
}

static void test_extreme_readings(void)
{
    shake_t state = {0};
    shake_t alt = {0};
    uint32_t now_ms = 0u;
    unsigned triggers = 0u;
    unsigned i;

    /* 恒定 int16 最大值不触发。 */
    CHECK(feed(&state, &now_ms, INT16_MAX, INT16_MAX, INT16_MAX) == false);
    for (i = 0u; i < 200u; ++i) {
        if (feed(&state, &now_ms, INT16_MAX, INT16_MAX, INT16_MAX)) {
            ++triggers;
        }
    }
    CHECK(triggers == 0u);

    /* 恒定 int16 最小值不触发。 */
    state = (shake_t){0};
    now_ms = 0u;
    triggers = 0u;
    for (i = 0u; i < 200u; ++i) {
        if (feed(&state, &now_ms, INT16_MIN, INT16_MIN, INT16_MIN)) {
            ++triggers;
        }
    }
    CHECK(triggers == 0u);

    /* 在全量程正负极值之间往返：整数平方/点积/开方不得溢出，且应能触发。 */
    alt = (shake_t){0};
    now_ms = 0u;
    triggers = 0u;
    CHECK(feed(&alt, &now_ms, 0, 0, 0) == false);
    CHECK(feed(&alt, &now_ms, INT16_MAX, INT16_MAX, INT16_MAX) == false);
    CHECK(feed(&alt, &now_ms, 0, 0, 0) == false);
    CHECK(feed(&alt, &now_ms, INT16_MIN, INT16_MIN, INT16_MIN) == false);
    CHECK(feed(&alt, &now_ms, 0, 0, 0) == false);
    CHECK(feed(&alt, &now_ms, INT16_MAX, INT16_MAX, INT16_MAX) == true);

    /* 触发后继续交替送入极值，冷却期内不得再次返回 true。 */
    for (i = 0u; i < 20u; ++i) {
        const int16_t v = ((i & 1u) != 0u) ? INT16_MAX : INT16_MIN;
        if (feed(&alt, &now_ms, v, v, v)) {
            ++triggers;
        }
    }
    CHECK(triggers == 0u);
}

static void test_sparse_sampled_waveform_without_release(void)
{
    /*
     * 2 Hz、幅度 10000 LSB 的正弦波按 25 Hz 采样，相位取 21.6 度。
     * 零交叉附近的采样值最小约 1253 LSB，始终高于默认释放阈值 562 LSB，
     * 因此相邻摆动之间采不到“低于释放阈值”的样本。这模拟 40 ms 采样下
     * 的大幅度快速摆动，检测不能依赖两次摆动之间出现释放样本。
     */
    static const int16_t wave[18] = {
        3681, 7705, 9823, 9511, 6845, 2487,
        -2487, -6845, -9511, -9823, -7705, -3681,
        1253, 5878, 9048, 9980, 8443, 4818
    };
    shake_t state = {0};
    uint32_t now_ms = 0u;
    unsigned triggers = 0u;
    unsigned i;

    CHECK(feed(&state, &now_ms, 0, 0, 0) == false);
    for (i = 0u; i < 18u; ++i) {
        if (feed(&state, &now_ms, wave[i], 0, 0)) {
            ++triggers;
        }
    }
    CHECK(triggers == 1u);
}

static void run_test(const char *name, void (*test_fn)(void))
{
    printf("[ RUN  ] %s\n", name);
    test_fn();
}

int main(void)
{
    run_test("null_and_static", test_null_and_static);
    run_test("noise_does_not_trigger", test_noise_does_not_trigger);
    run_test("two_swings_vs_third", test_two_swings_do_not_trigger_but_third_does);
    run_test("vector_direction_rules", test_vector_direction_rules);
    run_test("below_amplitude", test_below_amplitude_does_not_trigger);
    run_test("single_turn", test_single_turn_does_not_trigger);
    run_test("slow_rotation", test_slow_rotation_does_not_trigger);
    run_test("isolated_spikes", test_isolated_spikes_do_not_trigger);
    run_test("sequence_window", test_sequence_window);
    run_test("long_sample_gap", test_long_sample_gap_resets);
    run_test("cooldown", test_cooldown_blocks_then_expires);
    run_test("timestamp_wrap_sequence", test_timestamp_wrap_sequence);
    run_test("timestamp_wrap_cooldown", test_cooldown_across_timestamp_wrap);
    run_test("extreme_readings", test_extreme_readings);
    run_test("sparse_waveform_without_release", test_sparse_sampled_waveform_without_release);

    printf("----------------------------------------\n");
    if (g_failures == 0u) {
        printf("ALL TESTS PASSED (%u checks)\n", g_checks);
        return 0;
    }
    printf("TESTS FAILED: %u failure(s) out of %u checks\n", g_failures, g_checks);
    return 1;
}
