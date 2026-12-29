/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <Atom/RPI.Public/FeatureProcessor.h>
#include <AzCore/Math/Vector3.h>
#include <AzCore/std/containers/vector.h>

namespace AZ::Render
{
    enum class VolumetricFogShape : uint32_t
    {
        Ellipsoid = 0,
        Cone,
        Cylinder,
        Box,
        World // everywhere
    };

    //! A place with its own fog, that is added to the fog of the settings. Matches FogVolume of VolumetricFog/ViewSrg.azsli.
    struct VolumetricFogVolume
    {
        float m_worldToLocal[12] = {};  //!< rows of a 3x4 matrix. Local space has Y up
        float m_center[3] = {};         //!< in world space
        float m_radius = 0.0f;          //!< of a sphere around the volume, in meters
        float m_size[3] = { 1.0f, 1.0f, 1.0f };
        VolumetricFogShape m_shape = VolumetricFogShape::Box;
        float m_albedo[3] = { 1.0f, 1.0f, 1.0f }; //!< linear sRGB
        float m_density = 1.0f;                   //!< per meter; a negative density removes fog
        float m_emission[3] = {};                 //!< linear sRGB
        float m_heightFalloff = 0.0f;
        float m_edgeFade = 0.1f;
        float m_padding[3] = {};
    };

    //! Fog that is lit by all lights and shows their shadows. It is calculated in a grid in front of the camera.
    //! Colors are linear sRGB, distances are in meters.
    struct VolumetricFogSettings
    {
        bool m_enabled = false;
        bool m_filterEnabled = true;       //!< blurs the grid
        uint32_t m_gridSize = 64;          //!< the average number of cells along the width and the height of the view
        uint32_t m_gridDepth = 64;
        float m_length = 64.0f;            //!< of the fog in front of the camera
        float m_detailSpread = 2.0f;       //!< higher gives smaller cells near the camera
        float m_temporalBlend = 0.9f;      //!< 0..1, the part of the last frame that is kept
        float m_density = 0.05f;           //!< per meter
        Vector3 m_albedo = Vector3::CreateOne();
        Vector3 m_emission = Vector3::CreateZero();
        float m_anisotropy = 0.2f;         //!< above -1 and below 1; positive scatters light forward
        Vector3 m_ambientColor = Vector3::CreateZero();
        float m_ambientInject = 0.0f;      //!< the strength of the ambient light
        float m_skyContribution = 1.0f;    //!< 0..1, the part of the ambient light that comes from the specular environment map
        float m_skyAffect = 1.0f;          //!< 0..1, how much fog covers the sky
    };

    //! The energy of a light in the fog is its AffectsGIFactor.
    class VolumetricFogFeatureProcessorInterface : public RPI::FeatureProcessor
    {
    public:
        AZ_RTTI(AZ::Render::VolumetricFogFeatureProcessorInterface, "{0E8B2F5D-6A0C-4C7B-9B1E-3D5E2A7F4C61}", AZ::RPI::FeatureProcessor);

        virtual void SetSettings(const VolumetricFogSettings& settings) = 0;
        virtual const VolumetricFogSettings& GetSettings() const = 0;
        //! Replaces all volumes.
        virtual void SetVolumes(const AZStd::vector<VolumetricFogVolume>& volumes) = 0;
    };
} // namespace AZ::Render
