/*
 *  test_volumelogic.c  —  host tests for VolumeLogic (volume clamping)
 */
#include <stdio.h>
#include <math.h>
#include "VolumeLogic.h"

static int gFailures;
#define CHECK(cond) do { if (!(cond)) { \
    printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); gFailures++; } } while (0)

static void test_clamp_full(void)
{
    CHECK(VolumeClamp(0x01000100) == 0x01000100);
}

static void test_clamp_per_channel(void)
{
    /* right:left halves clamp independently and never swap */
    CHECK(VolumeClamp(0x02000080) == 0x01000080);
    CHECK(VolumeClamp(0x00400300) == 0x00400100);
}

static void test_clamp_zero(void)
{
    CHECK(VolumeClamp(0) == 0);
}

static void test_wrapper_flags_drop_register_message(void)
{
    /* awgc probed as 8000000C: cmpWantsRegisterMessage must not be copied */
    CHECK(WrapperComponentFlags(0x8000000C) == 0x0000000C);
    CHECK(WrapperComponentFlags(0x0000000C) == 0x0000000C);
}

static void test_combine_full(void)
{
    CHECK(VolumeCombine(0x01000100, 0x01000100, false) == 0x01000100);
}

static void test_combine_scales_each_channel(void)
{
    /* main volume x plain volume, right and left on their own */
    CHECK(VolumeCombine(0x00800080, 0x01000100, false) == 0x00800080);
    CHECK(VolumeCombine(0x01000100, 0x00400080, false) == 0x00400080);
    CHECK(VolumeCombine(0x00800080, 0x00800080, false) == 0x00400040);
}

static void test_combine_muted_is_silent(void)
{
    CHECK(VolumeCombine(0x01000100, 0x01000100, true) == 0);
}

static void test_scale_stereo_per_channel(void)
{
    /* interleaved L,R; volume high word = right, low word = left */
    SInt16 s[4] = { 1000, -1000, 2000, -2000 };
    VolumeScale16(s, 2, 2, 0x00400080);
    CHECK(s[0] == 500 && s[1] == -250 && s[2] == 1000 && s[3] == -500);
}

static void test_scale_unity_unchanged(void)
{
    SInt16 s[2] = { -32768, 32767 };
    VolumeScale16(s, 1, 2, 0x01000100);
    CHECK(s[0] == -32768 && s[1] == 32767);
}

static void test_scale_mono_uses_left(void)
{
    SInt16 s[2] = { 1000, 1000 };
    VolumeScale16(s, 2, 1, 0x01000080);
    CHECK(s[0] == 500 && s[1] == 500);
}

static void test_scale_zero_silences(void)
{
    SInt16 s[2] = { 1234, -1234 };
    VolumeScale16(s, 1, 2, 0);
    CHECK(s[0] == 0 && s[1] == 0);
}

/* ---- perceptual volume ---- */

static double dB(UInt16 q15) { return 20 * log10(q15 / 32768.0); }

static void test_curve_ends(void)
{
    CHECK(VolumeCurve(0) == 0);
    CHECK(VolumeCurve(0x100) == kGainUnity);
    CHECK(VolumeCurve(0x200) == kGainUnity);        /* clamped */
    CHECK(fabs(dB(VolumeCurve(1)) - (-40 + 40.0 / 256)) < 0.1);
}

static void test_curve_is_decibels(void)
{
    /* half the slider is half the range in dB, not -6 dB */
    CHECK(fabs(dB(VolumeCurve(0x80)) - (-20)) < 0.05);
    CHECK(fabs(dB(VolumeCurve(0x40)) - (-30)) < 0.05);
    CHECK(fabs(dB(VolumeCurve(0xC0)) - (-10)) < 0.05);
}

static void test_curve_rises(void)
{
    UInt16 v;
    for (v = 1; v <= 0x100; v++) CHECK(VolumeCurve(v) > VolumeCurve(v - 1));
}

static void test_gain_combines_in_dB(void)
{
    /* main -20 dB with plain -20 dB is -40 dB; per channel; muted is 0 */
    UInt32 g = VolumeGain(0x01000080, 0x01000080, false);
    CHECK((g >> 16) == kGainUnity);
    CHECK(fabs(dB(g & 0xFFFF) - (-40)) < 0.2);
    CHECK(VolumeGain(0x01000100, 0x01000100, false) == 0x80008000);
    CHECK(VolumeGain(0x01000100, 0x01000100, true) == 0);
    CHECK(VolumeGain(0, 0x01000100, false) == 0);
}

static void test_copy_leaves_source_alone(void)
{
    /* the point of copying: a sound replayed from the same buffer must not
       get quieter each time */
    SInt16 in[4] = { 10000, -10000, 20000, -20000 }, out[4];
    VolumeScaleCopy16(in, out, 2, 2, 0x40004000, 0x40004000);
    CHECK(in[0] == 10000 && in[1] == -10000 && in[2] == 20000 && in[3] == -20000);
    CHECK(out[0] == 5000 && out[1] == -5000 && out[2] == 10000 && out[3] == -10000);
}

static void test_copy_unity_and_extremes(void)
{
    SInt16 in[2] = { -32768, 32767 }, out[2];
    VolumeScaleCopy16(in, out, 1, 2, 0x80008000, 0x80008000);
    CHECK(out[0] == -32768 && out[1] == 32767);
    VolumeScaleCopy16(in, out, 1, 2, 0, 0);
    CHECK(out[0] == 0 && out[1] == 0);
}

static void test_copy_per_channel_and_mono(void)
{
    SInt16 st[2] = { 1000, 1000 }, mono[2] = { 1000, 1000 }, o[2];
    VolumeScaleCopy16(st, o, 1, 2, 0x20004000, 0x20004000);   /* R 1/4, L 1/2 */
    CHECK(o[0] == 500 && o[1] == 250);
    VolumeScaleCopy16(mono, o, 2, 1, 0x80004000, 0x80004000);  /* mono: left */
    CHECK(o[0] == 500 && o[1] == 500);
}

static void test_ramp_is_smooth_and_arrives(void)
{
    /* full -> silent over 256 frames: never rises, no step bigger than one
       frame's share, and the last frame is at the target */
    SInt16 in[512], out[512];
    int i, ok = 1;
    for (i = 0; i < 512; i++) in[i] = 30000;
    VolumeScaleCopy16(in, out, 256, 2, 0x80008000, 0);
    for (i = 1; i < 256; i++) {
        if (out[2 * i] > out[2 * (i - 1)]) ok = 0;
        if (out[2 * (i - 1)] - out[2 * i] > 30000 / 256 + 2) ok = 0;
    }
    CHECK(ok);
    CHECK(out[2 * 255] < 120 && out[2 * 255 + 1] < 120);
    CHECK(out[0] > 29800);
}

int main(void)
{
    test_curve_ends();
    test_curve_is_decibels();
    test_curve_rises();
    test_gain_combines_in_dB();
    test_copy_leaves_source_alone();
    test_copy_unity_and_extremes();
    test_copy_per_channel_and_mono();
    test_ramp_is_smooth_and_arrives();
    test_clamp_full();
    test_clamp_per_channel();
    test_clamp_zero();
    test_wrapper_flags_drop_register_message();
    test_combine_full();
    test_combine_scales_each_channel();
    test_combine_muted_is_silent();
    test_scale_stereo_per_channel();
    test_scale_unity_unchanged();
    test_scale_mono_uses_left();
    test_scale_zero_silences();
    if (gFailures) { printf("test_volumelogic: %d failed\n", gFailures); return 1; }
    printf("test_volumelogic: all passed\n");
    return 0;
}
