// Leopard alert tools: F12 menu (test alerts + settings), transparent background, saved settings.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "LeopardToolsSubsystem.generated.h"

class SWidget;
class IInputProcessor;

// Settings shown in the F12 menu. Saved to GameUserSettings.ini, section [LeopardAlert].
struct FLeopardAlertSettings
{
	bool bTransparent = false;   // hide the green backdrop (OBS Game Capture + "Allow Transparency")
	bool bBounceLight = false;   // Lumen GI: off = no green bounce onto the mascot
	bool bReflections = false;   // Lumen reflections
	bool bMotionBlur = false;
	float Bloom = 0.675f;        // the camera's original bloom
	int32 MaxFps = 60;

	// test alert inputs (also remembered)
	FString TestName = TEXT("TestViewer");
	int32 Tier = 1;              // 0 = Prime, 1..3
	int32 Months = 3;
	int32 GiftCount = 5;
	int32 Bits = 100;
};

UCLASS()
class ULeopardToolsSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;

	void ToggleMenu();
	bool IsMenuOpen() const { return MenuWidget.IsValid(); }

	FLeopardAlertSettings Settings;

	// actions used by the menu
	void ApplySettings();
	void SaveSettings();
	void ResetSettings();
	void SendSub(bool bResub);
	void SendGift(bool bBomb);
	void SendCheer();
	void CallCommandEvent(const TCHAR* EventName);
	void CallNoArgEvent(const TCHAR* EventName);
	FString LastAction;

protected:
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

private:
	void LoadSettings();
	void OpenMenu();
	void CloseMenu();
	TSharedRef<SWidget> BuildMenu();

	TSharedPtr<IInputProcessor> KeyProcessor;
	TSharedPtr<SWidget> MenuWidget;
	TSharedPtr<SWidget> MenuContainer;
	FTimerHandle ApplyTimer;
};
