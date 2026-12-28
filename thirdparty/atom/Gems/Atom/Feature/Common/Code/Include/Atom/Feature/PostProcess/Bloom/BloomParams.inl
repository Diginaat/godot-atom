/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

// Macros below are of the form:
// PARAM(NAME, MEMBER_NAME, DEFAULT_VALUE, ...)

AZ_GFX_BOOL_PARAM(Enabled, m_enabled, false)
AZ_GFX_ANY_PARAM_BOOL_OVERRIDE(bool, Enabled, m_enabled)

// Brightness threshold for bloom
AZ_GFX_FLOAT_PARAM(Threshold, m_threshold, Bloom::DefaultThreshold)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, Threshold, m_threshold)

// Soft knee value for smooth threshold falloff
AZ_GFX_FLOAT_PARAM(Knee, m_knee, Bloom::DefaultKnee)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, Knee, m_knee)

AZ_GFX_FLOAT_PARAM(Intensity, m_intensity, Bloom::DefaultIntensity)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, Intensity, m_intensity)

AZ_GFX_BOOL_PARAM(BicubicEnabled, m_enableBicubic, Bloom::DefaultEnableBicubicFilter)
AZ_GFX_ANY_PARAM_BOOL_OVERRIDE(bool, BicubicEnabled, m_enableBicubic)

AZ_GFX_FLOAT_PARAM(KernelSizeScale, m_kernelSizeScale, Bloom::DefaultKernelSizeScale)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, KernelSizeScale, m_kernelSizeScale)

// Kernel width for each downsampled blurring stage, the value is the ratio of kernel size and screen width
// for example for a 80x100 image with ratio 0.04 the kernel size is 100 x 0.04 = 4 pixel, i.e. 4x4
AZ_GFX_FLOAT_PARAM(KernelSizeStage0, m_kernelSizeStage0, Bloom::DefaultScreenPercentStage0)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, KernelSizeStage0, m_kernelSizeStage0)
AZ_GFX_FLOAT_PARAM(KernelSizeStage1, m_kernelSizeStage1, Bloom::DefaultScreenPercentStage1)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, KernelSizeStage1, m_kernelSizeStage1)
AZ_GFX_FLOAT_PARAM(KernelSizeStage2, m_kernelSizeStage2, Bloom::DefaultScreenPercentStage2)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, KernelSizeStage2, m_kernelSizeStage2)
AZ_GFX_FLOAT_PARAM(KernelSizeStage3, m_kernelSizeStage3, Bloom::DefaultScreenPercentStage3)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, KernelSizeStage3, m_kernelSizeStage3)
AZ_GFX_FLOAT_PARAM(KernelSizeStage4, m_kernelSizeStage4, Bloom::DefaultScreenPercentStage4)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, KernelSizeStage4, m_kernelSizeStage4)

// Tint color for each downsample stage
AZ_GFX_VEC3_PARAM(TintStage0, m_tintStage0, Bloom::DefaultTint)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(AZ::Vector3, TintStage0, m_tintStage0)
AZ_GFX_VEC3_PARAM(TintStage1, m_tintStage1, Bloom::DefaultTint)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(AZ::Vector3, TintStage1, m_tintStage1)
AZ_GFX_VEC3_PARAM(TintStage2, m_tintStage2, Bloom::DefaultTint)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(AZ::Vector3, TintStage2, m_tintStage2)
AZ_GFX_VEC3_PARAM(TintStage3, m_tintStage3, Bloom::DefaultTint)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(AZ::Vector3, TintStage3, m_tintStage3)
AZ_GFX_VEC3_PARAM(TintStage4, m_tintStage4, Bloom::DefaultTint)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(AZ::Vector3, TintStage4, m_tintStage4)

// --- The glow of the Godot Engine ---

// Selects bright pixels, sizes the blur and blends the result the way Godot does. Threshold is then the brightness, after
// exposure, where the glow starts; Knee is not used; and the kernel sizes are the diameters in pixels of each stage.
AZ_GFX_BOOL_PARAM(GodotGlowEnabled, m_godotGlowEnabled, false)
AZ_GFX_ANY_PARAM_BOOL_OVERRIDE(bool, GodotGlowEnabled, m_godotGlowEnabled)

// The glow is complete this much above the threshold
AZ_GFX_FLOAT_PARAM(GodotThresholdRange, m_godotThresholdRange, 2.0f)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, GodotThresholdRange, m_godotThresholdRange)

// The part of every pixel that glows, however dark it is
AZ_GFX_FLOAT_PARAM(GodotMinimumGlow, m_godotMinimumGlow, 0.0f)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, GodotMinimumGlow, m_godotMinimumGlow)

// The highest brightness, after exposure, that glows
AZ_GFX_FLOAT_PARAM(GodotLuminanceCap, m_godotLuminanceCap, 12.0f)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, GodotLuminanceCap, m_godotLuminanceCap)

// Exposure that is applied after the bloom
AZ_GFX_FLOAT_PARAM(GodotExposure, m_godotExposure, 1.0f)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, GodotExposure, m_godotExposure)

// Godot's EnvironmentGlowBlendMode
AZ_GFX_UINT32_PARAM(GodotBlendMode, m_godotBlendMode, 0)
AZ_GFX_ANY_PARAM_BOOL_OVERRIDE(uint32_t, GodotBlendMode, m_godotBlendMode)

// For blend mode screen: the brightness, after exposure, that the tonemapper makes white
AZ_GFX_FLOAT_PARAM(GodotWhite, m_godotWhite, 1.0f)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, GodotWhite, m_godotWhite)

// For blend mode mix: how much of the image is replaced
AZ_GFX_FLOAT_PARAM(GodotMix, m_godotMix, 0.0f)
AZ_GFX_FLOAT_PARAM_FLOAT_OVERRIDE(float, GodotMix, m_godotMix)
