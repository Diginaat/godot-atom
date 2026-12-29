/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <Atom/RPI.Public/FeatureProcessor.h>
#include <Atom/RPI.Public/Image/AttachmentImage.h>
#include <AzCore/Math/Vector3.h>

namespace AZ::Render
{
    //! The air around a planet, from the gem SkyAtmosphere. Colors are linear sRGB. Coefficients are per kilometer.
    struct SkyAtmosphereSettings
    {
        bool m_enabled = false;
        Vector3 m_sunDirection = Vector3::CreateAxisZ();       //!< towards the sun
        Vector3 m_sunIlluminance = Vector3::CreateOne();       //!< above the atmosphere
        Vector3 m_rayleighScattering = Vector3(0.005802f, 0.013558f, 0.0331f); //!< by the air
        Vector3 m_mieScattering = Vector3(0.003996f);          //!< by dust and water in the air
        Vector3 m_mieAbsorption = Vector3(0.00044f);
        Vector3 m_absorption = Vector3(0.00065f, 0.001881f, 0.000085f); //!< by ozone
        Vector3 m_groundAlbedo = Vector3::CreateZero();
        float m_rayleighHeight = 8.0f;                         //!< kilometers upwards in which the density drops to 37%
        float m_mieHeight = 1.2f;
        float m_mieAnisotropy = 0.8f;                          //!< above -1 and below 1
        float m_planetRadius = 6360.0f;                        //!< in kilometers
        float m_groundHeight = 0.0f;                           //!< of the planet in the world, in meters
        float m_atmosphereHeight = 100.0f;                     //!< in kilometers
        float m_aerialStrength = 1.0f;                         //!< of the haze over objects
        float m_aerialEnergy = 1.0f;                           //!< multiplies the light of the haze, not of the sky image
        float m_aerialDepthFactor = 1.0f;                      //!< higher makes objects look further away
    };

    class SkyAtmosphereFeatureProcessorInterface : public RPI::FeatureProcessor
    {
    public:
        AZ_RTTI(AZ::Render::SkyAtmosphereFeatureProcessorInterface, "{6D1C7A52-93E8-4F0B-A2D4-58B0C3E9F716}", AZ::RPI::FeatureProcessor);

        static constexpr uint32_t SkyViewWidth = 192;
        static constexpr uint32_t SkyViewHeight = 108;

        virtual void SetSettings(const SkyAtmosphereSettings& settings) = 0;
        virtual const SkyAtmosphereSettings& GetSettings() const = 0;
        //! The image that gets the light of the sky in every direction, in linear sRGB. See SkyViewLutParamsToUv for its layout.
        virtual void SetSkyViewImage(const Data::Instance<RPI::AttachmentImage>& image) = 0;
    };
} // namespace AZ::Render
