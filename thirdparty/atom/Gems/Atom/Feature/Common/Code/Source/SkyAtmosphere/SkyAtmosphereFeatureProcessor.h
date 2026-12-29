/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <Atom/Feature/SkyAtmosphere/SkyAtmosphereFeatureProcessorInterface.h>

namespace AZ::Render
{
    //! Matches Constants of SkyAtmosphereCommon.azsli. Lengths are in kilometers.
    struct SkyAtmosphereConstants
    {
        float m_absorption[3] = {};
        float m_nearClip = 0.0f;
        float m_rayleighScattering[3] = {};
        float m_miePhaseFunctionG = 0.0f;
        float m_mieScattering[3] = {};
        float m_bottomRadius = 0.0f;
        float m_mieExtinction[3] = {};
        float m_topRadius = 0.0f;
        float m_mieAbsorption[3] = {};
        float m_rayMarchMin = 4.0f;
        float m_groundAlbedo[3] = {};
        float m_rayMarchMax = 14.0f;
        float m_rayleighDensityExpScale = 0.0f;
        float m_mieDensityExpScale = 0.0f;
        float m_absorptionDensity0LayerWidth = 0.0f;
        float m_absorptionDensity0ConstantTerm = -2.0f / 3.0f;
        float m_absorptionDensity0LinearTerm = 1.0f / 15.0f;
        float m_absorptionDensity1ConstantTerm = 8.0f / 3.0f;
        float m_absorptionDensity1LinearTerm = -1.0f / 15.0f;
        float m_nearFadeDistance = 0.0f;
        float m_sunColor[3] = {};
        float m_sunRadiusFactor = 0.0f;
        float m_sunDirection[3] = {};
        float m_sunFalloffFactor = 0.0f;
        float m_sunLimbColor[3] = {};
        float m_aerialEnergy = 1.0f;
        float m_luminanceFactor[3] = {};
        float m_aerialDepthFactor = 1.0f;
        float m_planetOrigin[3] = {};
        float m_aerialStrength = 1.0f;
    };
    static_assert(sizeof(SkyAtmosphereConstants) == 13 * 16);

    class SkyAtmosphereFeatureProcessor final : public SkyAtmosphereFeatureProcessorInterface
    {
    public:
        AZ_CLASS_ALLOCATOR(SkyAtmosphereFeatureProcessor, SystemAllocator)
        AZ_RTTI(AZ::Render::SkyAtmosphereFeatureProcessor, "{B7F3E0D9-2C64-4A1E-8D75-E1960A4B3C28}", SkyAtmosphereFeatureProcessorInterface);

        static void Reflect(ReflectContext* context);

        void Activate() override {}
        void Deactivate() override;

        void SetSettings(const SkyAtmosphereSettings& settings) override;
        const SkyAtmosphereSettings& GetSettings() const override { return m_settings; }
        void SetSkyViewImage(const Data::Instance<RPI::AttachmentImage>& image) override { m_skyViewImage = image; }

        const Data::Instance<RPI::AttachmentImage>& GetSkyViewImage() const { return m_skyViewImage; }
        const SkyAtmosphereConstants& GetConstants() const { return m_constants; }
        //! Differs after every change of the settings. Never 0.
        uint32_t GetVersion() const { return m_version; }

    private:
        SkyAtmosphereSettings m_settings;
        SkyAtmosphereConstants m_constants;
        uint32_t m_version = 1;
        Data::Instance<RPI::AttachmentImage> m_skyViewImage;
    };
} // namespace AZ::Render
