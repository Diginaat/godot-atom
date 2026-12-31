#pragma once

#include <AzCore/Component/ComponentApplication.h>
#include <AzCore/Debug/TraceMessageBus.h>
#include <AzFramework/API/ApplicationAPI.h>
#include <AzFramework/CommandLine/CommandLine.h>

#include <memory>
#include <string>

namespace AZ::IO
{
    class LocalFileIO;
}

// Starts Atom inside Godot: O3DE's base application with only the parts that drawing needs. Nothing is read from an O3DE
// installation or project; the settings are part of the program.
class AtomApplication
    : public AZ::ComponentApplication
    , private AzFramework::ApplicationRequests::Bus::Handler
    , private AZ::Debug::TraceMessageBus::Handler
{
public:
    AZ_CLASS_ALLOCATOR(AtomApplication, AZ::SystemAllocator)

    // dataPath: the folder with Atom's prepared shaders (absolute). userPath: an absolute folder for the cache of the
    // graphics driver.
    AtomApplication(const std::string& dataPath, const std::string& userPath);
    ~AtomApplication() override;

    bool Start();
    void Stop();

protected:
    void CreateStaticModules(AZStd::vector<AZ::Module*>& outModules) override;
    AZ::ComponentTypeList GetRequiredSystemComponents() const override;
    void RegisterCoreComponents() override;
    void Reflect(AZ::ReflectContext* context) override;

private:
    explicit AtomApplication(const std::string& settings);

    void SetSettingsRegistrySpecializations(AZ::SettingsRegistryInterface::Specializations& specializations) override;
    void QueryApplicationType(AZ::ApplicationTypeQuery& appType) const override;

    bool OnPrintf(const char* window, const char* message) override; // Keeps O3DE's messages out of Godot's output.

    void NormalizePath(AZStd::string& path) override;
    void NormalizePathKeepCase(AZStd::string& path) override;
    void CalculateBranchTokenForEngineRoot(AZStd::string& token) const override;
    const AzFramework::CommandLine* GetCommandLine() override;
    const AzFramework::CommandLine* GetApplicationCommandLine() override;

    std::unique_ptr<AZ::IO::LocalFileIO> m_fileIO;
    AzFramework::CommandLine m_emptyCommandLine;
    bool m_started = false;
};
