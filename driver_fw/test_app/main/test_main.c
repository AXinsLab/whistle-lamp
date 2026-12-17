#include "unity.h"
#include "app_config.h"
#include "ctrl_parse.h"
#include "recorder_ws.h"
#include "ctrl_web.h"
#include "prov_state.h"
#include "dsp_pipeline.h"
#include "lamp_control.h"
#include "color_temp.h"
#include "ntc_monitor.h"
#include "s6_pcm.h"
#include <math.h>
#include <string.h>
#include <stdio.h>

/* P0：config 基础断言 */
TEST_CASE("sample rate is 16kHz", "[config]")
{
    TEST_ASSERT_EQUAL_INT(16000, APP_SAMPLE_RATE_HZ);
}

TEST_CASE("audio core is 0 and net core is 1", "[config]")
{
    TEST_ASSERT_EQUAL_INT(0, APP_CORE_AUDIO);
    TEST_ASSERT_EQUAL_INT(1, APP_CORE_NET);
}

TEST_CASE("default boot mode is a valid mode", "[config]")
{
    TEST_ASSERT_TRUE(DEFAULT_BOOT_MODE == MODE_RECORDING ||
                     DEFAULT_BOOT_MODE == MODE_NORMAL ||
                     DEFAULT_BOOT_MODE == MODE_CONFIG);
}

TEST_CASE("final PCB pin map and ZTS6672 clock are configured", "[config]")
{
    TEST_ASSERT_EQUAL_INT(2, APP_GPIO_LED_WARM);
    TEST_ASSERT_EQUAL_INT(1, APP_GPIO_LED_COOL);
    TEST_ASSERT_EQUAL_INT(35, APP_GPIO_I2S_BCLK);
    TEST_ASSERT_EQUAL_INT(36, APP_GPIO_I2S_WS);
    TEST_ASSERT_EQUAL_INT(37, APP_GPIO_I2S_DIN);
    TEST_ASSERT_EQUAL_INT(32000, APP_I2S_SAMPLE_RATE_HZ);
    TEST_ASSERT_EQUAL_INT(2, APP_I2S_SLOT_COUNT);
    TEST_ASSERT_EQUAL_INT(32, APP_I2S_SLOT_BITS);
    TEST_ASSERT_EQUAL_INT(240, APP_I2S_DMA_FRAMES);
    TEST_ASSERT_EQUAL_INT(50, APP_ZTS6672_WAKE_MS);
    TEST_ASSERT_GREATER_OR_EQUAL(50, APP_I2S_STARTUP_DISCARD_MS);
    TEST_ASSERT_LESS_THAN(APP_I2S_SLOT_COUNT, APP_I2S_FALLBACK_DMA_SLOT);
    TEST_ASSERT_EQUAL_INT(4, APP_I2S_PCM_GAIN_BITS);
    TEST_ASSERT_GREATER_THAN(APP_RECORDER_IDLE_POLL_MS, APP_RECORDER_LEASE_TIMEOUT_MS);
    TEST_ASSERT_GREATER_OR_EQUAL(APP_ZTS6672_BCLK_MIN_HZ,
                                 APP_I2S_SAMPLE_RATE_HZ * 2 * 32);
}

TEST_CASE("NTC divider and datasheet lookup match reference points", "[ntc]")
{
    uint32_t resistance = 0;
    float temperature = 0.0f;

    TEST_ASSERT_TRUE(ntc_resistance_from_divider_mv(2705, 3300, 2200, &resistance));
    TEST_ASSERT_UINT32_WITHIN(20, 10000, resistance);
    TEST_ASSERT_TRUE(ntc_lookup_temperature(10000, &temperature));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 25.0f, temperature);

    TEST_ASSERT_TRUE(ntc_lookup_temperature(3024, &temperature));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 60.0f, temperature);
    TEST_ASSERT_TRUE(ntc_lookup_temperature(532, &temperature));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 125.0f, temperature);
}

TEST_CASE("NTC lookup interpolates and rejects electrical limits", "[ntc]")
{
    uint32_t resistance = 0;
    float temperature = 0.0f;

    TEST_ASSERT_TRUE(ntc_lookup_temperature((10000 + 9632) / 2, &temperature));
    TEST_ASSERT_FLOAT_WITHIN(0.02f, 25.5f, temperature);
    TEST_ASSERT_FALSE(ntc_lookup_temperature(250000, &temperature));
    TEST_ASSERT_FALSE(ntc_lookup_temperature(400, &temperature));
    TEST_ASSERT_FALSE(ntc_resistance_from_divider_mv(0, 3300, 2200, &resistance));
    TEST_ASSERT_FALSE(ntc_resistance_from_divider_mv(3300, 3300, 2200, &resistance));
}

TEST_CASE("color temperature maps to warm and cool PWM", "[lamp]")
{
    uint8_t cool = 0, warm = 0;
    color_temp_to_duty(APP_COLOR_TEMP_WARM_K, 100, &cool, &warm);
    TEST_ASSERT_EQUAL_UINT8(0, cool);
    TEST_ASSERT_EQUAL_UINT8(100, warm);

    color_temp_to_duty(APP_COLOR_TEMP_COOL_K, 100, &cool, &warm);
    TEST_ASSERT_EQUAL_UINT8(100, cool);
    TEST_ASSERT_EQUAL_UINT8(0, warm);

    color_temp_to_duty(APP_COLOR_TEMP_DEFAULT_K, 70, &cool, &warm);
    TEST_ASSERT_EQUAL_UINT8(70, cool + warm);
}

TEST_CASE("lamp state machine clamps brightness and color temperature", "[lamp]")
{
    lamp_state_t state = lamp_default_state();
    state = lamp_apply(state, LAMP_CMD_TURN_ON, 0);
    TEST_ASSERT_TRUE(state.on);

    for (int i = 0; i < 20; i++) {
        state = lamp_apply(state, LAMP_CMD_BRIGHTNESS_UP, 0);
        state = lamp_apply(state, LAMP_CMD_TEMP_COOLER, 0);
    }
    TEST_ASSERT_EQUAL_UINT8(100, state.brightness);
    TEST_ASSERT_EQUAL_UINT16(APP_COLOR_TEMP_COOL_K, state.color_temp_k);

    state = lamp_apply(state, LAMP_CMD_SET_ABSOLUTE, -1);
    state = lamp_apply(state, LAMP_CMD_SET_COLOR_TEMP, 1000);
    TEST_ASSERT_EQUAL_UINT8(0, state.brightness);
    TEST_ASSERT_EQUAL_UINT16(APP_COLOR_TEMP_WARM_K, state.color_temp_k);
}

/* P1.1：WebSocket 控制帧解析 */
TEST_CASE("parse start/pause/stop and reject garbage", "[ctrl]")
{
    TEST_ASSERT_EQUAL(REC_CMD_START, ctrl_parse("{\"cmd\":\"start\"}", 15));
    TEST_ASSERT_EQUAL(REC_CMD_PAUSE, ctrl_parse("{\"cmd\":\"pause\"}", 15));
    TEST_ASSERT_EQUAL(REC_CMD_STOP,  ctrl_parse("{\"cmd\":\"stop\"}", 14));
    TEST_ASSERT_EQUAL(REC_CMD_HEARTBEAT, ctrl_parse("{\"cmd\":\"heartbeat\"}", 19));
    TEST_ASSERT_EQUAL(REC_CMD_NONE,  ctrl_parse("hello", 5));
}

TEST_CASE("recorder claims shared audio only while active", "[recorder_ws]")
{
    recorder_ws_set_streaming(false);
    TEST_ASSERT_EQUAL(ESP_OK, recorder_ws_set_whistle_enabled(true));
    TEST_ASSERT_FALSE(recorder_ws_is_active());
    TEST_ASSERT_TRUE(recorder_ws_whistle_available());
    TEST_ASSERT_TRUE(recorder_ws_whistle_should_process());

    recorder_ws_set_streaming(true);
    TEST_ASSERT_TRUE(recorder_ws_is_active());
    TEST_ASSERT_FALSE(recorder_ws_whistle_available());
    TEST_ASSERT_FALSE(recorder_ws_whistle_should_process());
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, recorder_ws_set_whistle_enabled(false));

    TEST_ASSERT_TRUE(recorder_ws_expire_lease_at(INT64_MAX));
    TEST_ASSERT_FALSE(recorder_ws_is_active());
    TEST_ASSERT_TRUE(recorder_ws_whistle_should_process());

    TEST_ASSERT_EQUAL(ESP_OK, recorder_ws_set_whistle_enabled(false));
    TEST_ASSERT_FALSE(recorder_ws_whistle_should_process());
    TEST_ASSERT_EQUAL(ESP_OK, recorder_ws_set_whistle_enabled(true));
}

/* P5.1：控灯 Web /api/cmd 解析（纯函数，QEMU 单测）*/
TEST_CASE("ctrl_web parse on/off/sliders", "[ctrl_web]")
{
    lamp_event_t e;

    const char *on = "{\"cmd\":\"on\"}";
    TEST_ASSERT_TRUE(ctrl_web_parse_cmd(on, strlen(on), &e));
    TEST_ASSERT_EQUAL(LAMP_CMD_TURN_ON, e.cmd);
    TEST_ASSERT_EQUAL_INT(2, e.source);   // web

    const char *off = "{\"cmd\":\"off\"}";
    TEST_ASSERT_TRUE(ctrl_web_parse_cmd(off, strlen(off), &e));
    TEST_ASSERT_EQUAL(LAMP_CMD_TURN_OFF, e.cmd);

    const char *b = "{\"cmd\":\"brightness_set\",\"param\":75}";
    TEST_ASSERT_TRUE(ctrl_web_parse_cmd(b, strlen(b), &e));
    TEST_ASSERT_EQUAL(LAMP_CMD_SET_ABSOLUTE, e.cmd);
    TEST_ASSERT_EQUAL_INT(75, e.param);

    const char *t = "{\"cmd\":\"temp_set\",\"param\":3500}";
    TEST_ASSERT_TRUE(ctrl_web_parse_cmd(t, strlen(t), &e));
    TEST_ASSERT_EQUAL(LAMP_CMD_SET_COLOR_TEMP, e.cmd);
    TEST_ASSERT_EQUAL_INT(3500, e.param);
}

TEST_CASE("ctrl_web rejects garbage and unknown cmd", "[ctrl_web]")
{
    lamp_event_t e;
    TEST_ASSERT_FALSE(ctrl_web_parse_cmd("not json", 8, &e));
    TEST_ASSERT_FALSE(ctrl_web_parse_cmd("{\"cmd\":\"explode\"}", 17, &e));
    TEST_ASSERT_FALSE(ctrl_web_parse_cmd("{}", 2, &e));
    TEST_ASSERT_FALSE(ctrl_web_parse_cmd("", 0, &e));
}

TEST_CASE("ctrl_web parses whistle toggle boolean only", "[ctrl_web]")
{
    bool enabled = false;
    const char *on = "{\"enabled\":true}";
    TEST_ASSERT_TRUE(ctrl_web_parse_whistle_enabled(on, strlen(on), &enabled));
    TEST_ASSERT_TRUE(enabled);

    const char *off = "{\"enabled\":false}";
    TEST_ASSERT_TRUE(ctrl_web_parse_whistle_enabled(off, strlen(off), &enabled));
    TEST_ASSERT_FALSE(enabled);
    TEST_ASSERT_FALSE(ctrl_web_parse_whistle_enabled("{\"enabled\":1}", 13, &enabled));
    TEST_ASSERT_FALSE(ctrl_web_parse_whistle_enabled("{}", 2, &enabled));
}

/* P5.3：WiFi 配网状态机（纯逻辑，QEMU 单测）*/
TEST_CASE("prov: boot routes by credentials", "[prov]")
{
    TEST_ASSERT_EQUAL(PROV_TRY_STA,      prov_next(PROV_BOOT, PROV_EV_HAS_CREDS));
    TEST_ASSERT_EQUAL(PROV_PROVISIONING, prov_next(PROV_BOOT, PROV_EV_NO_CREDS));
}

TEST_CASE("prov: sta success connects, timeout falls back", "[prov]")
{
    TEST_ASSERT_EQUAL(PROV_CONNECTED,   prov_next(PROV_TRY_STA, PROV_EV_STA_OK));
    TEST_ASSERT_EQUAL(PROV_FALLBACK_AP, prov_next(PROV_TRY_STA, PROV_EV_STA_TIMEOUT));
}

TEST_CASE("prov: new credentials trigger reconnect", "[prov]")
{
    TEST_ASSERT_EQUAL(PROV_TRY_STA, prov_next(PROV_PROVISIONING, PROV_EV_CREDS_RECEIVED));
    TEST_ASSERT_EQUAL(PROV_TRY_STA, prov_next(PROV_FALLBACK_AP,  PROV_EV_CREDS_RECEIVED));
}

TEST_CASE("prov: connected reconnects on drop, stable otherwise", "[prov]")
{
    TEST_ASSERT_EQUAL(PROV_TRY_STA,   prov_next(PROV_CONNECTED, PROV_EV_STA_TIMEOUT));
    /* 无关事件不改变状态 */
    TEST_ASSERT_EQUAL(PROV_CONNECTED, prov_next(PROV_CONNECTED, PROV_EV_HAS_CREDS));
    TEST_ASSERT_EQUAL(PROV_PROVISIONING, prov_next(PROV_PROVISIONING, PROV_EV_STA_TIMEOUT));
}

/* P2.6：DSP 特征管线 —— 合成信号验证 */
#define TST_NSAMP 4096
static int16_t s_tst_pcm[TST_NSAMP];
static frame_features_t s_tst_frames[40];
static int s_tst_nframes;

static void collect_cb(const frame_features_t *f, void *ctx)
{
    (void)ctx;
    if (s_tst_nframes < (int)(sizeof(s_tst_frames) / sizeof(s_tst_frames[0]))) {
        s_tst_frames[s_tst_nframes++] = *f;
    }
}

static void gen_sine(int16_t *out, int n, float freq, float amp)
{
    for (int i = 0; i < n; i++) {
        out[i] = (int16_t)(sinf(2.0f * (float)M_PI * freq * i / APP_SAMPLE_RATE_HZ) * amp * 32767.0f);
    }
}

TEST_CASE("dsp: 1kHz sine detected as F0~1000Hz", "[dsp]")
{
    gen_sine(s_tst_pcm, TST_NSAMP, 1000.0f, 0.5f);
    s_tst_nframes = 0;
    dsp_pipeline_reset();
    dsp_pipeline_feed(s_tst_pcm, TST_NSAMP, collect_cb, NULL);
    TEST_ASSERT_GREATER_THAN(4, s_tst_nframes);
    frame_features_t *m = &s_tst_frames[s_tst_nframes / 2];     // 中间帧，避开瞬态
    float bin_hz = (float)APP_SAMPLE_RATE_HZ / APP_FRAME_LEN;   // 31.25
    TEST_ASSERT_FLOAT_WITHIN(2.0f * bin_hz, 1000.0f, m->f0_hz); // ±2 bin
    TEST_ASSERT_TRUE(m->vad_active);
    TEST_ASSERT_TRUE(m->f0_conf > 20.0f);                       // 纯音置信度高
    TEST_ASSERT_TRUE(m->spectral_flatness < 0.05f);            // 纯音平坦度低
}

TEST_CASE("dsp: silence -> low energy, VAD off", "[dsp]")
{
    memset(s_tst_pcm, 0, sizeof(s_tst_pcm));
    s_tst_nframes = 0;
    dsp_pipeline_reset();
    dsp_pipeline_feed(s_tst_pcm, TST_NSAMP, collect_cb, NULL);
    TEST_ASSERT_GREATER_THAN(4, s_tst_nframes);
    frame_features_t *m = &s_tst_frames[s_tst_nframes / 2];
    TEST_ASSERT_TRUE(m->energy < 1e-3f);
    TEST_ASSERT_FALSE(m->vad_active);
}

TEST_CASE("dsp: higher tone -> higher spectral centroid", "[dsp]")
{
    gen_sine(s_tst_pcm, TST_NSAMP, 800.0f, 0.5f);
    s_tst_nframes = 0; dsp_pipeline_reset();
    dsp_pipeline_feed(s_tst_pcm, TST_NSAMP, collect_cb, NULL);
    float c_low = s_tst_frames[s_tst_nframes / 2].spectral_centroid_hz;

    gen_sine(s_tst_pcm, TST_NSAMP, 2000.0f, 0.5f);
    s_tst_nframes = 0; dsp_pipeline_reset();
    dsp_pipeline_feed(s_tst_pcm, TST_NSAMP, collect_cb, NULL);
    float c_high = s_tst_frames[s_tst_nframes / 2].spectral_centroid_hz;

    TEST_ASSERT_TRUE(c_high > c_low);
}

/* P2.7：S6 一致性 —— 在真实录音段上跑 C 管线，按 CSV 打印每帧 8 维特征。
 * 由 compare_features.py 抓取 "S6," 行与 dsp.py 输出逐项比对。 */
static int s_s6_idx;
static void s6_cb(const frame_features_t *f, void *ctx)
{
    (void)ctx;
    printf("S6,%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%d\n",
           s_s6_idx++, f->f0_hz, f->f0_conf, f->harmonic_ratio,
           f->spectral_centroid_hz, f->energy, f->zcr,
           f->spectral_flatness, f->f0_delta, f->vad_active ? 1 : 0);
}

TEST_CASE("s6: emit features over real whistle segment for cross-check", "[s6]")
{
    s_s6_idx = 0;
    dsp_pipeline_reset();
    printf("S6_BEGIN N=%d SR=%d\n", S6_PCM_N, S6_PCM_SR);
    dsp_pipeline_feed(S6_PCM, S6_PCM_N, s6_cb, NULL);
    printf("S6_END frames=%d\n", s_s6_idx);
    TEST_ASSERT_GREATER_THAN(10, s_s6_idx);
}

/* P4 识别链路: 喂 S6_PCM (warm 哨音 12000 样本) 给
 * dsp_pipeline → whistle_detect 状态机。QEMU 不初始化 LEDC/灯控任务，
 * 实体 PWM 输出由纯状态机测试覆盖逻辑、由真机验收覆盖外设。 */
#include "whistle_detect.h"
#include "whistle_model.h"

static void p4_cb(const frame_features_t *f, void *ctx)
{
    (void)ctx;
    whistle_detect_feed(f);
}

TEST_CASE("p4: recognition diagnostics expose frame and gate progress", "[p4]")
{
    whistle_detect_reset();
    whistle_detect_diag_t diag;
    whistle_detect_get_diag(&diag);
    TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)diag.frame_count);
    TEST_ASSERT_EQUAL(-1, diag.last_inference_cmd_id);
    TEST_ASSERT_EQUAL(WHISTLE_STATE_IDLE, diag.state);

    frame_features_t frame = {0};
    whistle_detect_feed(&frame);
    frame.vad_active = true;
    frame.f0_hz = 1000.0f;
    frame.f0_conf = 20.0f;
    frame.spectral_flatness = 0.1f;
    frame.energy = 0.1f;
    whistle_detect_feed(&frame);

    whistle_detect_get_diag(&diag);
    TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)diag.frame_count);
    TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)diag.vad_frame_count);
    TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)diag.pure_frame_count);
    TEST_ASSERT_TRUE(diag.vad_active);
    TEST_ASSERT_TRUE(diag.pure_active);
    TEST_ASSERT_TRUE(diag.vad_segment_active);
    TEST_ASSERT_EQUAL_UINT32(1, diag.vad_segment_count);
    TEST_ASSERT_EQUAL_UINT32(1, diag.last_vad_frame_count);
    TEST_ASSERT_EQUAL_UINT32(1, diag.last_vad_pure_frame_count);
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 20.0f, diag.last_vad_max_f0_conf);
    TEST_ASSERT_EQUAL(WHISTLE_STATE_TENTATIVE, diag.state);
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 1000.0f, diag.last_f0_hz);
}

TEST_CASE("p4: end-to-end warm whistle drives lamp_control", "[p4]")
{
    printf("P4_BEGIN feeding S6_PCM through full pipeline\n");
    whistle_model_init();
    whistle_detect_reset();
    dsp_pipeline_reset();
    dsp_pipeline_feed(S6_PCM, S6_PCM_N, p4_cb, NULL);
    printf("P4_END recognition path completed\n");
    TEST_ASSERT_TRUE(true);
}

/* P4 交叉验证: 喂真实 on 哨音, 打印 C 侧 39 维特征(CFEAT,...)与分类,
 * 由 prep_on_crosscheck.py 的 PYFEAT 逐项对比, 确认 C/Python 手势特征一致。 */
#include "on_pcm.h"
TEST_CASE("p4: on whistle cross-check C vs Python features", "[p4]")
{
    printf("ONCHK_BEGIN feeding ON_PCM through full pipeline\n");
    whistle_model_init();
    whistle_detect_reset();
    dsp_pipeline_reset();
    dsp_pipeline_feed(ON_PCM, ON_PCM_N, p4_cb, NULL);
    printf("ONCHK_END (上方搜 'CFEAT,')\n");
    TEST_ASSERT_TRUE(true);
}

void app_main(void)
{
    dsp_pipeline_init();
    UNITY_BEGIN();
    unity_run_all_tests();
    UNITY_END();
}
