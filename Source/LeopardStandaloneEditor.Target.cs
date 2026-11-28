using UnrealBuildTool;

public class LeopardStandaloneEditorTarget : TargetRules
{
	public LeopardStandaloneEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.V5;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_5;
		ExtraModuleNames.Add("LeopardStandalone");
	}
}
