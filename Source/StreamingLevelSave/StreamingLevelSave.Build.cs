using UnrealBuildTool;

public class StreamingLevelSave : ModuleRules
{
	public StreamingLevelSave(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new[] { "Core", "Engine", "CoreUObject" });
		PrivateDependencyModuleNames.AddRange(new[] { "CoreOnline" });
	}
}
