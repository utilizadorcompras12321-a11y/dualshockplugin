using System.IO;
using UnrealBuildTool;

public class DualShockPlugin : ModuleRules
{
	public DualShockPlugin(ReadOnlyTargetRules Target) : base(Target)
	{
		// The vendored JoyShockLibrary and hidapi sources are plain C/C++ that must NOT see Unreal headers
		// or macros (min/max/check/...), so: no PCH is force-included and no unity blobs are merged.
		PCHUsage = PCHUsageMode.NoPCHs;
		bUseUnity = false;
		bEnableExceptions = true;
		ShadowVariableWarningLevel = WarningLevel.Off;
		bEnableUndefinedIdentifierWarnings = false;

		string ThirdParty = Path.Combine(ModuleDirectory, "ThirdParty");
		PrivateIncludePaths.Add(Path.Combine(ThirdParty, "JoyShock"));
		PrivateIncludePaths.Add(Path.Combine(ThirdParty, "hidapi"));

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
			"ApplicationCore",
			"InputDevice"
		});

		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			PublicSystemLibraries.AddRange(new string[] { "setupapi.lib", "hid.lib" });
			PrivateDefinitions.Add("_CRT_SECURE_NO_WARNINGS=1");
		}
	}
}
