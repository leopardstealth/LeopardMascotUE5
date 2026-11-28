using UnrealBuildTool;

public class LeopardStandaloneTarget : TargetRules
{
	public LeopardStandaloneTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Game;
		DefaultBuildSettings = BuildSettingsVersion.V5;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_5;
		ExtraModuleNames.Add("LeopardStandalone");
	}
}
