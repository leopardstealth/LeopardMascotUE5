// Leopard alert tools: F12 menu (test alerts + settings), transparent background, saved settings,
// Ghost, fitted sign, text effects, alert light, smooth pose changes and idle variety.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "LeopardToolsSubsystem.generated.h"

class SWidget;
class IInputProcessor;
class UTextRenderComponent;
class UStaticMeshComponent;
class USkeletalMeshComponent;
class UInstancedStaticMeshComponent;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class UMaterialParameterCollection;
class UCineCameraComponent;
struct FLeoPoseData;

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

	// change 4: sign
	bool bFitSign = true;        // board grows to fit the name; very long names shrink
	// change 3: text effects
	bool bTextFX = true;         // neon tier colours + pop
	float NeonGlow = 1.0f;       // glow around the neon text (bloom on bright pixels only)
	bool bSparkles = true;
	bool bConfetti = true;
	float LightStrength = 1.0f;  // coloured light from the sign onto the leopard and props
	// changes 1 + 2: animation
	bool bSmoothPoses = true;    // blend between sitting / sign / sax instead of snapping
	bool bIdleVariety = true;    // head turns, glances, nods, blinks, brow raises while idle

	// test alert inputs (also remembered)
	FString TestName = TEXT("TestViewer");
	int32 Tier = 1;              // 0 = Prime, 1..3
	int32 Months = 3;
	int32 GiftCount = 5;
	int32 Bits = 100;
};

// What the alert currently playing is (read from Artdeck's event queue).
struct FLeoAlert
{
	int32 Kind = 0;       // 0 unknown, 1 sub, 2 resub, 3 gift, 4 gift bomb, 5 cheer
	int32 Tier = 1;       // 0 prime, 1..3
	int32 Bits = 0;
	int32 Count = 0;
	FString Name;
};

UCLASS()
class ULeopardToolsSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;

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
	void PreviewFX();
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

	// ---------------- scene lookup
	void FindScene();
	bool bSceneFound = false;
	TWeakObjectPtr<AActor> Ghost;
	TWeakObjectPtr<AActor> SignActor;
	TWeakObjectPtr<USkeletalMeshComponent> SignMesh, BaseMesh, SaxMesh;
	TWeakObjectPtr<UCineCameraComponent> CamComp;

	// ---------------- Ghost
	void GhostTick(float Now);
	uint32 AlertSignature(FString& OutTexts) const;
	FRotator GhostBaseRot = FRotator::ZeroRotator;
	float GhostBaseY = 5.f;
	float HopStart = -100.f;
	bool bHaveBaseline = false;
	uint32 BaseSig = 0, LastSig = 0;
	FString LastTexts;

	// ---------------- alert tracking (Artdeck's level Blueprint queue)
	void TrackAlerts(float Now);
	void OnAlertStart(float Now);
	void OnAlertEnd(float Now);
	void LogLine(const FString& Line) const;
	bool bPropsSearched = false;
	class FBoolProperty* RunningProp = nullptr;
	class FArrayProperty* QueueProp = nullptr;
	bool bAlertRunning = false;
	bool bUseSignatureFallback = false;
	float AlertStart = -100.f;
	float AlertEnd = -100.f;
	FLeoAlert Current;
	TArray<FLeoAlert> Pending;
	TSet<FString> SeenIds;

	// ---------------- sign + texts
	struct FTextInfo
	{
		TWeakObjectPtr<UTextRenderComponent> Comp;
		FColor OrigColor;
		float OrigSize = 1.f;
		FVector OrigScale = FVector::OneVector;
		UMaterialInstanceDynamic* Neon = nullptr;   // kept alive by KeepAlive
		float LimitLocal = 0.f;                     // max text width (local units) before shrinking; 0 = board decides
	};
	void SetupSignAndTexts();
	void TextTick(float Now, float Dt);
	TArray<FTextInfo> Texts;    // 0 USERNAME, 1 ACTION NAME, 2 USERNAME_Case, 3 Has Gifted, 4 SUBS AMOUNT
	TWeakObjectPtr<UStaticMeshComponent> BoardFrame, BoardInner, BoardOutline;
	FTransform UserTextRel;
	float BoardInnerW = 0.f;    // current inner width, local units
	bool bSignSetup = false;

	// ---------------- sparkles + confetti + light
	struct FLeoParticle
	{
		FVector P, V;
		FRotator R, RV;
		FVector Size;
		FLinearColor C;
		float Born = 0.f, Life = 1.f, Phase = 0.f, Glow = 1.f;
		bool bSparkle = false;
	};
	void FxTick(float Now, float Dt);
	void SpawnConfetti(const FVector& At, int32 N, const FLinearColor& Main);
	FVector AlertAnchor() const;
	FLinearColor AlertColor() const;
	TWeakObjectPtr<UInstancedStaticMeshComponent> FxISM;
	TArray<FLeoParticle> Particles;
	float NextSparkle = 0.f;
	int32 LastInstanceCount = -1;
	float ConfettiAt = -1.f;
	float PreviewUntil = -100.f;
	float SignShownAt = -100.f;
	bool bSignWasShown = false;
	float LastLight = -1.f;

	// ---------------- poses (changes 1 + 2)
	void SetupPoses();
	void PoseTick(float Now, float Dt);
	void OnBonesFinalized(TWeakObjectPtr<USkeletalMeshComponent> Comp);
	TSharedPtr<FLeoPoseData> Pose;

	UPROPERTY()
	TArray<TObjectPtr<UObject>> KeepAlive;
	UPROPERTY()
	TObjectPtr<UMaterialParameterCollection> MPC;
};
