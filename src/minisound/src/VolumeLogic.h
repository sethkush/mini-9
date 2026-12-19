/*
 *  VolumeLogic.h  —  Sound Manager volume values (no Toolbox calls)
 *
 *  A volume is right:left, 16 bits each; 0x0100 is unity (full).
 */
#pragma once
#include <MacTypes.h>

#define kVolumeUnity    0x0100

UInt32 VolumeClamp(UInt32 rightLeft);   /* each half min(half, 0x0100) */

/* Component flags for the wrapper, from the Built-in driver's flags:
   everything except cmpWantsRegisterMessage, which the wrapper can't
   answer until it is attached */
#define kCmpWantsRegisterMessage    0x80000000
UInt32 WrapperComponentFlags(UInt32 builtInFlags);

/* Gain actually applied to the samples: main (hardware) volume times the
   plain volume SysBeep sets around a beep, per channel; 0 when muted. */
UInt32 VolumeCombine(UInt32 hwVolume, UInt32 volume, Boolean muted);

/* Scale interleaved 16-bit samples in place. Left channel (and mono)
   uses the low word of rightLeft, right channel the high word. */
void VolumeScale16(SInt16 *samples, UInt32 frames, UInt16 channels,
                   UInt32 rightLeft);

/* ---- Perceptual volume (VolumeGain*, VolumeScaleCopy16) ----
 *
 * The slider positions above are linear: 0x0080, half the slider, would be
 * only -6 dB, so most of the slider sounds loud and the bottom drops away.
 * Hardware volume controls step in decibels, and so does this: full slider
 * is 0 dB, each 1/256 of slider is kVolumeRangeDB/256 dB quieter, 0 is
 * silence. Gains are Q15 (0x8000 = unity), packed right:left like volumes,
 * so quiet settings keep their resolution.
 */
#define kGainUnity      0x8000
#define kVolumeRangeDB  40

UInt16 VolumeCurve(UInt16 slider);      /* 0..0x100 slider -> Q15 gain */

/* Main volume x plain volume, through the curve, per channel; 0 if muted */
UInt32 VolumeGain(UInt32 hwVolume, UInt32 volume, Boolean muted);

/* Scale interleaved 16-bit samples from `in` into `out` (which may be the
   same buffer), ramping each channel's gain linearly from `from` to `to`
   across the buffer so a change of volume doesn't click. Gains are Q15
   right:left; left channel (and mono) uses the low word. */
void VolumeScaleCopy16(const SInt16 *in, SInt16 *out, UInt32 frames,
                       UInt16 channels, UInt32 from, UInt32 to);
