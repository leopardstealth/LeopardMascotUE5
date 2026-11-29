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
	bool bFlipAlpha = true;      // UE's alpha reaches OBS inverted; flip it back (post-process material)
	float Brightness = 0.f;      // extra exposure in stops, transparent mode only
	bool bBounceLight = false;   // Lumen GI: off = no green bounce onto the mascot
	bool bReflections = false;   // Lumen reflections
	bool bMotionBlur = false;
	float Bloom = 0.f;           // his pick (Artdeck's camera had 0.675)
	int32 MaxFps = 60;

	// Destiny Ghost: floats beside the case (was on the lid, hiding the gift text) and hops on alerts
	float GhostX = 60.f;         // world units; camera sees about -80..84 across, -19..73 up
	float GhostZ = 24.f;
	bool bGhostFloat = true;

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
	void QuickSub(int32 Tier);
	void QuickGift(int32 Count);
	void QuickCheer(int32 Bits);
	void QueueTest();
	void CallCommandEvent(const TCHAR* EventName);
	void CallNoArgEvent(const TCHAR* EventName);
	void StartCalibration();
	void GhostHop();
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

	// Transparent mode locks exposure to what the camera used with the green backdrop
	// (without the green, auto exposure brightens the mascot). Measured once, saved as ExposureBias.
	void CalibrateTick();
	float ReadExposure() const;
	FTimerHandle CalTimer;
	TSharedPtr<class ISceneViewExtension, ESPMode::ThreadSafe> ViewExt;
	bool bCalibrating = false;
	int32 CalStep = 0;          // 0 = waiting for auto exposure to settle on green, 1 = measuring manual bias 0
	int32 CalTicks = 0;
	int32 CalStable = 0;
	float CalLast = 0.f;
	float GreenExposure = 0.f;
	bool bHaveBias = false;
	float ExposureBias = 0.f;
	bool bHaveOriginalPP = false;
	uint8 OrigOverrideMethod = 0, OrigOverrideBias = 0, OrigOverridePhys = 0;
	uint8 OrigMethod = 0;
	float OrigBias = 0.f;
	uint32 OrigPhys = 0;

	// Ghost
	void GhostTick();
	uint32 AlertSignature(FString& OutTexts) const;
	FTimerHandle GhostTimer;
	TWeakObjectPtr<AActor> Ghost;
	TWeakObjectPtr<AActor> SignActor;
	FRotator GhostBaseRot = FRotator::ZeroRotator;
	float GhostBaseY = 5.f;
	float GhostTime = 0.f;
	float HopStart = -100.f;
	bool bHaveBaseline = false;
	uint32 BaseSig = 0, LastSig = 0;
	FString LastTexts;
};
