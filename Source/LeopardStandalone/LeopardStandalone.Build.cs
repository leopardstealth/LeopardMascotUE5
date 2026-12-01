using UnrealBuildTool;

public class LeopardStandalone : ModuleRules
{
	public LeopardStandalone(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] {
			"Core", "CoreUObject", "Engine", "InputCore", "Slate", "SlateCore", "CinematicCamera", "TwitchPlugin", "TwitchSettingsPlugin", "ImageCore", "RHI", "RenderCore", "ProceduralMeshComponent",
			// needed only because the TwiWorks headers include these
			"HTTP", "Json", "WebSockets", "HTTPServer"
		});
	}
}
