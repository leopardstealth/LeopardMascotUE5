#include "LeopardToolsSubsystem.h"

#include "CineCameraActor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "CineCameraComponent.h"
#include "Engine/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/LevelScriptActor.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Engine.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ConfigCacheIni.h"
#include "TimerManager.h"
#include "Materials/MaterialInterface.h"
#include "SceneManagement.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Animation/AnimInstance.h"

#include "Framework/Application/SlateApplication.h"
#include "Framework/Application/IInputProcessor.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWeakWidget.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"

#include "TwitchChatConnector.h"   // TwiWorks: FTwitchSubscription, FTwitchCheer, FTwitchMessageAuthor

#define LOCTEXT_NAMESPACE "LeopardTools"

static const TCHAR* GSection = TEXT("LeopardAlert");

// ---------------------------------------------------------------- F12 key (only reaches us while the app has focus)
class FLeopardF12Processor : public IInputProcessor
{
public:
	explicit FLeopardF12Processor(ULeopardToolsSubsystem* InOwner) : Owner(InOwner) {}
	virtual void Tick(const float, FSlateApplication&, TSharedRef<ICursor>) override {}
	virtual bool HandleKeyDownEvent(FSlateApplication&, const FKeyEvent& InKeyEvent) override
	{
		const FKey K = InKeyEvent.GetKey();
		if (K == EKeys::F12)
		{
			if (!InKeyEvent.IsRepeat() && Owner.IsValid())
			{
				Owner->ToggleMenu();
			}
			return true;
		}
		// his ask Dec 3: F11 replays the latest alert (same as the F12 menu button)
		if (K == EKeys::F11)
		{
			if (!InKeyEvent.IsRepeat() && Owner.IsValid()) Owner->ReplayLast();
			return true;
		}
		// his ask Dec 6: F9 turns AFK mode on/off
		if (K == EKeys::F9)
		{
			if (!InKeyEvent.IsRepeat() && Owner.IsValid()) Owner->AfkToggleKey();
			return true;
		}
		// his ask Dec 3: hold Space to talk to the sign. Dec 9 (his report: the sign ignored Space with the F12 menu open
		// until a restart): it works with the menu open too, only not while a text box in the menu is being typed in
		if (K == EKeys::SpaceBar && Owner.IsValid() && !TypingInMenu() && Owner->Settings.bSpeechSign)
		{
			if (!InKeyEvent.IsRepeat()) Owner->SpeechKey(true);
			return true;
		}
		if (K == EKeys::Escape && Owner.IsValid() && Owner->IsSpeechBusy())
		{
			if (!InKeyEvent.IsRepeat()) Owner->SpeechCancel();
			return true;
		}
		return false;
	}
	virtual bool HandleKeyUpEvent(FSlateApplication&, const FKeyEvent& InKeyEvent) override
	{
		if (InKeyEvent.GetKey() == EKeys::SpaceBar && Owner.IsValid() && Owner->IsSpeechHeld())
		{
			Owner->SpeechKey(false);
			return true;
		}
		return false;
	}
	virtual const TCHAR* GetDebugName() const override { return TEXT("LeopardF12"); }
	// a text box (or a number box being typed in) has the keyboard: Space is a space there
	static bool TypingInMenu()
	{
		if (!FSlateApplication::IsInitialized()) return false;
		const TSharedPtr<SWidget> F = FSlateApplication::Get().GetKeyboardFocusedWidget();
		return F.IsValid() && F->GetType().ToString().Contains(TEXT("EditableText"));
	}
private:
	TWeakObjectPtr<ULeopardToolsSubsystem> Owner;
};

// Remembers the game view's state (ULocalPlayer keeps it private) so we can read its exposure.
class FLeopardViewExt : public FSceneViewExtensionBase
{
public:
	FLeopardViewExt(const FAutoRegister& AutoReg) : FSceneViewExtensionBase(AutoReg) {}
	virtual void SetupViewFamily(FSceneViewFamily&) override {}
	virtual void SetupView(FSceneViewFamily&, FSceneView& View) override { if (View.State) { State = View.State; } }
	virtual void BeginRenderViewFamily(FSceneViewFamily&) override {}
	FSceneViewStateInterface* State = nullptr;
};

// ---------------------------------------------------------------- lifecycle
bool ULeopardToolsSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void ULeopardToolsSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);
	LoadSettings();
	TestBegin();
	LoadLastAlert();
if (!ViewExt.IsValid())
	{
		ViewExt = FSceneViewExtensions::NewExtension<FLeopardViewExt>();
	}
	if (FSlateApplication::IsInitialized() && !KeyProcessor.IsValid())
	{
		KeyProcessor = MakeShared<FLeopardF12Processor>(this);
		FSlateApplication::Get().RegisterInputPreProcessor(KeyProcessor);
	}
	// The level Blueprint runs "t.maxfps" etc. in its BeginPlay; apply ours after it.
	InWorld.GetTimerManager().SetTimer(ApplyTimer, FTimerDelegate::CreateUObject(this, &ULeopardToolsSubsystem::ApplySettings), 2.0f, false);
}
void ULeopardToolsSubsystem::Deinitialize()
{
	UnhookTwitch();
	SpeechStopHelper();
	ShutdownClock();
	CloseMenu();
	if (KeyProcessor.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().UnregisterInputPreProcessor(KeyProcessor);
	}
	KeyProcessor.Reset();
	ViewExt.Reset();
	Super::Deinitialize();
}

// ---------------------------------------------------------------- settings
void ULeopardToolsSubsystem::LoadSettings()
{
	FLeopardAlertSettings& S = Settings;
	const FString& Ini = GGameUserSettingsIni;
	GConfig->GetBool(GSection, TEXT("Transparent"), S.bTransparent, Ini);
	GConfig->GetBool(GSection, TEXT("FlipAlpha"), S.bFlipAlpha, Ini);
	GConfig->GetBool(GSection, TEXT("GlowAlpha"), S.bGlowAlpha, Ini);
	GConfig->GetFloat(GSection, TEXT("Brightness"), S.Brightness, Ini);
	bHaveBias = GConfig->GetFloat(GSection, TEXT("ExposureBias"), ExposureBias, Ini);
	GConfig->GetBool(GSection, TEXT("BounceLight"), S.bBounceLight, Ini);
	GConfig->GetBool(GSection, TEXT("Reflections"), S.bReflections, Ini);
	GConfig->GetBool(GSection, TEXT("MotionBlur"), S.bMotionBlur, Ini);
	GConfig->GetFloat(GSection, TEXT("Bloom"), S.Bloom, Ini);
	GConfig->GetInt(GSection, TEXT("MaxFps"), S.MaxFps, Ini);
	GConfig->GetFloat(GSection, TEXT("GhostX"), S.GhostX, Ini);
	GConfig->GetFloat(GSection, TEXT("GhostZ"), S.GhostZ, Ini);
	GConfig->GetBool(GSection, TEXT("GhostFloat"), S.bGhostFloat, Ini);
	GConfig->GetBool(GSection, TEXT("FitSign"), S.bFitSign, Ini);
	GConfig->GetBool(GSection, TEXT("TextFX"), S.bTextFX, Ini);
	GConfig->GetFloat(GSection, TEXT("NeonGlow"), S.NeonGlow, Ini);
	GConfig->GetBool(GSection, TEXT("Sparkles"), S.bSparkles, Ini);
	GConfig->GetBool(GSection, TEXT("Confetti"), S.bConfetti, Ini);
	GConfig->GetFloat(GSection, TEXT("LightStrength"), S.LightStrength, Ini);
	GConfig->GetBool(GSection, TEXT("SmoothPoses"), S.bSmoothPoses, Ini);
	GConfig->GetBool(GSection, TEXT("IdleVariety"), S.bIdleVariety, Ini);
	GConfig->GetBool(GSection, TEXT("EndWithSound"), S.bEndWithSound, Ini);
	GConfig->GetFloat(GSection, TEXT("IdleSpeed"), S.IdleSpeed, Ini);
	GConfig->GetBool(GSection, TEXT("SantaHat"), S.bSantaHat, Ini);
	GConfig->GetBool(GSection, TEXT("XmasOutfit"), S.bXmasOutfit, Ini);
	GConfig->GetBool(GSection, TEXT("NeonFrame"), S.bNeonFrame, Ini);
	GConfig->GetFloat(GSection, TEXT("SignGlow"), S.SignGlow, Ini);
	GConfig->GetFloat(GSection, TEXT("SignGlowSize"), S.SignGlowSize, Ini);
	GConfig->GetFloat(GSection, TEXT("SignTube"), S.SignTube, Ini);
	GConfig->GetFloat(GSection, TEXT("HandInset"), S.HandInset, Ini);
	GConfig->GetBool(GSection, TEXT("SpeechSign"), S.bSpeechSign, Ini);
	GConfig->GetFloat(GSection, TEXT("SpeechSeconds"), S.SpeechSeconds, Ini);
	S.SpeechSeconds = FMath::Clamp(S.SpeechSeconds, 2.f, 15.f);
	GConfig->GetBool(GSection, TEXT("AfkAuto"), S.bAfkAuto, Ini);
	GConfig->GetFloat(GSection, TEXT("AfkSeconds"), S.AfkSeconds, Ini);
	GConfig->GetBool(GSection, TEXT("AfkVoice"), S.bAfkVoice, Ini);
	GConfig->GetFloat(GSection, TEXT("AfkVoiceVolume"), S.AfkVoiceVolume, Ini);
	GConfig->GetBool(GSection, TEXT("AfkLid"), S.bAfkLid, Ini);
	S.AfkSeconds = FMath::Clamp(S.AfkSeconds, 10.f, 600.f);
	S.AfkVoiceVolume = FMath::Clamp(S.AfkVoiceVolume, 0.f, 2.f);
	S.IdleSpeed = FMath::Clamp(S.IdleSpeed, 0.3f, 1.f);
	GConfig->GetString(GSection, TEXT("TestName"), S.TestName, Ini);
	GConfig->GetInt(GSection, TEXT("Tier"), S.Tier, Ini);
	GConfig->GetInt(GSection, TEXT("Months"), S.Months, Ini);
	GConfig->GetInt(GSection, TEXT("GiftCount"), S.GiftCount, Ini);
	GConfig->GetInt(GSection, TEXT("Bits"), S.Bits, Ini);
}

void ULeopardToolsSubsystem::SaveSettings()
{
	const FLeopardAlertSettings& S = Settings;
	const FString& Ini = GGameUserSettingsIni;
	GConfig->SetBool(GSection, TEXT("Transparent"), S.bTransparent, Ini);
	GConfig->SetBool(GSection, TEXT("FlipAlpha"), S.bFlipAlpha, Ini);
	GConfig->SetBool(GSection, TEXT("GlowAlpha"), S.bGlowAlpha, Ini);
	GConfig->SetFloat(GSection, TEXT("Brightness"), S.Brightness, Ini);
	if (bHaveBias) { GConfig->SetFloat(GSection, TEXT("ExposureBias"), ExposureBias, Ini); }
	GConfig->SetBool(GSection, TEXT("BounceLight"), S.bBounceLight, Ini);
	GConfig->SetBool(GSection, TEXT("Reflections"), S.bReflections, Ini);
	GConfig->SetBool(GSection, TEXT("MotionBlur"), S.bMotionBlur, Ini);
	GConfig->SetFloat(GSection, TEXT("Bloom"), S.Bloom, Ini);
	GConfig->SetInt(GSection, TEXT("MaxFps"), S.MaxFps, Ini);
	GConfig->SetFloat(GSection, TEXT("GhostX"), S.GhostX, Ini);
	GConfig->SetFloat(GSection, TEXT("GhostZ"), S.GhostZ, Ini);
	GConfig->SetBool(GSection, TEXT("GhostFloat"), S.bGhostFloat, Ini);
	GConfig->SetBool(GSection, TEXT("FitSign"), S.bFitSign, Ini);
	GConfig->SetBool(GSection, TEXT("TextFX"), S.bTextFX, Ini);
	GConfig->SetFloat(GSection, TEXT("NeonGlow"), S.NeonGlow, Ini);
	GConfig->SetBool(GSection, TEXT("Sparkles"), S.bSparkles, Ini);
	GConfig->SetBool(GSection, TEXT("Confetti"), S.bConfetti, Ini);
	GConfig->SetFloat(GSection, TEXT("LightStrength"), S.LightStrength, Ini);
	GConfig->SetBool(GSection, TEXT("SmoothPoses"), S.bSmoothPoses, Ini);
	GConfig->SetBool(GSection, TEXT("IdleVariety"), S.bIdleVariety, Ini);
	GConfig->SetBool(GSection, TEXT("EndWithSound"), S.bEndWithSound, Ini);
	GConfig->SetFloat(GSection, TEXT("IdleSpeed"), S.IdleSpeed, Ini);
	GConfig->SetBool(GSection, TEXT("SantaHat"), S.bSantaHat, Ini);
	GConfig->SetBool(GSection, TEXT("XmasOutfit"), S.bXmasOutfit, Ini);
	GConfig->SetBool(GSection, TEXT("NeonFrame"), S.bNeonFrame, Ini);
	GConfig->SetFloat(GSection, TEXT("SignGlow"), S.SignGlow, Ini);
	GConfig->SetFloat(GSection, TEXT("SignGlowSize"), S.SignGlowSize, Ini);
	GConfig->SetFloat(GSection, TEXT("SignTube"), S.SignTube, Ini);
	GConfig->SetFloat(GSection, TEXT("HandInset"), S.HandInset, Ini);
	GConfig->SetBool(GSection, TEXT("SpeechSign"), S.bSpeechSign, Ini);
	GConfig->SetFloat(GSection, TEXT("SpeechSeconds"), S.SpeechSeconds, Ini);
	GConfig->SetBool(GSection, TEXT("AfkAuto"), S.bAfkAuto, Ini);
	GConfig->SetFloat(GSection, TEXT("AfkSeconds"), S.AfkSeconds, Ini);
	GConfig->SetBool(GSection, TEXT("AfkVoice"), S.bAfkVoice, Ini);
	GConfig->SetFloat(GSection, TEXT("AfkVoiceVolume"), S.AfkVoiceVolume, Ini);
	GConfig->SetBool(GSection, TEXT("AfkLid"), S.bAfkLid, Ini);
	GConfig->SetString(GSection, TEXT("TestName"), *S.TestName, Ini);
	GConfig->SetInt(GSection, TEXT("Tier"), S.Tier, Ini);
	GConfig->SetInt(GSection, TEXT("Months"), S.Months, Ini);
	GConfig->SetInt(GSection, TEXT("GiftCount"), S.GiftCount, Ini);
	GConfig->SetInt(GSection, TEXT("Bits"), S.Bits, Ini);
	GConfig->Flush(false, Ini);
}

void ULeopardToolsSubsystem::ResetSettings()
{
	const FString Name = Settings.TestName;
	Settings = FLeopardAlertSettings();
	Settings.TestName = Name;
	ApplySettings();
	LastAction = TEXT("Settings reset to defaults");
}

void ULeopardToolsSubsystem::ApplySettings()
{
	UWorld* World = GetWorld();
	if (!World) return;
	const FLeopardAlertSettings& S = Settings;

	// Transparent needs the exposure measured once (with the green showing) before the green can go.
	if (S.bTransparent && !bHaveBias && !bCalibrating)
	{
		StartCalibration();
		return;
	}
	const bool bShowTransparent = S.bTransparent && !bCalibrating;

	// green backdrop on/off
	for (TActorIterator<AStaticMeshActor> It(World); It; ++It)
	{
		UStaticMeshComponent* Mesh = It->GetStaticMeshComponent();
		UMaterialInterface* Mat = Mesh ? Mesh->GetMaterial(0) : nullptr;
		if (Mat && Mat->GetName().Contains(TEXT("Greenscreen")))
		{
			It->SetActorHiddenInGame(bShowTransparent);
		}
	}

	// camera post-process
	for (TActorIterator<ACineCameraActor> It(World); It; ++It)
	{
		UCineCameraComponent* Cam = It->GetCineCameraComponent();
		if (!Cam) continue;
		FPostProcessSettings& PP = Cam->PostProcessSettings;

		// exposure: Artdeck's auto exposure normally; locked (manual) while transparent or measuring
		if (!bHaveOriginalPP)
		{
			bHaveOriginalPP = true;
			OrigOverrideMethod = PP.bOverride_AutoExposureMethod;
			OrigOverrideBias = PP.bOverride_AutoExposureBias;
			OrigOverridePhys = PP.bOverride_AutoExposureApplyPhysicalCameraExposure;
			OrigMethod = (uint8)PP.AutoExposureMethod;
			OrigBias = PP.AutoExposureBias;
			OrigPhys = PP.AutoExposureApplyPhysicalCameraExposure;
		}
		const bool bMeasuringManual = bCalibrating && CalStep == 1;
		if (bShowTransparent || bMeasuringManual)
		{
			PP.bOverride_AutoExposureMethod = true;
			PP.AutoExposureMethod = AEM_Manual;
			PP.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
			PP.AutoExposureApplyPhysicalCameraExposure = 0;
			PP.bOverride_AutoExposureBias = true;
			PP.AutoExposureBias = bMeasuringManual ? 0.f : ExposureBias + FMath::Clamp(S.Brightness, -4.f, 4.f);
		}
		else
		{
			PP.bOverride_AutoExposureMethod = OrigOverrideMethod;
			PP.AutoExposureMethod = (EAutoExposureMethod)OrigMethod;
			PP.bOverride_AutoExposureApplyPhysicalCameraExposure = OrigOverridePhys;
			PP.AutoExposureApplyPhysicalCameraExposure = OrigPhys;
			PP.bOverride_AutoExposureBias = OrigOverrideBias;
			PP.AutoExposureBias = OrigBias;
		}

		// alpha flip material (weight 0 = off)
		for (FWeightedBlendable& WB : PP.WeightedBlendables.Array)
		{
			if (WB.Object && WB.Object->GetName().Contains(TEXT("LeopardAlphaFlip")))
			{
				WB.Weight = (bShowTransparent && S.bFlipAlpha) ? 1.f : 0.f;
				// his report Nov 30: glow over the transparent background was invisible in OBS -> the material now
				// counts glow brightness as coverage (GlowAlpha 1); the F12 switch sets 0 = the old output
				UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(WB.Object);
				if (!MID)
				{
					if (UMaterialInterface* Base = Cast<UMaterialInterface>(WB.Object))
					{
						MID = UMaterialInstanceDynamic::Create(Base, Cam);
						WB.Object = MID;
					}
				}
				if (MID)
				{
					const float Want = S.bGlowAlpha ? 1.f : 0.f;
					float Have = -1.f;
					MID->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("GlowAlpha")), Have);
					if (Have != Want) MID->SetScalarParameterValue(TEXT("GlowAlpha"), Want);
				}
			}
		}

		PP.bOverride_DynamicGlobalIlluminationMethod = true;
		PP.DynamicGlobalIlluminationMethod = S.bBounceLight ? EDynamicGlobalIlluminationMethod::Lumen : EDynamicGlobalIlluminationMethod::None;
		PP.bOverride_ReflectionMethod = true;
		PP.ReflectionMethod = S.bReflections ? EReflectionMethod::Lumen : EReflectionMethod::None;
		PP.bOverride_MotionBlurAmount = true;
		PP.MotionBlurAmount = S.bMotionBlur ? 0.5f : 0.0f;
		PP.bOverride_BloomIntensity = true;
		PP.BloomIntensity = FMath::Clamp(S.Bloom, 0.0f, 8.0f);   // FxTick raises it (bright pixels only) during alerts
	}

	if (IConsoleVariable* Fps = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
	{
		Fps->Set((float)FMath::Clamp(S.MaxFps, 10, 240), ECVF_SetByConsole);
	}
	FreeMouse();
	if (!bTest) SaveSettings();   // test runs never change his saved settings
}

// ---------------------------------------------------------------- exposure calibration
float ULeopardToolsSubsystem::ReadExposure() const
{
	const FLeopardViewExt* Ext = static_cast<const FLeopardViewExt*>(ViewExt.Get());
	return (Ext && Ext->State) ? Ext->State->GetLastEyeAdaptationExposure() : 0.f;
}

void ULeopardToolsSubsystem::StartCalibration()
{
	UWorld* World = GetWorld();
	if (!World || bCalibrating) return;
	bCalibrating = true;
	CalStep = 0; CalTicks = 0; CalStable = 0; CalLast = 0.f;
	LastAction = TEXT("Measuring brightness with the green backdrop (a few seconds)...");
	ApplySettings();   // green visible, Artdeck's auto exposure
	World->GetTimerManager().SetTimer(CalTimer, FTimerDelegate::CreateUObject(this, &ULeopardToolsSubsystem::CalibrateTick), 0.25f, true);
}

void ULeopardToolsSubsystem::CalibrateTick()
{
	UWorld* World = GetWorld();
	if (!World) return;
	const float E = ReadExposure();
	++CalTicks;
	if (CalStep == 0)
	{
		CalStable = (E > 0.f && CalLast > 0.f && FMath::Abs(E - CalLast) <= 0.005f * E) ? CalStable + 1 : 0;
		CalLast = E;
		if (CalStable >= 8 || CalTicks >= 60)   // settled for 2 s, or give up after 15 s
		{
			GreenExposure = E;
			CalStep = 1; CalTicks = 0;
			ApplySettings();   // manual exposure, bias 0
		}
		return;
	}
	if (CalTicks < 4) return;   // let a few frames render at bias 0
	World->GetTimerManager().ClearTimer(CalTimer);
	ExposureBias = (GreenExposure > 0.f && E > 0.f) ? FMath::Log2(GreenExposure / E) : 0.f;
	bHaveBias = true;
	bCalibrating = false;
	CalStep = 0;
	ApplySettings();
	LastAction = (GreenExposure > 0.f && E > 0.f)
		? FString::Printf(TEXT("Brightness locked (bias %.2f)"), ExposureBias)
		: TEXT("Couldn't read the exposure; using bias 0 (adjust Brightness)");
}

// ---------------------------------------------------------------- test alerts (through the alert's own Twitch handlers)
static FTwitchMessageAuthor MakeAuthor(const FString& Name)
{
	FTwitchMessageAuthor A;
	A.DisplayName = Name;
	A.Name = Name.ToLower();
	A.UserId = TEXT("0");
	return A;
}

// Calls a level Blueprint event, filling its parameters by type/name. Returns false if the event isn't there.
static bool CallLevelEvent(UWorld* World, const TCHAR* EventName, TFunctionRef<void(FProperty*, void*)> Fill)
{
	ALevelScriptActor* LSA = World ? World->GetLevelScriptActor() : nullptr;
	UFunction* Fn = LSA ? LSA->FindFunction(FName(EventName)) : nullptr;
	if (!Fn) return false;
	uint8* Buffer = (uint8*)FMemory_Alloca(FMath::Max<int32>(Fn->ParmsSize, 1));
	FMemory::Memzero(Buffer, Fn->ParmsSize);
	Fn->InitializeStruct(Buffer);
	for (TFieldIterator<FProperty> It(Fn); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
	{
		Fill(*It, It->ContainerPtrToValuePtr<void>(Buffer));
	}
	LSA->ProcessEvent(Fn, Buffer);
	Fn->DestroyStruct(Buffer);
	return true;
}

// TwiWorks doesn't export StaticStruct(), so match the parameter's struct by name.
template <typename T> struct TTwName;
template <> struct TTwName<FTwitchSubscription>  { static FName Get() { return TEXT("TwitchSubscription"); } };
template <> struct TTwName<FTwitchCheer>         { static FName Get() { return TEXT("TwitchCheer"); } };
template <> struct TTwName<FTwitchMessageAuthor> { static FName Get() { return TEXT("TwitchMessageAuthor"); } };

template <typename T>
static void FillStruct(FProperty* Prop, void* Value, const T& Data)
{
	if (FStructProperty* SP = CastField<FStructProperty>(Prop))
	{
		if (SP->Struct && SP->Struct->GetFName() == TTwName<T>::Get() && SP->Struct->GetStructureSize() == sizeof(T))
		{
			SP->Struct->CopyScriptStruct(Value, &Data);
		}
	}
}

static ETwitchSubscriptionType TierToType(int32 Tier)
{
	switch (Tier)
	{
	case 0: return ETwitchSubscriptionType::TST_PRIME;
	case 2: return ETwitchSubscriptionType::TST_Second;
	case 3: return ETwitchSubscriptionType::TST_Third;
	default: return ETwitchSubscriptionType::TST_First;
	}
}

void ULeopardToolsSubsystem::SendSub(bool bResub)
{
	FTwitchSubscription Sub;
	Sub.Author = MakeAuthor(Settings.TestName);
	NoteName(Settings.TestName);
	Sub.bWasNewSub = !bResub;
	Sub.bWasResub = bResub;
	Sub.NumMonthsSubscribed = bResub ? FMath::Max(2, Settings.Months) : 1;
	Sub.SubscriptionType = TierToType(Settings.Tier);
	const bool bOk = CallLevelEvent(GetWorld(), TEXT("OnSub"), [&](FProperty* P, void* V) { FillStruct(P, V, Sub); });
	LastAction = bOk ? FString::Printf(TEXT("Sent %s from %s"), bResub ? *FString::Printf(TEXT("resub (%d months)"), Sub.NumMonthsSubscribed) : TEXT("new sub"), *Settings.TestName)
	                 : TEXT("OnSub event not found");
}

void ULeopardToolsSubsystem::SendGift(bool bBomb)
{
	FTwitchSubscription Sub;
	Sub.Author = MakeAuthor(Settings.TestName);
	NoteName(Settings.TestName);
	Sub.bWasGift = true;
	Sub.NumMonthsSubscribed = 1;
	Sub.SubscriptionType = TierToType(FMath::Max(1, Settings.Tier));
	Sub.SubGiftSize = bBomb ? FMath::Max(2, Settings.GiftCount) : -1;  // TwiWorks: -1 = a single gifted sub
	Sub.GiftRecipientUsername = bBomb ? FString() : TEXT("LuckyViewer");
	// Artdeck skips the next single gift from someone who just gift-bombed (Twitch sends those one by one after the
	// bomb). A test gift from the menu should always show, so TrackAlerts lifts that skip for it.
	if (!bBomb) NoteMenuGift();
	const bool bOk = CallLevelEvent(GetWorld(), TEXT("OnSub"), [&](FProperty* P, void* V) { FillStruct(P, V, Sub); });
	LastAction = bOk ? (bBomb ? FString::Printf(TEXT("Sent gift bomb x%d from %s"), Sub.SubGiftSize, *Settings.TestName)
	                          : FString::Printf(TEXT("Sent 1 gifted sub from %s"), *Settings.TestName))
	                 : TEXT("OnSub event not found");
}

void ULeopardToolsSubsystem::PassSub(const FTwitchSubscription& Sub)
{
	if (OrigSubDelegate.IsBound()) { OrigSubDelegate.Execute(Sub); return; }   // live: Artdeck's own handler, unchanged
	CallLevelEvent(GetWorld(), TEXT("OnSub"), [&](FProperty* P, void* V) { FillStruct(P, V, Sub); });   // test runs (no Twitch login)
}

void ULeopardToolsSubsystem::SendCheer()
{
	FTwitchCheer Cheer;
	Cheer.Message.Author = MakeAuthor(Settings.TestName);
	NoteName(Settings.TestName);
	Cheer.Message.MessageBody = FString::Printf(TEXT("Cheer%d test"), Settings.Bits);
	Cheer.Bits = FMath::Max(1, Settings.Bits);
	const bool bOk = CallLevelEvent(GetWorld(), TEXT("OnCheer"), [&](FProperty* P, void* V) { FillStruct(P, V, Cheer); });
	LastAction = bOk ? FString::Printf(TEXT("Sent cheer of %d bits from %s"), Cheer.Bits, *Settings.TestName) : TEXT("OnCheer event not found");
}

void ULeopardToolsSubsystem::QuickSub(int32 Tier)
{
	const int32 Old = Settings.Tier;
	Settings.Tier = Tier;
	SendSub(false);
	Settings.Tier = Old;
}

void ULeopardToolsSubsystem::QuickGift(int32 Count)
{
	const int32 Old = Settings.GiftCount;
	Settings.GiftCount = Count;
	SendGift(true);
	Settings.GiftCount = Old;
}

void ULeopardToolsSubsystem::QuickCheer(int32 Bits)
{
	const int32 Old = Settings.Bits;
	Settings.Bits = Bits;
	SendCheer();
	Settings.Bits = Old;
}

void ULeopardToolsSubsystem::QueueTest()
{
	SendSub(false);
	SendGift(true);
	SendCheer();
	LastAction = TEXT("Queued 3 alerts: new sub, gift bomb, cheer (should play one after another)");
}

void ULeopardToolsSubsystem::CallCommandEvent(const TCHAR* EventName)
{
	// Artdeck's test commands only run when the sender's name contains the level's "Channel Name"
	// (so only the broadcaster can fire them from chat). Send them as the channel.
	FString Channel;
	if (ALevelScriptActor* LSA = GetWorld() ? GetWorld()->GetLevelScriptActor() : nullptr)
	{
		if (FStrProperty* Prop = FindFProperty<FStrProperty>(LSA->GetClass(), TEXT("Channel Name")))
		{
			Channel = Prop->GetPropertyValue_InContainer(LSA);
		}
	}
	const FString SenderName = Channel.IsEmpty() ? Settings.TestName : Channel;
	const FTwitchMessageAuthor Author = MakeAuthor(SenderName);
	const bool bOk = CallLevelEvent(GetWorld(), EventName, [&](FProperty* P, void* V)
	{
		if (FStrProperty* Str = CastField<FStrProperty>(P)) { Str->SetPropertyValue(V, FString()); }
		else { FillStruct(P, V, Author); }
	});
	LastAction = bOk ? FString::Printf(TEXT("Ran %s as %s"), EventName, *SenderName) : FString::Printf(TEXT("%s not found"), EventName);
}

void ULeopardToolsSubsystem::CallNoArgEvent(const TCHAR* EventName)
{
	const bool bOk = CallLevelEvent(GetWorld(), EventName, [](FProperty*, void*) {});
	LastAction = bOk ? FString::Printf(TEXT("Ran %s"), EventName) : FString::Printf(TEXT("%s not found"), EventName);
}

// ---------------------------------------------------------------- menu
void ULeopardToolsSubsystem::ToggleMenu()
{
	if (IsMenuOpen()) CloseMenu(); else OpenMenu();
}

void ULeopardToolsSubsystem::OpenMenu()
{
	UWorld* World = GetWorld();
	UGameViewportClient* VP = World ? World->GetGameViewport() : nullptr;
	if (!VP || MenuWidget.IsValid()) return;
	MenuWidget = BuildMenu();
	MenuContainer = SNew(SWeakWidget).PossiblyNullContent(MenuWidget);
	VP->AddViewportWidgetContent(MenuContainer.ToSharedRef(), 1000);
	if (APlayerController* PC = World->GetFirstPlayerController())
	{
		PC->SetShowMouseCursor(true);
		FInputModeGameAndUI Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		Mode.SetHideCursorDuringCapture(false);
		PC->SetInputMode(Mode);
	}
}

void ULeopardToolsSubsystem::CloseMenu()
{
	if (!MenuWidget.IsValid()) return;
	UWorld* World = GetWorld();
	if (UGameViewportClient* VP = World ? World->GetGameViewport() : nullptr)
	{
		VP->RemoveViewportWidgetContent(MenuContainer.ToSharedRef());
	}
	MenuContainer.Reset();
	MenuWidget.Reset();
	FreeMouse();   // his ask Dec 3: was "game only" = mouse locked in the window until Alt+Tab
}

// his ask Dec 3: the mouse moves in and out of the app's window freely (F12 menu open or not)
void ULeopardToolsSubsystem::FreeMouse()
{
	if (IsMenuOpen()) return;   // the menu sets its own (also free) mode
	UWorld* World = GetWorld();
	UGameViewportClient* VP = World ? World->GetGameViewport() : nullptr;
	if (APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr)
	{
		PC->SetShowMouseCursor(true);
		FInputModeGameAndUI Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		Mode.SetHideCursorDuringCapture(false);
		PC->SetInputMode(Mode);
	}
	if (VP)
	{
		VP->SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
		VP->SetMouseLockMode(EMouseLockMode::DoNotLock);
		VP->SetHideCursorDuringCapture(false);
	}
	if (FSlateApplication::IsInitialized()) FSlateApplication::Get().SetAllUserFocusToGameViewport();
}

TSharedRef<SWidget> ULeopardToolsSubsystem::BuildMenu()
{
	TWeakObjectPtr<ULeopardToolsSubsystem> WeakThis(this);
	auto Font = [](int32 Size, bool bBold = false) { return FCoreStyle::GetDefaultFontStyle(bBold ? "Bold" : "Regular", Size); };

	auto Heading = [&](const FString& Text)
	{
		return SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(13, true)).ColorAndOpacity(FLinearColor(1.f, 0.75f, 0.2f));
	};
	auto Button = [WeakThis, Font](const FString& Label, TFunction<void(ULeopardToolsSubsystem*)> Action)
	{
		return SNew(SBox).Padding(3).MinDesiredWidth(120)
		[
			SNew(SButton)
			.HAlign(HAlign_Center)
			.OnClicked_Lambda([WeakThis, Action]() { if (WeakThis.IsValid()) { Action(WeakThis.Get()); } return FReply::Handled(); })
			[ SNew(STextBlock).Text(FText::FromString(Label)).Font(Font(11, true)) ]
		];
	};
	auto Toggle = [WeakThis, Font](const FString& Label, bool FLeopardAlertSettings::* Field)
	{
		return SNew(SBox).Padding(FMargin(0, 3))
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([WeakThis, Field]() { return WeakThis.IsValid() && (WeakThis->Settings.*Field) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([WeakThis, Field](ECheckBoxState St) { if (WeakThis.IsValid()) { WeakThis->Settings.*Field = (St == ECheckBoxState::Checked); WeakThis->ApplySettings(); } })
			[ SNew(STextBlock).Text(FText::FromString(Label)).Font(Font(11)) ]
		];
	};
	// his ask Nov 30 (3): real sliders (drag), value shown beside them, saved when let go
	auto Slider = [WeakThis, Font](const FString& Label, float FLeopardAlertSettings::* Field, float Min, float Max, float Step)
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[ SNew(SBox).WidthOverride(230) [ SNew(STextBlock).Text(FText::FromString(Label)).Font(Font(11)) ] ]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(200)
				[
					SNew(SSlider).MinValue(Min).MaxValue(Max).StepSize(Step)
					.Value_Lambda([WeakThis, Field]() { return WeakThis.IsValid() ? WeakThis->Settings.*Field : 0.f; })
					.OnValueChanged_Lambda([WeakThis, Field](float V) { if (WeakThis.IsValid()) { WeakThis->Settings.*Field = V; } })
					.OnMouseCaptureEnd_Lambda([WeakThis]() { if (WeakThis.IsValid()) { WeakThis->SaveSettings(); } })
					.OnControllerCaptureEnd_Lambda([WeakThis]() { if (WeakThis.IsValid()) { WeakThis->SaveSettings(); } })
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 0, 0)
			[ SNew(STextBlock).Font(Font(11)).Text_Lambda([WeakThis, Field]() { return FText::FromString(FString::Printf(TEXT("%.2f"), WeakThis.IsValid() ? WeakThis->Settings.*Field : 0.f)); }) ];
	};
	auto IntField = [WeakThis, Font](const FString& Label, int32 FLeopardAlertSettings::* Field, int32 Min, int32 Max)
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[ SNew(STextBlock).Text(FText::FromString(Label)).Font(Font(11)) ]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SBox).WidthOverride(110)
				[
					SNew(SSpinBox<int32>).MinValue(Min).MaxValue(Max).MinSliderValue(Min).MaxSliderValue(FMath::Min(Max, 10000))
					.Value_Lambda([WeakThis, Field]() { return WeakThis.IsValid() ? WeakThis->Settings.*Field : 0; })
					.OnValueChanged_Lambda([WeakThis, Field](int32 V) { if (WeakThis.IsValid()) { WeakThis->Settings.*Field = V; } })
					.OnValueCommitted_Lambda([WeakThis, Field](int32 V, ETextCommit::Type) { if (WeakThis.IsValid()) { WeakThis->Settings.*Field = V; WeakThis->SaveSettings(); } })
				]
			];
	};
	auto TierButton = [WeakThis, Font](const FString& Label, int32 Tier)
	{
		return SNew(SBox).Padding(2)
		[
			SNew(SCheckBox).Style(FCoreStyle::Get(), "RadioButton")
			.IsChecked_Lambda([WeakThis, Tier]() { return WeakThis.IsValid() && WeakThis->Settings.Tier == Tier ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([WeakThis, Tier](ECheckBoxState) { if (WeakThis.IsValid()) { WeakThis->Settings.Tier = Tier; WeakThis->SaveSettings(); } })
			[ SNew(STextBlock).Text(FText::FromString(Label)).Font(Font(11)) ]
		];
	};
	auto FpsButton = [WeakThis, Font](int32 Fps)
	{
		return SNew(SBox).Padding(2)
		[
			SNew(SCheckBox).Style(FCoreStyle::Get(), "RadioButton")
			.IsChecked_Lambda([WeakThis, Fps]() { return WeakThis.IsValid() && WeakThis->Settings.MaxFps == Fps ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([WeakThis, Fps](ECheckBoxState) { if (WeakThis.IsValid()) { WeakThis->Settings.MaxFps = Fps; WeakThis->ApplySettings(); } })
			[ SNew(STextBlock).Text(FText::FromString(FString::Printf(TEXT("%d fps"), Fps))).Font(Font(11)) ]
		];
	};

	return SNew(SBox)
		.HAlign(HAlign_Left).VAlign(VAlign_Top).Padding(20)
		[
			SNew(SBorder)
			.BorderImage(FCoreStyle::Get().GetBrush("GenericWhiteBox"))
			.BorderBackgroundColor(FLinearColor(0.02f, 0.02f, 0.03f, 0.92f))
			.Padding(16)
			[
				SNew(SBox).WidthOverride(560).MaxDesiredHeight(1000)
				[
					SNew(SScrollBox)
					+ SScrollBox::Slot()
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 10)
						[ SNew(STextBlock).Text(LOCTEXT("Title", "LEOPARD ALERT MENU  (F12 to close)")).Font(Font(16, true)) ]

						// ---- test alerts
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4) [ Heading(TEXT("Test alerts")) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("Name", "Test name")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().FillWidth(1.f)
							[
								SNew(SEditableTextBox)
								.Text_Lambda([WeakThis]() { return FText::FromString(WeakThis.IsValid() ? WeakThis->Settings.TestName : FString()); })
								.OnTextCommitted_Lambda([WeakThis](const FText& T, ETextCommit::Type) { if (WeakThis.IsValid()) { WeakThis->Settings.TestName = T.ToString().TrimStartAndEnd(); if (WeakThis->Settings.TestName.IsEmpty()) WeakThis->Settings.TestName = TEXT("TestViewer"); WeakThis->SaveSettings(); } })
							]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("Tier", "Sub tier")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().AutoWidth() [ TierButton(TEXT("Prime"), 0) ]
							+ SHorizontalBox::Slot().AutoWidth() [ TierButton(TEXT("Tier 1"), 1) ]
							+ SHorizontalBox::Slot().AutoWidth() [ TierButton(TEXT("Tier 2"), 2) ]
							+ SHorizontalBox::Slot().AutoWidth() [ TierButton(TEXT("Tier 3"), 3) ]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 16, 0) [ IntField(TEXT("Months"), &FLeopardAlertSettings::Months, 2, 120) ]
							+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 16, 0) [ IntField(TEXT("Gifts"), &FLeopardAlertSettings::GiftCount, 2, 100) ]
							+ SHorizontalBox::Slot().AutoWidth() [ IntField(TEXT("Bits"), &FLeopardAlertSettings::Bits, 1, 100000) ]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SWrapBox).UseAllottedSize(true)
							+ SWrapBox::Slot() [ Button(TEXT("New sub"), [](ULeopardToolsSubsystem* S) { S->SendSub(false); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Resub"), [](ULeopardToolsSubsystem* S) { S->SendSub(true); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Gift 1 sub"), [](ULeopardToolsSubsystem* S) { S->SendGift(false); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Gift bomb"), [](ULeopardToolsSubsystem* S) { S->SendGift(true); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Cheer"), [](ULeopardToolsSubsystem* S) { S->SendCheer(); }) ]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth() [ Button(TEXT("Replay latest alert (F11)"), [](ULeopardToolsSubsystem* S) { S->ReplayLast(); }) ]
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 0, 0)
							[ SNew(STextBlock).Font(Font(11)).Text_Lambda([WeakThis]() { return FText::FromString(WeakThis.IsValid() ? WeakThis->ReplayLabel() : FString()); }) ]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 8, 0, 2)
						[ SNew(STextBlock).Text(LOCTEXT("Quick", "Quick tests (use the test name above)")).Font(Font(10)).ColorAndOpacity(FLinearColor(0.7f, 0.7f, 0.7f)) ]
						+ SVerticalBox::Slot().AutoHeight()
						[
							SNew(SWrapBox).UseAllottedSize(true)
							+ SWrapBox::Slot() [ Button(TEXT("Prime sub"), [](ULeopardToolsSubsystem* S) { S->QuickSub(0); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Tier 2 sub"), [](ULeopardToolsSubsystem* S) { S->QuickSub(2); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Tier 3 sub"), [](ULeopardToolsSubsystem* S) { S->QuickSub(3); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Gift bomb x20"), [](ULeopardToolsSubsystem* S) { S->QuickGift(20); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Cheer 100"), [](ULeopardToolsSubsystem* S) { S->QuickCheer(100); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Cheer 1000"), [](ULeopardToolsSubsystem* S) { S->QuickCheer(1000); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Cheer 10000"), [](ULeopardToolsSubsystem* S) { S->QuickCheer(10000); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Queue test (3)"), [](ULeopardToolsSubsystem* S) { S->QueueTest(); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Ads warning (2 min)"), [](ULeopardToolsSubsystem* S) { S->AdsWarn(2, TEXT("menu")); }) ]
						]

						// ---- speech sign (his ask Dec 3)
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 14, 0, 4) [ Heading(TEXT("Speech sign")) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Hold Space (with this window in front) and talk: he holds up your words"), &FLeopardAlertSettings::bSpeechSign) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
						[
							SNew(STextBlock).Font(Font(10)).ColorAndOpacity(FLinearColor(0.7f, 0.85f, 1.f)).AutoWrapText(true)
							.Text_Lambda([WeakThis]() { return FText::FromString(WeakThis.IsValid() ? WeakThis->SpeechStatus() : FString()); })
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 2) [ Slider(TEXT("Seconds per sign"), &FLeopardAlertSettings::SpeechSeconds, 2.f, 15.f, 0.5f) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SWrapBox).UseAllottedSize(true)
							+ SWrapBox::Slot() [ Button(TEXT("Test sign"), [](ULeopardToolsSubsystem* S) { S->SpeechSay(TEXT("Testing the speech sign, hello chat!")); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Put sign down (Esc)"), [](ULeopardToolsSubsystem* S) { S->SpeechCancel(); }) ]
						]

						// ---- AFK mode (his ask Dec 6)
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 14, 0, 4) [ Heading(TEXT("AFK mode (F9)")) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
						[
							SNew(STextBlock).Font(Font(11)).ColorAndOpacity(FLinearColor(1.f, 0.75f, 0.35f)).AutoWrapText(true)
							.Text_Lambda([WeakThis]() { return FText::FromString(WeakThis.IsValid() ? WeakThis->AfkStatus() : FString()); })
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SWrapBox).UseAllottedSize(true)
							+ SWrapBox::Slot() [ Button(TEXT("AFK on / off (F9)"), [](ULeopardToolsSubsystem* S) { S->AfkSet(!S->IsAfk(), TEXT("menu")); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Test AFK voice"), [](ULeopardToolsSubsystem* S) { S->VoiceTest(); }) ]
						]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Turn AFK on by itself when the camera doesn't see you (off again when it does)"), &FLeopardAlertSettings::bAfkAuto) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 2) [ Slider(TEXT("Seconds off camera before AFK"), &FLeopardAlertSettings::AfkSeconds, 10.f, 300.f, 5.f) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("While AFK, alerts speak in your voice (resubs read their message)"), &FLeopardAlertSettings::bAfkVoice) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 2) [ Slider(TEXT("AFK voice volume"), &FLeopardAlertSettings::AfkVoiceVolume, 0.f, 2.f, 0.05f) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Case lid says AFK between alerts"), &FLeopardAlertSettings::bAfkLid) ]

						// ---- settings
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 14, 0, 4) [ Heading(TEXT("Settings (saved automatically)")) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Transparent background (OBS: Game Capture + Allow Transparency)"), &FLeopardAlertSettings::bTransparent) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(20, 0, 0, 0) [ Toggle(TEXT("Flip transparency (untick if the mascot turns see-through)"), &FLeopardAlertSettings::bFlipAlpha) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(20, 0, 0, 0) [ Toggle(TEXT("Glow shows over the transparent background"), &FLeopardAlertSettings::bGlowAlpha) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(20, 4, 0, 4)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("Bright", "Brightness when transparent (0 = same as green)")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().AutoWidth()
							[
								SNew(SBox).WidthOverride(90)
								[
									SNew(SSpinBox<float>).MinValue(-4.f).MaxValue(4.f).Delta(0.1f)
									.Value_Lambda([WeakThis]() { return WeakThis.IsValid() ? WeakThis->Settings.Brightness : 0.f; })
									.OnValueChanged_Lambda([WeakThis](float V) { if (WeakThis.IsValid()) { WeakThis->Settings.Brightness = V; WeakThis->ApplySettings(); } })
								]
							]
							+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0, 0, 0)
							[ Button(TEXT("Re-measure"), [](ULeopardToolsSubsystem* S) { S->StartCalibration(); }) ]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 2)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("Ghost", "Ghost spot  left/right")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().AutoWidth()
							[
								SNew(SBox).WidthOverride(80)
								[
									SNew(SSpinBox<float>).MinValue(-80.f).MaxValue(85.f).Delta(1.f)
									.Value_Lambda([WeakThis]() { return WeakThis.IsValid() ? WeakThis->Settings.GhostX : 0.f; })
									.OnValueChanged_Lambda([WeakThis](float V) { if (WeakThis.IsValid()) { WeakThis->Settings.GhostX = V; } })
									.OnValueCommitted_Lambda([WeakThis](float V, ETextCommit::Type) { if (WeakThis.IsValid()) { WeakThis->Settings.GhostX = V; WeakThis->SaveSettings(); } })
								]
							]
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(10, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("GhostZ", "up/down")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().AutoWidth()
							[
								SNew(SBox).WidthOverride(80)
								[
									SNew(SSpinBox<float>).MinValue(-20.f).MaxValue(75.f).Delta(1.f)
									.Value_Lambda([WeakThis]() { return WeakThis.IsValid() ? WeakThis->Settings.GhostZ : 0.f; })
									.OnValueChanged_Lambda([WeakThis](float V) { if (WeakThis.IsValid()) { WeakThis->Settings.GhostZ = V; } })
									.OnValueCommitted_Lambda([WeakThis](float V, ETextCommit::Type) { if (WeakThis.IsValid()) { WeakThis->Settings.GhostZ = V; WeakThis->SaveSettings(); } })
								]
							]
							+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0, 0, 0)
							[ Button(TEXT("Ghost hop"), [](ULeopardToolsSubsystem* S) { S->GhostHop(); S->LastAction = TEXT("Ghost hop"); }) ]
						]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Ghost floats gently"), &FLeopardAlertSettings::bGhostFloat) ]

						// ---- alert look (changes 1-4)
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 12, 0, 4) [ Heading(TEXT("Alert look")) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Sign grows to fit the name (long names shrink)"), &FLeopardAlertSettings::bFitSign) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Neon text in tier colours + pop"), &FLeopardAlertSettings::bTextFX) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Sparkles"), &FLeopardAlertSettings::bSparkles) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Confetti"), &FLeopardAlertSettings::bConfetti) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Smooth moves between sitting / sign / sax"), &FLeopardAlertSettings::bSmoothPoses) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Idle variety (now and then a look, a few nods)"), &FLeopardAlertSettings::bIdleVariety) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("End each alert when its sound ends"), &FLeopardAlertSettings::bEndWithSound) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Santa hat"), &FLeopardAlertSettings::bSantaHat) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Christmas outfit (snowflake jacket, Santa boots)"), &FLeopardAlertSettings::bXmasOutfit) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Neon tube sign frame"), &FLeopardAlertSettings::bNeonFrame) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 2) [ Slider(TEXT("Sign neon: glow strength"), &FLeopardAlertSettings::SignGlow, 0.f, 1.5f, 0.05f) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 2) [ Slider(TEXT("Sign neon: glow size"), &FLeopardAlertSettings::SignGlowSize, 0.25f, 1.5f, 0.05f) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 2) [ Slider(TEXT("Sign neon: tube brightness"), &FLeopardAlertSettings::SignTube, 0.5f, 8.f, 0.1f) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 2) [ Slider(TEXT("Hands on sign: corners (0) -> middle"), &FLeopardAlertSettings::HandInset, -0.4f, 3.f, 0.05f) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("Neon", "Neon glow")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().AutoWidth()
							[
								SNew(SBox).WidthOverride(90)
								[
									SNew(SSpinBox<float>).MinValue(0.f).MaxValue(3.f).Delta(0.1f)
									.Value_Lambda([WeakThis]() { return WeakThis.IsValid() ? WeakThis->Settings.NeonGlow : 0.f; })
									.OnValueChanged_Lambda([WeakThis](float V) { if (WeakThis.IsValid()) { WeakThis->Settings.NeonGlow = V; } })
									.OnValueCommitted_Lambda([WeakThis](float V, ETextCommit::Type) { if (WeakThis.IsValid()) { WeakThis->Settings.NeonGlow = V; WeakThis->SaveSettings(); } })
								]
							]
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(16, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("Light", "Alert light")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().AutoWidth()
							[
								SNew(SBox).WidthOverride(90)
								[
									SNew(SSpinBox<float>).MinValue(0.f).MaxValue(3.f).Delta(0.1f)
									.Value_Lambda([WeakThis]() { return WeakThis.IsValid() ? WeakThis->Settings.LightStrength : 0.f; })
									.OnValueChanged_Lambda([WeakThis](float V) { if (WeakThis.IsValid()) { WeakThis->Settings.LightStrength = V; } })
									.OnValueCommitted_Lambda([WeakThis](float V, ETextCommit::Type) { if (WeakThis.IsValid()) { WeakThis->Settings.LightStrength = V; WeakThis->SaveSettings(); } })
								]
							]
							+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0, 0, 0)
							[ Button(TEXT("Preview effects"), [](ULeopardToolsSubsystem* S) { S->PreviewFX(); }) ]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("IdleSpeed", "Idle speed (1 = Artdeck's, lower = calmer)")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().AutoWidth()
							[
								SNew(SBox).WidthOverride(90)
								[
									SNew(SSpinBox<float>).MinValue(0.3f).MaxValue(1.f).Delta(0.05f)
									.Value_Lambda([WeakThis]() { return WeakThis.IsValid() ? WeakThis->Settings.IdleSpeed : 1.f; })
									.OnValueChanged_Lambda([WeakThis](float V) { if (WeakThis.IsValid()) { WeakThis->Settings.IdleSpeed = V; } })
									.OnValueCommitted_Lambda([WeakThis](float V, ETextCommit::Type) { if (WeakThis.IsValid()) { WeakThis->Settings.IdleSpeed = V; WeakThis->SaveSettings(); } })
								]
							]
						]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Bounce lighting (adds green spill on green screen)"), &FLeopardAlertSettings::bBounceLight) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Reflections"), &FLeopardAlertSettings::bReflections) ]
						+ SVerticalBox::Slot().AutoHeight() [ Toggle(TEXT("Motion blur"), &FLeopardAlertSettings::bMotionBlur) ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("Bloom", "Glow (bloom)")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().AutoWidth()
							[
								SNew(SBox).WidthOverride(140)
								[
									SNew(SSpinBox<float>).MinValue(0.f).MaxValue(4.f).Delta(0.05f)
									.Value_Lambda([WeakThis]() { return WeakThis.IsValid() ? WeakThis->Settings.Bloom : 0.f; })
									.OnValueChanged_Lambda([WeakThis](float V) { if (WeakThis.IsValid()) { WeakThis->Settings.Bloom = V; WeakThis->ApplySettings(); } })
								]
							]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
							[ SNew(STextBlock).Text(LOCTEXT("Fps", "Frame rate")).Font(Font(11)) ]
							+ SHorizontalBox::Slot().AutoWidth() [ FpsButton(30) ]
							+ SHorizontalBox::Slot().AutoWidth() [ FpsButton(60) ]
							+ SHorizontalBox::Slot().AutoWidth() [ FpsButton(120) ]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 6)
						[
							SNew(SWrapBox).UseAllottedSize(true)
							+ SWrapBox::Slot() [ Button(TEXT("Reset settings"), [](ULeopardToolsSubsystem* S) { S->ResetSettings(); }) ]
							+ SWrapBox::Slot() [ Button(TEXT("Reconnect Twitch"), [](ULeopardToolsSubsystem* S) { S->CallNoArgEvent(TEXT("Reconnect")); }) ]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 10, 0, 0)
						[
							SNew(STextBlock).Font(Font(10)).ColorAndOpacity(FLinearColor(0.6f, 0.9f, 0.6f))
							.Text_Lambda([WeakThis]() { return FText::FromString(WeakThis.IsValid() ? WeakThis->LastAction : FString()); })
						]
					]
				]
			]
		];
}

#undef LOCTEXT_NAMESPACE
