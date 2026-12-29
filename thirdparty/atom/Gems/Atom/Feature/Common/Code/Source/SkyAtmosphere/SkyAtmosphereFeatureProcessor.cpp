/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <SkyAtmosphere/SkyAtmosphereFeatureProcessor.h>

#include <AzCore/Serialization/SerializeContext.h>

namespace AZ::Render
{
    void SkyAtmosphereFeatureProcessor::Reflect(ReflectContext* context)
    {
        if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
        {
            serializeContext->Class<SkyAtmosphereFeatureProcessor, FeatureProcessor>()->Version(0);
        }
    }

    void SkyAtmosphereFeatureProcessor::Deactivate()
    {
        m_settings = {};
        m_skyViewImage = {};
    }

    void SkyAtmosphereFeatureProcessor::SetSettings(const SkyAtmosphereSettings& settings)
    {
        m_settings = settings;
        ++m_version;

        const float height = AZStd::max(settings.m_atmosphereHeight, 1.0f);
        const float radius = AZStd::max(settings.m_planetRadius, 1.0f);
        SkyAtmosphereConstants& constants = m_constants;
        constants.m_bottomRadius = radius;
        constants.m_topRadius = radius + height;
        Vector3(0.0f, 0.0f, settings.m_groundHeight * 0.001f - radius).StoreToFloat3(constants.m_planetOrigin);
        settings.m_rayleighScattering.StoreToFloat3(constants.m_rayleighScattering);
        settings.m_mieScattering.StoreToFloat3(constants.m_mieScattering);
        settings.m_mieAbsorption.StoreToFloat3(constants.m_mieAbsorption);
        (settings.m_mieScattering + settings.m_mieAbsorption).StoreToFloat3(constants.m_mieExtinction);
        settings.m_absorption.StoreToFloat3(constants.m_absorption);
        settings.m_groundAlbedo.StoreToFloat3(constants.m_groundAlbedo);
        settings.m_sunIlluminance.StoreToFloat3(constants.m_luminanceFactor);
        settings.m_sunDirection.GetNormalizedSafe().StoreToFloat3(constants.m_sunDirection);
        constants.m_miePhaseFunctionG = AZStd::clamp(settings.m_mieAnisotropy, -0.99f, 0.99f);
        constants.m_rayleighDensityExpScale = -1.0f / AZStd::clamp(settings.m_rayleighHeight, 0.01f, height);
        constants.m_mieDensityExpScale = -1.0f / AZStd::clamp(settings.m_mieHeight, 0.01f, height);
        // The ozone is around this height, as on Earth.
        constants.m_absorptionDensity0LayerWidth = height * 0.25f;
        constants.m_aerialEnergy = AZStd::max(settings.m_aerialEnergy, 0.0f);
        constants.m_aerialStrength = AZStd::max(settings.m_aerialStrength, 0.0f);
        constants.m_aerialDepthFactor = AZStd::max(settings.m_aerialDepthFactor, 0.0f);
    }
} // namespace AZ::Render
