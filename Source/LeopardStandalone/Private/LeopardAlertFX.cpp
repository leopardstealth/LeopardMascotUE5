// Leopard alert look: Ghost, alert tracking, fitted sign, neon text, sparkles/confetti, alert light,
// smooth pose changes and idle variety. Part of ULeopardToolsSubsystem (see LeopardToolsSubsystem.h).
#include "LeopardToolsSubsystem.h"

#include "CineCameraActor.h"
#include "CineCameraComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Engine/LevelScriptActor.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/FileManager.h"
#include "Kismet/KismetMaterialLibrary.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UObject/UnrealType.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundSubmix.h"
#include "Sound/AudioSettings.h"
#include "UObject/UObjectIterator.h"

// ================================================================ pose data (changes 1 + 2)
struct FLeoCompData
{
	TWeakObjectPtr<USkeletalMeshComponent> Comp;
	int32 Rig = INDEX_NONE;
	bool bMain = false;
	int32 NumBones = 0;
	TArray<FName> Names;
	TArray<TArray<int32>> Kids;
	TArray<int32> Par;
	TArray<FTransform> LastIn, LastOut;   // pose before / after our changes (to undo them when the animation didn't refresh)
	TMap<FName, int32> Index;
	FDelegateHandle Handle;
};

struct FLeoRig
{
	TWeakObjectPtr<USkeletalMeshComponent> Main;
	bool bShown = false;
	float LastShown = -100.f;
	TArray<FName> SnapNames;
	TArray<FTransform> Snap;
	float TransStart = -100.f;
	TMap<FName, FTransform> From;
	TWeakObjectPtr<UObject> LastAsset;
};

struct FLeoPoseData
{
	TArray<FLeoRig> Rigs;
	TArray<FLeoCompData> Comps;
	// idle overlay, current values (degrees / 0..1) and targets
	float Yaw = 0, Tilt = 0, Nod = 0, Chest = 0, Brow = 0, EyeX = 0, Blink = 0, Weight = 0;
	float TYaw = 0, TTilt = 0, TNod = 0, TChest = 0, TBrow = 0, TEyeX = 0;
	bool bNodding = false;
	float BehaviorEnd = 4.f;
	int32 LastBehavior = -1;
	float NextBlink = 3.f, BlinkStart = -10.f;
	bool bDoubleBlink = false;
	float NodPhase = 0.f;
	FRandomStream Rand{ 2026 };
};

static const float GTransDur = 0.45f;

// test-only switches (LeopardTest.cpp "dbg <key> <value>" / "behave <n>")
static int32 GForceB = -2;   // -2 random, -1 rest, 0..8 hold that idle move
static bool GDbgRot = true, GDbgBrow = true, GDbgFace2 = false, GDbgStale = true;
static int32 GDbgPivot = 1;   // 0 neck 40% + head 60%, 1 whole turn at the neck, 2 whole turn at the chest
void LeoSetDebug(const FString& Key, float V)
{
	if (Key == TEXT("behave")) GForceB = (int32)V;
	else if (Key == TEXT("rot")) GDbgRot = V != 0.f;
	else if (Key == TEXT("brow")) GDbgBrow = V != 0.f;
	else if (Key == TEXT("face2")) GDbgFace2 = V != 0.f;
	else if (Key == TEXT("stale")) GDbgStale = V != 0.f;
	else if (Key == TEXT("pivot")) GDbgPivot = (int32)V;
}

// ================================================================ helpers
static FString NormName(const FString& In)
{
	FString Out;
	for (TCHAR C : In) { if (C != TEXT(' ') && C != TEXT('_')) Out.AppendChar(FChar::ToLower(C)); }
	return Out;
}

static FProperty* FindPropPrefix(const UStruct* S, const TCHAR* Prefix)
{
	const FString P = NormName(Prefix);
	for (TFieldIterator<FProperty> It(S); It; ++It)
	{
		if (NormName(It->GetName()).StartsWith(P)) return *It;
	}
	return nullptr;
}

static FString PropString(const FProperty* P, const void* Container)
{
	if (!P) return FString();
	const void* V = P->ContainerPtrToValuePtr<void>(Container);
	if (const FEnumProperty* E = CastField<FEnumProperty>(P))
	{
		const int64 N = E->GetUnderlyingProperty()->GetSignedIntPropertyValue(V);
		return E->GetEnum() ? E->GetEnum()->GetNameStringByValue(N) : FString::Printf(TEXT("%lld"), N);
	}
	if (const FByteProperty* B = CastField<FByteProperty>(P))
	{
		const uint8 N = *(const uint8*)V;
		return B->Enum ? B->Enum->GetNameStringByValue(N) : FString::FromInt(N);
	}
	FString Out;
	P->ExportTextItem_Direct(Out, V, nullptr, nullptr, PPF_None);
	return Out;
}

static int64 PropInt(const FProperty* P, const void* Container)
{
	if (!P) return 0;
	const void* V = P->ContainerPtrToValuePtr<void>(Container);
	if (const FBoolProperty* B = CastField<FBoolProperty>(P)) return B->GetPropertyValue(V) ? 1 : 0;
	if (const FNumericProperty* N = CastField<FNumericProperty>(P))
	{
		return N->IsInteger() ? N->GetSignedIntPropertyValue(V) : (int64)N->GetFloatingPointPropertyValue(V);
	}
	if (const FEnumProperty* E = CastField<FEnumProperty>(P)) return E->GetUnderlyingProperty()->GetSignedIntPropertyValue(V);
	return FCString::Atoi64(*PropString(P, Container));
}

static FText GetTextOf(const UTextRenderComponent* T)
{
	static FTextProperty* TextProp = FindFProperty<FTextProperty>(UTextRenderComponent::StaticClass(), TEXT("Text"));
	return TextProp ? TextProp->GetPropertyValue_InContainer(T) : FText();
}

template <typename T>
static T* FindCompNamed(AActor* A, const TCHAR* Name)
{
	if (!A) return nullptr;
	TInlineComponentArray<T*> Comps(A);
	for (T* C : Comps) { if (C->GetName() == Name) return C; }
	return nullptr;
}

void ULeopardToolsSubsystem::LogLine(const FString& Line) const
{
	const UWorld* World = GetWorld();
	const FString Stamp = FString::Printf(TEXT("[%s %.2f] "), *FDateTime::Now().ToString(TEXT("%H:%M:%S")), World ? World->GetTimeSeconds() : 0.f);
	const FString Path = bTest ? TestOut / TEXT("alertfx.log") : FPaths::ProjectSavedDir() / TEXT("LeopardAlertFX.log");
	FFileHelper::SaveStringToFile(Stamp + Line + LINE_TERMINATOR, *Path,
		FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append);
}

// ================================================================ tick
TStatId ULeopardToolsSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(ULeopardToolsSubsystem, STATGROUP_Tickables);
}

void ULeopardToolsSubsystem::Tick(float DeltaTime)
{
	UWorld* World = GetWorld();
	if (!World || !World->HasBegunPlay()) return;
	const float Now = World->GetTimeSeconds();
	const float Dt = FMath::Clamp(DeltaTime, 0.f, 0.1f);
	if (!bSceneFound) FindScene();
	if (!bSceneFound) return;
	HookTwitch(Now);
	TrackAlerts(Now);
	SoundTick(Now);
	GhostTick(Now);
	TextTick(Now, Dt);
	FxTick(Now, Dt);
	PoseTick(Now, Dt);
	SaxTick(Now);
	if (bTest) TestTick(Now);
}

void ULeopardToolsSubsystem::FindScene()
{
	UWorld* World = GetWorld();
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		const FString Cls = It->GetClass()->GetName();
		if (!Ghost.IsValid() && Cls.Contains(TEXT("BP_Ghost")))
		{
			Ghost = *It;
			GhostBaseRot = It->GetActorRotation();
			GhostBaseY = It->GetActorLocation().Y;
			if (USceneComponent* Root = It->GetRootComponent()) Root->SetMobility(EComponentMobility::Movable);
		}
		if (!SignActor.IsValid() && Cls.Contains(TEXT("LeopardMascot_Sign"))) SignActor = *It;
		if (!CamComp.IsValid()) { if (ACineCameraActor* Cam = Cast<ACineCameraActor>(*It)) CamComp = Cam->GetCineCameraComponent(); }
	}
	if (!SignActor.IsValid()) return;
	SignMesh = FindCompNamed<USkeletalMeshComponent>(SignActor.Get(), TEXT("SK_LeopardMascot_Sign"));
	BaseMesh = FindCompNamed<USkeletalMeshComponent>(SignActor.Get(), TEXT("Mascot_Leopard_Base"));
	SaxMesh = FindCompNamed<USkeletalMeshComponent>(SignActor.Get(), TEXT("SK_Leopard_Sax"));
	MPC = LoadObject<UMaterialParameterCollection>(nullptr, TEXT("/Game/LeopardTools/MPC_LeopardFX.MPC_LeopardFX"));
	bSceneFound = true;
	LogLine(FString::Printf(TEXT("Scene: ghost=%d sign=%d signmesh=%d base=%d sax=%d cam=%d mpc=%d"), Ghost.IsValid(), SignActor.IsValid(),
		SignMesh.IsValid(), BaseMesh.IsValid(), SaxMesh.IsValid(), CamComp.IsValid(), MPC != nullptr));
	SetupSignAndTexts();
	SetupPoses();
}

// ================================================================ alert tracking
uint32 ULeopardToolsSubsystem::AlertSignature(FString& OutTexts) const
{
	OutTexts.Reset();
	AActor* Sign = SignActor.Get();
	if (!Sign) return 0;
	uint32 Sig = 0, Bit = 0;
	TInlineComponentArray<UPrimitiveComponent*> Comps(Sign);
	Comps.Sort([](const UPrimitiveComponent& A, const UPrimitiveComponent& B) { return A.GetName() < B.GetName(); });
	for (UPrimitiveComponent* C : Comps)
	{
		if (UTextRenderComponent* T = Cast<UTextRenderComponent>(C)) { OutTexts += GetTextOf(T).ToString(); OutTexts += TEXT("|"); continue; }
		if (C->GetName().StartsWith(TEXT("Leopard"))) continue;   // our own components
		if (C->IsVisible() && Bit < 32) Sig |= 1u << Bit;
		++Bit;
	}
	return Sig;
}

void ULeopardToolsSubsystem::TrackAlerts(float Now)
{
	ALevelScriptActor* LSA = GetWorld()->GetLevelScriptActor();
	if (!bPropsSearched && LSA)
	{
		bPropsSearched = true;
		for (TFieldIterator<FProperty> It(LSA->GetClass()); It; ++It)
		{
			const FString N = NormName(It->GetName());
			if (!RunningProp && N.StartsWith(TEXT("iseventrunning"))) RunningProp = CastField<FBoolProperty>(*It);
			if (!QueueProp && N.StartsWith(TEXT("eventqueue"))) QueueProp = CastField<FArrayProperty>(*It);
		}
		bUseSignatureFallback = (RunningProp == nullptr);
		FString Fields;
		if (QueueProp)
		{
			if (const FStructProperty* SP = CastField<FStructProperty>(QueueProp->Inner))
			{
				for (TFieldIterator<FProperty> It(SP->Struct); It; ++It) { Fields += It->GetName() + TEXT("(") + It->GetCPPType() + TEXT(") "); }
			}
		}
		LogLine(FString::Printf(TEXT("Level BP: running=%s queue=%s fields: %s"), RunningProp ? *RunningProp->GetName() : TEXT("-"),
			QueueProp ? *QueueProp->GetName() : TEXT("-"), *Fields));
	}

	// mirror new queue items (by UniqueID) so we know tier / bits / full name of what plays next
	if (LSA && QueueProp)
	{
		const FStructProperty* SP = CastField<FStructProperty>(QueueProp->Inner);
		if (SP)
		{
			const UStruct* St = SP->Struct;
			static const FProperty *PId, *PType, *PUser, *PMonths, *PCheer, *PGift, *PTier, *PResub, *PBomb, *PRecip;
			static const UStruct* Cached = nullptr;
			if (Cached != St)
			{
				Cached = St;
				PId = FindPropPrefix(St, TEXT("UniqueID")); PType = FindPropPrefix(St, TEXT("EventType")); PUser = FindPropPrefix(St, TEXT("UserName"));
				PMonths = FindPropPrefix(St, TEXT("AmountofMonths")); PCheer = FindPropPrefix(St, TEXT("CheerAmount")); PGift = FindPropPrefix(St, TEXT("GiftAmount"));
				PTier = FindPropPrefix(St, TEXT("SubTier")); PResub = FindPropPrefix(St, TEXT("WasResub")); PBomb = FindPropPrefix(St, TEXT("WasGiftBomb"));
				PRecip = FindPropPrefix(St, TEXT("Recipient"));
			}
			FScriptArrayHelper H(QueueProp, QueueProp->ContainerPtrToValuePtr<void>(LSA));
			// Artdeck's UniqueID is always 0, so identical alerts look the same: work out what was appended since
			// last tick (old queue minus what was taken from the front must be the start of the new queue).
			TArray<FString> Keys;
			for (int32 i = 0; i < H.Num(); ++i)
			{
				const uint8* Item = H.GetRawPtr(i);
				Keys.Add(PropString(PId, Item) + TEXT("|") + PropString(PType, Item) + TEXT("|") + PropString(PUser, Item) + TEXT("|") + PropString(PMonths, Item) + TEXT("|") +
					PropString(PCheer, Item) + TEXT("|") + PropString(PGift, Item) + TEXT("|") + PropString(PTier, Item) + TEXT("|") + PropString(PRecip, Item));
			}
			int32 Kept = 0;
			for (int32 Drop = 0; Drop <= LastQueueKeys.Num(); ++Drop)
			{
				const int32 N = LastQueueKeys.Num() - Drop;
				if (N > Keys.Num()) continue;
				bool bMatch = true;
				for (int32 k = 0; k < N && bMatch; ++k) bMatch = LastQueueKeys[Drop + k] == Keys[k];
				if (bMatch) { Kept = N; break; }
			}
			LastQueueKeys = Keys;
			for (int32 i = Kept; i < H.Num(); ++i)
			{
				const uint8* Item = H.GetRawPtr(i);
				const FString Id = Keys[i];
				FLeoAlert A;
				A.Name = PropString(PUser, Item);
				const FString Type = PropString(PType, Item);
				const FString TierS = PropString(PTier, Item);
				const int64 Months = PropInt(PMonths, Item);
				A.Bits = (int32)PropInt(PCheer, Item);
				A.Count = (int32)PropInt(PGift, Item);
				const bool bResub = PropInt(PResub, Item) != 0;
				const bool bBomb = PropInt(PBomb, Item) != 0;
				const FString Recip = PropString(PRecip, Item);
				const FString TL = Type.ToLower();
				if (A.Bits > 0 || TL.Contains(TEXT("cheer"))) A.Kind = 5;
				else if (bBomb || A.Count > 1 || TL.Contains(TEXT("bomb"))) A.Kind = 4;
				// Artdeck fills Recipient with the user's own name for plain subs, so only a different name means a gift
				else if ((!Recip.IsEmpty() && !Recip.Equals(A.Name, ESearchCase::IgnoreCase)) || TL.Contains(TEXT("gift"))) A.Kind = 3;
				else if (bResub || Months > 1 || TL.Contains(TEXT("resub"))) A.Kind = 2;
				else A.Kind = 1;
				const FString TU = TierS.ToUpper();
				if (TU.Contains(TEXT("PRIME"))) A.Tier = 0;
				else if (TU.Contains(TEXT("SECOND")) || TU == TEXT("2")) A.Tier = 2;
				else if (TU.Contains(TEXT("THIRD")) || TU == TEXT("3")) A.Tier = 3;
				else A.Tier = 1;
				if (TL.Contains(TEXT("02")) || TL.Contains(TEXT("tier2"))) A.Tier = FMath::Max(A.Tier, 2);
				if (TL.Contains(TEXT("03")) || TL.Contains(TEXT("tier3"))) A.Tier = 3;
				Pending.Add(A);
				if (Pending.Num() > 30) Pending.RemoveAt(0);
				LogLine(FString::Printf(TEXT("Queued: id=%s type=%s user=%s tier=%s months=%lld bits=%d gifts=%d resub=%d bomb=%d recip=%s -> kind %d tier %d"),
					*Id, *Type, *A.Name, *TierS, Months, A.Bits, A.Count, bResub, bBomb, *Recip, A.Kind, A.Tier));
			}
		}
	}

	if (!bUseSignatureFallback && LSA && RunningProp)
	{
		const bool bRunning = RunningProp->GetPropertyValue_InContainer(LSA);
		if (bRunning && !bAlertRunning) OnAlertStart(Now);
		else if (!bRunning && bAlertRunning) OnAlertEnd(Now);
		return;
	}

	// fallback: something on the sign actor changed
	FString TextsNow;
	const uint32 Sig = AlertSignature(TextsNow);
	if (!bHaveBaseline)
	{
		if (Now > 3.f) { bHaveBaseline = true; BaseSig = LastSig = Sig; LastTexts = TextsNow; }
		return;
	}
	const bool bChanged = (Sig != LastSig && Sig != BaseSig) || TextsNow != LastTexts;
	if (bChanged && !bAlertRunning) OnAlertStart(Now);
	else if (bAlertRunning && ((Sig == BaseSig && Sig != LastSig) || Now - AlertStart > 12.f)) OnAlertEnd(Now);
	LastSig = Sig;
	LastTexts = TextsNow;
}

void ULeopardToolsSubsystem::OnAlertStart(float Now)
{
	bAlertRunning = true;
	AlertStart = Now;
	Current = FLeoAlert();
	if (Pending.Num() > 0) { Current = Pending[0]; Pending.RemoveAt(0); }
	bNextFromQueue = false;
	bAlertShown = false;   // confetti, hop, light and neon wait until the sign or sax actually appears (SoundTick)
	bHeardSound = false; QuietSince = -1.f; SoundStart = -1.f; HeardTotal = 0.f;
	LogLine(FString::Printf(TEXT("Alert start: kind %d tier %d bits %d count %d name %s (pending left %d)"), Current.Kind, Current.Tier, Current.Bits, Current.Count, *Current.Name, Pending.Num()));
}

USoundSubmix* ULeopardToolsSubsystem::GetMasterSubmix()
{
	const UAudioSettings* AS = GetDefault<UAudioSettings>();
	return AS ? Cast<USoundSubmix>(AS->MasterSubmix.TryLoad()) : nullptr;
}

void ULeopardToolsSubsystem::OnEnvelope(const TArray<float>& Envelope)
{
	float M = 0.f;
	for (float V : Envelope) M = FMath::Max(M, V);
	LastEnvReal = FPlatformTime::Seconds();
	if (FMath::Abs(M - PrevLevel) > 1e-6f) LevelChangedReal = LastEnvReal;
	PrevLevel = M;
	SoundLevel = M;
}

void ULeopardToolsSubsystem::SoundTick(float Now)
{
	UWorld* World = GetWorld();
	if (!bEnvelopeOn)
	{
		bEnvelopeOn = true;
		if (USoundSubmix* Master = GetMasterSubmix())
		{
			Master->StartEnvelopeFollowing(World);
			FOnSubmixEnvelopeBP D;
			D.BindUFunction(this, GET_FUNCTION_NAME_CHECKED(ULeopardToolsSubsystem, OnEnvelope));
			Master->AddEnvelopeFollowerDelegate(World, D);
			LogLine(FString::Printf(TEXT("Listening to the sound output (%s)"), *Master->GetName()));
		}
		else LogLine(TEXT("No master submix: alerts keep Artdeck's length"));
	}

	// the alert really showed: now the effects start (Artdeck starts and silently drops the single gifts that follow a bomb)
	// queued alerts play back to back while Artdeck's running flag stays on: back to sitting = that one is done
	const bool bPoseUp = (SignMesh.IsValid() && SignMesh->IsVisible()) || (SaxMesh.IsValid() && SaxMesh->IsVisible());
	if (bAlertRunning && bAlertShown && !bPoseUp && !bFastForward)
	{
		bAlertShown = false;
		bNextFromQueue = true;
		bHeardSound = false; QuietSince = -1.f; SoundStart = -1.f; HeardTotal = 0.f;
		AlertEnd = Now;
	}
	if (bAlertRunning && !bAlertShown && bPoseUp)
	{
		if (bNextFromQueue && Pending.Num() > 0)
		{
			Current = Pending[0];
			Pending.RemoveAt(0);
			LogLine(FString::Printf(TEXT("Next queued alert: kind %d tier %d name %s"), Current.Kind, Current.Tier, *Current.Name));
		}
		bNextFromQueue = false;
		bAlertShown = true;
		AlertStart = Now;
		GhostHop();
		ConfettiAt = Now + 0.35f;
	}

	const double Real = FPlatformTime::Seconds();
	if (bFastForward)
	{
		// run Artdeck's remaining wait quickly until he's back to sitting (or the alert is over)
		const bool bBack = BaseMesh.IsValid() && BaseMesh->IsVisible();
		if (!bAlertRunning || bBack || Real - FastStartReal > 3.0)
		{
			UGameplayStatics::SetGlobalTimeDilation(World, 1.f);
			bFastForward = false;
			LogLine(FString::Printf(TEXT("Alert wrap-up done in %.2f s real time"), Real - FastStartReal));
		}
		return;
	}
	const float Dt = FMath::Clamp(Now - LastSoundNow, 0.f, 0.1f);
	LastSoundNow = Now;
	if (!bAlertRunning || !bAlertShown) { HeardTotal = 0.f; return; }
	if (!Settings.bEndWithSound) return;
	// subs play ~0.4 s of sound, ~1.8 s of quiet, then the clip: only end after real sound and a longer quiet
	const float Level = (Real - LastEnvReal > 0.25 || Real - LevelChangedReal > 0.3) ? 0.f : SoundLevel;
	if (Level > 0.004f)
	{
		if (!bHeardSound) SoundStart = Now;
		bHeardSound = true;
		HeardTotal += Dt;
		QuietSince = -1.f;
	}
	else if (bHeardSound)
	{
		if (QuietSince < 0.f) QuietSince = Now;
		else if (Now - QuietSince > 0.6f && HeardTotal >= 1.5f && Now - AlertStart >= 3.f && !(BaseMesh.IsValid() && BaseMesh->IsVisible()))
		{
			LogLine(FString::Printf(TEXT("Sound ended (%.1f s long, alert up %.1f s): wrapping up the alert"), QuietSince - SoundStart, Now - AlertStart));
			UGameplayStatics::SetGlobalTimeDilation(World, 15.f);
			bFastForward = true;
			FastStartReal = Real;
		}
	}
}

void ULeopardToolsSubsystem::OnAlertEnd(float Now)
{
	bAlertRunning = false;
	if (bAlertShown) AlertEnd = Now;   // a swallowed alert (gift after a bomb) leaves no light fade
	LogLine(FString::Printf(TEXT("Alert end after %.1f s"), Now - AlertStart));
}

FLinearColor ULeopardToolsSubsystem::AlertColor() const
{
	switch (Current.Kind)
	{
	// fully saturated (linear) so they survive the glow and tone mapping; pastels read as white on screen
	case 5:
		if (Current.Bits >= 10000) return FLinearColor(1.f, 0.02f, 0.02f);
		if (Current.Bits >= 5000) return FLinearColor(0.02f, 0.25f, 1.f);
		if (Current.Bits >= 1000) return FLinearColor(0.02f, 1.f, 0.25f);
		if (Current.Bits >= 100) return FLinearColor(0.45f, 0.03f, 1.f);
		return FLinearColor(0.6f, 0.6f, 0.7f);
	case 3: case 4: return FLinearColor(1.f, 0.05f, 0.45f);
	case 1: case 2:
		switch (Current.Tier)
		{
		case 0: return FLinearColor(0.02f, 0.35f, 1.f);
		case 2: return FLinearColor(0.f, 0.9f, 1.f);
		case 3: return FLinearColor(1.f, 0.55f, 0.f);
		default: return FLinearColor(0.45f, 0.03f, 1.f);
		}
	default: return FLinearColor(1.f, 0.55f, 0.f);
	}
}

// ================================================================ full names via TwiWorks pass-through
void ULeopardToolsSubsystem::NoteName(const FString& N)
{
	const FString T = N.TrimStartAndEnd();
	if (T.IsEmpty()) return;
	RecentNames.Remove(T);
	RecentNames.Add(T);
	if (RecentNames.Num() > 30) RecentNames.RemoveAt(0);
}

void ULeopardToolsSubsystem::HookTwitch(float Now)
{
	if (Now < NextHookCheck) return;
	NextHookCheck = Now + 1.f;
	for (TObjectIterator<UTwitchChatConnector> It; It; ++It)
	{
		UTwitchChatConnector* C = *It;
		if (!IsValid(C) || C->HasAnyFlags(RF_ClassDefaultObject)) continue;
		if (HookedConn.IsValid() && HookedConn.Get() != C) continue;   // one connection only
		bool bHooked = false;
		if (C->OnNewSubscription.IsBound() && C->OnNewSubscription.GetUObject() != this)
		{
			OrigSubDelegate = C->OnNewSubscription;
			C->OnNewSubscription.BindUFunction(this, GET_FUNCTION_NAME_CHECKED(ULeopardToolsSubsystem, HandleTwitchSub));
			bHooked = true;
		}
		if (C->OnCheer.IsBound() && C->OnCheer.GetUObject() != this)
		{
			OrigCheerDelegate = C->OnCheer;
			C->OnCheer.BindUFunction(this, GET_FUNCTION_NAME_CHECKED(ULeopardToolsSubsystem, HandleTwitchCheer));
			bHooked = true;
		}
		if (bHooked)
		{
			HookedConn = C;
			LogLine(FString::Printf(TEXT("Twitch pass-through on: subs -> %s.%s, cheers -> %s.%s"),
				OrigSubDelegate.GetUObject() ? *OrigSubDelegate.GetUObject()->GetName() : TEXT("-"), *OrigSubDelegate.GetFunctionName().ToString(),
				OrigCheerDelegate.GetUObject() ? *OrigCheerDelegate.GetUObject()->GetName() : TEXT("-"), *OrigCheerDelegate.GetFunctionName().ToString()));
		}
	}
}

void ULeopardToolsSubsystem::UnhookTwitch()
{
	if (UTwitchChatConnector* C = HookedConn.Get())
	{
		if (C->OnNewSubscription.GetUObject() == this) C->OnNewSubscription = OrigSubDelegate;
		if (C->OnCheer.GetUObject() == this) C->OnCheer = OrigCheerDelegate;
	}
	HookedConn.Reset();
}

void ULeopardToolsSubsystem::HandleTwitchSub(FTwitchSubscription Sub)
{
	NoteName(Sub.Author.DisplayName);
	OrigSubDelegate.ExecuteIfBound(Sub);   // Artdeck's OnSub, unchanged
}

void ULeopardToolsSubsystem::HandleTwitchCheer(FTwitchCheer Cheer)
{
	NoteName(Cheer.Message.Author.DisplayName);
	OrigCheerDelegate.ExecuteIfBound(Cheer);
}
// ================================================================ Ghost
void ULeopardToolsSubsystem::GhostHop()
{
	if (UWorld* World = GetWorld())
	{
		const float Now = World->GetTimeSeconds();
		if (Now - HopStart > 1.3f) HopStart = Now;
	}
}

void ULeopardToolsSubsystem::GhostTick(float Now)
{
	AActor* G = Ghost.Get();
	if (!G) return;
	const FLeopardAlertSettings& S = Settings;
	FVector Loc(S.GhostX, GhostBaseY, S.GhostZ);
	FRotator Rot = GhostBaseRot;
	float Scale = 0.4f;
	if (S.bGhostFloat)
	{
		Loc.Z += 1.5f * FMath::Sin(Now * 1.7f);
		Rot.Yaw += 6.f * FMath::Sin(Now * 0.9f);
	}
	const float H = Now - HopStart;
	if (H >= 0.f && H < 1.2f)
	{
		const float A = H / 1.2f;
		Loc.Z += 10.f * FMath::Sin(PI * A);
		Rot.Yaw += 360.f * FMath::SmoothStep(0.f, 1.f, A);
		Scale *= 1.f + 0.15f * FMath::Sin(PI * A);
	}
	G->SetActorLocationAndRotation(Loc, Rot);
	G->SetActorScale3D(FVector(Scale));
}

// ================================================================ sign + texts (changes 3 + 4)
// Board measured from Artdeck's mesh (ref pose): outer 26.1 x 21.4 world units, centred just below the name.
// Built in the USERNAME text's frame (x = towards camera, y = across, z = up), local units = world / 3.
static const float GBorder = 0.4f;          // frame border, local
static const float GDefInner = 7.9f;        // Artdeck's inner width
static const float GInnerH = 6.33f;
static const float GMaxInner = 10.5f;       // his hands only reach the corners up to about this; longer names shrink (Nov 29)
static const float GMargin = 1.2f;
static const FVector GBoardCenter(0.f, -0.043f, -1.012f);

void ULeopardToolsSubsystem::SetupSignAndTexts()
{
	AActor* A = SignActor.Get();
	if (!A) return;
	static const TCHAR* Names[] = { TEXT("USERNAME"), TEXT("ACTION NAME"), TEXT("USERNAME_Case"), TEXT("Has Gifted"), TEXT("SUBS AMOUNT") };
	UMaterialInterface* NeonMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/LeopardTools/M_TextNeon.M_TextNeon"));
	Texts.SetNum(5);
	for (int32 i = 0; i < 5; ++i)
	{
		UTextRenderComponent* T = FindCompNamed<UTextRenderComponent>(A, Names[i]);
		FTextInfo& Info = Texts[i];
		Info.Comp = T;
		if (!T) continue;
		Info.OrigColor = T->TextRenderColor;
		Info.OrigSize = T->WorldSize;
		Info.OrigScale = T->GetRelativeScale3D();
		Info.OrigRel = T->GetRelativeTransform();
		Info.LimitLocal = (i == 2) ? 8.2f : (i >= 3 ? 9.f : 0.f);
		if (NeonMat)
		{
			Info.Neon = UMaterialInstanceDynamic::Create(NeonMat, T);
			KeepAlive.Add(Info.Neon);
			Info.Neon->SetScalarParameterValue(TEXT("Glow"), 1.f);
			T->SetTextMaterial(Info.Neon);
		}
		// neon glow: a copy behind the text with the distance-field halo material (additive, fuzzy)
		if (UMaterialInterface* HaloMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/LeopardTools/M_TextHalo.M_TextHalo")))
		{
			UTextRenderComponent* H = NewObject<UTextRenderComponent>(A, *(FString(TEXT("LeopardHalo_")) + FString(Names[i]).Replace(TEXT(" "), TEXT("_"))));
			H->SetupAttachment(T->GetAttachParent(), T->GetAttachSocketName());
			H->SetFont(T->Font);
			H->SetHorizontalAlignment(T->HorizontalAlignment);
			H->SetVerticalAlignment(T->VerticalAlignment);
			H->SetXScale(T->XScale); H->SetYScale(T->YScale);
			H->SetHorizSpacingAdjust(T->HorizSpacingAdjust); H->SetVertSpacingAdjust(T->VertSpacingAdjust);
			H->SetWorldSize(T->WorldSize);
			H->SetRelativeTransform(T->GetRelativeTransform());
			H->SetCastShadow(false);
			Info.HaloMID = UMaterialInstanceDynamic::Create(HaloMat, H);
			KeepAlive.Add(Info.HaloMID);
			H->SetTextMaterial(Info.HaloMID);
			H->SetVisibility(false);
			H->RegisterComponent();
			A->AddInstanceComponent(H);
			Info.Halo = H;
		}
	}

	// replace Artdeck's fixed board with one that can grow
	USkeletalMeshComponent* SM = SignMesh.Get();
	UTextRenderComponent* User = Texts[0].Comp.Get();
	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UMaterialInterface* Empty = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Materials/MI_Empty.MI_Empty"));
	UMaterialInterface* MatIn = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Props/MI_Cellshaded_Frame_Inside.MI_Cellshaded_Frame_Inside"));
	UMaterialInterface* MatOut = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Props/MI_Cellshaded_Frame_Outside.MI_Cellshaded_Frame_Outside"));
	UMaterialInterface* MatLine = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Materials/MI_Cellshaded_EyesBlack.MI_Cellshaded_EyesBlack"));
	LogLine(FString::Printf(TEXT("Sign setup: mesh=%d user=%d cube=%d empty=%d in=%d out=%d line=%d neon=%d"), SM != nullptr, User != nullptr, Cube != nullptr,
		Empty != nullptr, MatIn != nullptr, MatOut != nullptr, MatLine != nullptr, NeonMat != nullptr));
	// the sax lying in the case (flies to his hands instead of teleporting)
	CaseSax = FindCompNamed<UStaticMeshComponent>(A, TEXT("SM_Instrument1"));
	CaseBody = FindCompNamed<UStaticMeshComponent>(A, TEXT("SM_Instrument"));
	if (UStaticMeshComponent* CB = CaseBody.Get())
	{
		const int32 Slot = CB->GetMaterialIndex(TEXT("Panel_mat"));
		if (Slot != INDEX_NONE)
		{
			LidMID = CB->CreateDynamicMaterialInstance(Slot);
			if (LidMID) { KeepAlive.Add(LidMID); LidMID->GetVectorParameterValue(FHashedMaterialParameterInfo(TEXT("Color")), LidOrig); }
		}
		LogLine(FString::Printf(TEXT("Lid: slot %d mid %d colour %s"), Slot, LidMID != nullptr, *LidOrig.ToString()));
	}
	if (CaseSax.IsValid()) CaseSaxRel = CaseSax->GetRelativeTransform();
	if (USkeletalMeshComponent* Sax = SaxMesh.Get())
	{
		for (int32 m = 0; m < 3 && m < Sax->GetNumMaterials(); ++m) SaxMats.Add(Sax->GetMaterial(m));
		TArray<USceneComponent*> SK;
		Sax->GetChildrenComponents(false, SK);
		for (USceneComponent* K : SK)
		{
			if (USkeletalMeshComponent* O = Cast<USkeletalMeshComponent>(K)) { for (int32 m = 0; m < 3 && m < O->GetNumMaterials(); ++m) SaxOutlineMats.Add(O->GetMaterial(m)); }
		}
		for (UMaterialInterface* M : SaxMats) KeepAlive.Add(M);
		for (UMaterialInterface* M : SaxOutlineMats) KeepAlive.Add(M);
	}

	if (!SM || !User || !Cube || !Empty || !MatIn || !MatOut) return;
	BoardMatIn = MatIn;
	// M_LeopardFX on a plain mesh = unlit black (no per-instance data), so the alert light can't tint the board
	BoardMatDark = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/LeopardTools/M_LeopardFX.M_LeopardFX"));
	if (!BoardMatDark) BoardMatDark = MatLine ? MatLine : MatOut;
	KeepAlive.Add(MatIn);
	KeepAlive.Add(BoardMatDark);
	KeepAlive.Add(Empty);

	UserTextRel = User->GetRelativeTransform();
	const FName Socket = User->GetAttachSocketName();
	auto MakePiece = [&](const TCHAR* Name, UMaterialInterface* Mat) -> UStaticMeshComponent*
	{
		UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(A, Name);
		C->SetStaticMesh(Cube);
		C->SetMaterial(0, Mat);
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->SetCastShadow(false);
		C->SetMobility(EComponentMobility::Movable);
		C->SetupAttachment(SM, Socket);
		C->RegisterComponent();
		A->AddInstanceComponent(C);
		return C;
	};
	BoardFrame = MakePiece(TEXT("LeopardBoardFrame"), MatOut);
	BoardInner = MakePiece(TEXT("LeopardBoardInner"), MatIn);
	BoardOutline = MakePiece(TEXT("LeopardBoardOutline"), MatLine ? MatLine : MatOut);
	BoardInnerW = GDefInner;

	// hide Artdeck's board (material slots 0 = Frame_inner1, 1 = Frame) on the sign and its outline
	TArray<USceneComponent*> Kids;
	SM->GetChildrenComponents(false, Kids);
	SM->SetMaterial(0, Empty);
	SM->SetMaterial(1, Empty);
	for (USceneComponent* K : Kids)
	{
		if (USkeletalMeshComponent* O = Cast<USkeletalMeshComponent>(K)) { O->SetMaterial(0, Empty); O->SetMaterial(1, Empty); }
	}
	bSignSetup = true;
}

void ULeopardToolsSubsystem::TextTick(float Now, float Dt)
{
	const FLeopardAlertSettings& S = Settings;
	const bool bFx = S.bTextFX && bAlertRunning && bAlertShown;
	const FLinearColor Col = AlertColor();
	const float T = Now - AlertStart;

	// pop: 0.4 -> 1.18 -> 1 then a slow breathe
	float Pop = 1.f;
	if (bFx)
	{
		if (T < 0.15f) Pop = FMath::Lerp(0.4f, 1.18f, T / 0.15f);
		else if (T < 0.4f) Pop = FMath::Lerp(1.18f, 1.f, (T - 0.15f) / 0.25f);
		else Pop = 1.f + 0.025f * FMath::Sin(T * 5.f);
	}

	const FString FullName = Current.Name.ToUpper();
	for (int32 i = 0; i < Texts.Num(); ++i)
	{
		FTextInfo& Info = Texts[i];
		UTextRenderComponent* Tc = Info.Comp.Get();
		if (!Tc) continue;

		// full name instead of Artdeck's shortened one ("THISISAVERYLO-"); long names shrink to fit instead
		if (S.bFitSign && bAlertRunning && (!FullName.IsEmpty() || RecentNames.Num() > 0) && (i == 0 || i == 2))
		{
			FString Cur = GetTextOf(Tc).ToString().TrimStartAndEnd();
			Cur.RemoveFromEnd(TEXT("..."));
			Cur.RemoveFromEnd(TEXT("…"));
			Cur.RemoveFromEnd(TEXT("-"));
			FString Best = (FullName.EndsWith(TEXT("-")) || FullName.EndsWith(TEXT("..."))) ? Cur.ToUpper() : FullName;
			for (int32 n = RecentNames.Num() - 1; n >= 0; --n)
			{
				if (RecentNames[n].Len() > Cur.Len() && RecentNames[n].Len() >= Best.Len() && RecentNames[n].StartsWith(Cur, ESearchCase::IgnoreCase)) { Best = RecentNames[n].ToUpper(); break; }
			}
			if (Cur.Len() >= 3 && Cur.Len() < Best.Len() && Best.StartsWith(Cur, ESearchCase::IgnoreCase))
			{
				Tc->SetText(FText::FromString(Best));
			}
		}

		// colour + neon (saturated colours on a dark board; the glow comes from bloom on pixels brighter than 1)
		FColor Want = Info.OrigColor;
		float Glow = 1.f;
		if (bFx)
		{
			FLinearColor L;
			switch (i)
			{
			case 1: L = FMath::Lerp(Col, FLinearColor::White, 0.3f); break;
			case 2: case 3: case 4: L = FMath::Lerp(Col, FLinearColor::White, 0.7f); break;   // lid text: near-white core, coloured glow (readable on the tinted lid)
			default: L = Col; break;
			}
			Want = L.ToFColor(true);
			Glow = 1.6f + 0.3f * FMath::Sin(T * 6.f);
		}
		if (Tc->TextRenderColor != Want) Tc->SetTextRenderColor(Want);
		if (UTextRenderComponent* H = Info.Halo.Get())
		{
			const bool bShowHalo = bFx && S.NeonGlow > 0.f && Tc->ShouldRender();
			if (H->IsVisible() != bShowHalo) H->SetVisibility(bShowHalo);
			if (bShowHalo)
			{
				const FText Tx = GetTextOf(Tc);
				if (!GetTextOf(H).EqualTo(Tx)) H->SetText(Tx);
				if (H->WorldSize != Tc->WorldSize) H->SetWorldSize(Tc->WorldSize);
				FTransform Rt = Tc->GetRelativeTransform();
				Rt.AddToTranslation(Rt.GetRotation().RotateVector(FVector(-0.06f, 0.f, 0.f)));
				H->SetRelativeTransform(Rt);
				const FColor HC = Col.ToFColor(true);
				if (H->TextRenderColor != HC) H->SetTextRenderColor(HC);
				if (Info.HaloMID) Info.HaloMID->SetScalarParameterValue(TEXT("Glow"), (1.0f + 0.15f * FMath::Sin(T * 6.f)) * FMath::Clamp(S.NeonGlow, 0.f, 4.f));
			}
		}
		if (Info.Neon) Info.Neon->SetScalarParameterValue(TEXT("Glow"), Glow);
		const FVector WantScale = Info.OrigScale * Pop;
		if (!Tc->GetRelativeScale3D().Equals(WantScale, 1e-4)) Tc->SetRelativeScale3D(WantScale);
	}

	// ---- fit: board width follows the widest sign text, long names shrink
	auto Natural = [](const FTextInfo& Info) -> float
	{
		const UTextRenderComponent* Tc = Info.Comp.Get();
		if (!Tc || Tc->WorldSize <= KINDA_SMALL_NUMBER) return 0.f;
		return Tc->GetTextLocalSize().Y * (Info.OrigSize / Tc->WorldSize);
	};
	auto SetSize = [](FTextInfo& Info, float Natural, float Allowed)
	{
		UTextRenderComponent* Tc = Info.Comp.Get();
		if (!Tc) return;
		const float Want = (Natural > Allowed && Natural > 0.f) ? Info.OrigSize * Allowed / Natural : Info.OrigSize;
		if (FMath::Abs(Tc->WorldSize - Want) > 1e-3f) Tc->SetWorldSize(Want);
	};
	// how far the text reaches above its origin, by vertical alignment
	auto Above = [](const UTextRenderComponent* Tc, float H) -> float
	{
		switch (Tc->VerticalAlignment)
		{
		case EVRTA_TextTop: case EVRTA_QuadTop: return 0.f;
		case EVRTA_TextBottom: return H;
		default: return 0.5f * H;
		}
	};

	USkeletalMeshComponent* SM = SignMesh.Get();
	const bool bSignShown = SM && SM->IsVisible();
	if (bSignShown && !bSignWasShown) SignShownAt = Now;
	bSignWasShown = bSignShown;

	if (bSignSetup && Texts.Num() >= 2 && Texts[0].Comp.IsValid() && Texts[1].Comp.IsValid())
	{
		UTextRenderComponent* UserT = Texts[0].Comp.Get();
		UTextRenderComponent* ActT = Texts[1].Comp.Get();
		const float N0 = Natural(Texts[0]);
		const float N1 = Natural(Texts[1]);
		const float Need = FMath::Max(N0, N1) + GMargin;
		const float Target = S.bFitSign ? FMath::Clamp(Need, GDefInner, GMaxInner) : GDefInner;
		BoardInnerW = (FMath::Abs(Target - BoardInnerW) < 0.01f || !bSignShown) ? Target : FMath::Lerp(BoardInnerW, Target, FMath::Min(1.f, Dt * 12.f));
		SetSize(Texts[0], N0, BoardInnerW - GMargin);
		SetSize(Texts[1], N1, BoardInnerW - GMargin);

		// vertical layout in the name's frame: the action text (1-3 lines) starts below the name instead of
		// overlapping it, and the board grows down to hold every line
		const float UserH = UserT->GetTextLocalSize().Z;
		const float ActH = ActT->GetTextLocalSize().Z;
		const float UserTop = Above(UserT, UserH);
		const float UserBottom = UserTop - UserH;
		FTransform AU = Texts[1].OrigRel * UserTextRel.Inverse();
		const float ActTop0 = AU.GetLocation().Z + Above(ActT, ActH);
		const float Shift = FMath::Min(0.f, (UserBottom - 0.25f) - ActTop0);
		const float ActBottom = ActTop0 + Shift - ActH;
		// his hands hold the bottom edge, so a taller text block lifts the name and grows the board upward
		const float OrigBottom = GBoardCenter.Z - 0.5f * GInnerH;
		const float Lift = FMath::Clamp((OrigBottom + 0.35f) - ActBottom, 0.f, 8.f);
		AU.AddToTranslation(FVector(0.f, 0.f, Shift + Lift));
		const FVector WantLoc = (AU * UserTextRel).GetLocation();
		if (!ActT->GetRelativeLocation().Equals(WantLoc, 1e-3)) ActT->SetRelativeLocation(WantLoc);
		const FVector UserLoc = (FTransform(FVector(0.f, 0.f, Lift)) * UserTextRel).GetLocation();
		if (!UserT->GetRelativeLocation().Equals(UserLoc, 1e-3)) UserT->SetRelativeLocation(UserLoc);
		const float InTop = FMath::Max(GBoardCenter.Z + 0.5f * GInnerH, UserTop + Lift + 0.5f);
		const float InBot = FMath::Max(InTop - 14.f, FMath::Min(OrigBottom, ActBottom + Lift - 0.6f));
		const float InH = InTop - InBot;
		const float InCZ = 0.5f * (InTop + InBot);
		if (bSignShown && Now - SignShownAt >= 0.5f && Now - SignShownAt < 0.5f + Dt)
			LogLine(FString::Printf(TEXT("Layout: userH %.2f actH %.2f valign %d/%d actTop0 %.2f shift %.2f lift %.2f actBottom %.2f inner %.2f..%.2f actX %.2f"), UserH, ActH, (int32)UserT->VerticalAlignment, (int32)ActT->VerticalAlignment, ActTop0, Shift, Lift, ActBottom, InBot, InTop, AU.GetLocation().X));
		// board sits clearly behind every text (lower lines were hidden behind it when the sign tilts)
		const float Back = FMath::Min(0.f, AU.GetLocation().X);

		const float Open = S.bSmoothPoses ? FMath::SmoothStep(0.f, 1.f, FMath::Clamp((Now - SignShownAt) / 0.35f, 0.f, 1.f)) : 1.f;
		const float W = BoardInnerW * FMath::Lerp(0.2f, 1.f, Open);
		const float Hh = InH * FMath::Lerp(0.2f, 1.f, Open);
		auto Place = [&](UStaticMeshComponent* C, float X, float Thick, float Wd, float Ht)
		{
			if (!C) return;
			const FTransform Local(FRotator::ZeroRotator, FVector(Back + X, GBoardCenter.Y, InCZ), FVector(Thick, Wd, Ht) / 100.f);
			C->SetRelativeTransform(Local * UserTextRel);
			if (C->IsVisible() != bSignShown) C->SetVisibility(bSignShown);
		};
		Place(BoardFrame.Get(), -1.15f, 0.4f, W + 2 * GBorder, Hh + 2 * GBorder);
		Place(BoardInner.Get(), -0.9f, 0.02f, W, Hh);
		Place(BoardOutline.Get(), -1.25f, 0.4f, W + 2 * GBorder + 0.3f, Hh + 2 * GBorder + 0.3f);
		// dark panel while the neon text is up, Artdeck's light grey otherwise
		if (UStaticMeshComponent* In = BoardInner.Get())
		{
			UMaterialInterface* WantMat = (bFx && BoardMatDark) ? BoardMatDark : BoardMatIn;
			if (WantMat && In->GetMaterial(0) != WantMat) In->SetMaterial(0, WantMat);
		}
	}
	// case texts: shrink only
	for (int32 i = 2; i < Texts.Num(); ++i)
	{
		if (Texts[i].LimitLocal > 0.f) SetSize(Texts[i], Natural(Texts[i]), Texts[i].LimitLocal);
	}
}

// ================================================================ sparkles, confetti, light (change 3)
FVector ULeopardToolsSubsystem::AlertAnchor() const
{
	if (SignMesh.IsValid() && SignMesh->IsVisible() && BoardFrame.IsValid()) return BoardFrame->GetComponentLocation();
	// sax alerts show their text on the case lid
	if (Texts.Num() > 2 && Texts[2].Comp.IsValid() && Texts[2].Comp->IsVisible()) return Texts[2].Comp->GetComponentLocation();
	if (Texts.Num() > 0 && Texts[0].Comp.IsValid() && SignMesh.IsValid() && SignMesh->IsVisible()) return Texts[0].Comp->GetComponentLocation();
	return SignActor.IsValid() ? SignActor->GetActorLocation() + FVector(0, 0, 45) : FVector(0, 0, 45);
}

void ULeopardToolsSubsystem::PreviewFX()
{
	if (UWorld* World = GetWorld())
	{
		const float Now = World->GetTimeSeconds();
		PreviewUntil = Now + 3.f;
		ConfettiAt = Now;
		AlertStart = Now;
		GhostHop();
		LastAction = TEXT("Previewing sparkles, confetti and light (no alert sent)");
	}
}

void ULeopardToolsSubsystem::SpawnConfetti(const FVector& At, int32 N, const FLinearColor& Main)
{
	UWorld* World = GetWorld();
	const float Now = World->GetTimeSeconds();
	const FLinearColor Palette[] = { Main, Main, FLinearColor::White, FLinearColor(1.f, 0.8f, 0.1f), FLinearColor(Main.B, Main.R, Main.G) };
	// a third bursts out of the sign's sides, the rest rains down through the whole picture.
	// Camera sees about x -80..84 and z -19..73 at the leopard; 1 unit ~ 12 px at 1080p.
	for (int32 i = 0; i < N && Particles.Num() < 500; ++i)
	{
		FLeoParticle P;
		const bool bBurst = (i % 3) == 0;
		if (bBurst)
		{
			const float Side = (i % 2) ? 1.f : -1.f;
			P.P = At + FVector(Side * FMath::FRandRange(12.f, 18.f), FMath::FRandRange(8.f, 20.f), FMath::FRandRange(-4.f, 8.f));
			P.V = FVector(Side * FMath::FRandRange(25.f, 70.f), FMath::FRandRange(0.f, 20.f), FMath::FRandRange(20.f, 55.f));
		}
		else
		{
			P.P = FVector(FMath::FRandRange(-75.f, 80.f), FMath::FRandRange(5.f, 45.f), FMath::FRandRange(76.f, 115.f));
			P.V = FVector(FMath::FRandRange(-6.f, 6.f), 0.f, FMath::FRandRange(-22.f, -12.f));
		}
		P.R = FRotator(FMath::FRandRange(0.f, 360.f), FMath::FRandRange(0.f, 360.f), FMath::FRandRange(0.f, 360.f));
		P.RV = FRotator(FMath::FRandRange(-300.f, 300.f), FMath::FRandRange(-300.f, 300.f), FMath::FRandRange(-300.f, 300.f));
		P.Size = FVector(0.1f, FMath::FRandRange(2.4f, 3.4f), FMath::FRandRange(1.4f, 2.0f));
		P.C = Palette[FMath::RandRange(0, 4)];
		P.Born = Now;
		P.Life = bBurst ? FMath::FRandRange(3.f, 4.f) : FMath::FRandRange(6.f, 8.f);
		P.Phase = FMath::FRandRange(0.f, 6.28f);
		P.Glow = 1.1f;
		P.bSparkle = false;
		Particles.Add(P);
	}
}

void ULeopardToolsSubsystem::FxTick(float Now, float Dt)
{
	const FLeopardAlertSettings& S = Settings;
	AActor* A = SignActor.Get();
	if (!A) return;
	const bool bActive = (bAlertRunning && bAlertShown) || Now < PreviewUntil;
	const FLinearColor Col = AlertColor();

	// ---- instanced mesh for sparkles + confetti
	if (!FxISM.IsValid())
	{
		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		UMaterialInterface* FxMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/LeopardTools/M_LeopardFX.M_LeopardFX"));
		if (Cube && FxMat)
		{
			UInstancedStaticMeshComponent* I = NewObject<UInstancedStaticMeshComponent>(A, TEXT("LeopardFX"));
			I->SetStaticMesh(Cube);
			I->SetMaterial(0, FxMat);
			I->SetNumCustomDataFloats(4);
			I->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			I->SetCastShadow(false);
			I->SetMobility(EComponentMobility::Movable);
			I->SetupAttachment(A->GetRootComponent());
			I->RegisterComponent();
			A->AddInstanceComponent(I);
			FxISM = I;
		}
		LogLine(FString::Printf(TEXT("FX setup: cube=%d mat=%d"), Cube != nullptr, FxMat != nullptr));
		if (!FxISM.IsValid()) { PreviewUntil = -100.f; ConfettiAt = -1.f; }
	}

	const FVector Anchor = AlertAnchor();
	if (ConfettiAt > 0.f && Now >= ConfettiAt)
	{
		ConfettiAt = -1.f;
		if (S.bConfetti && FxISM.IsValid())
		{
			int32 N = 90;
			if (Current.Kind == 1 || Current.Kind == 2) N = Current.Tier >= 3 ? 170 : (Current.Tier == 2 ? 130 : 90);
			if (Current.Kind == 4) N = FMath::Clamp(60 + Current.Count * 6, 80, 240);
			if (Current.Kind == 5) N = FMath::Clamp(50 + Current.Bits / 40, 60, 240);
			SpawnConfetti(Anchor, N, Col);
		}
	}
	if (bActive && S.bSparkles && FxISM.IsValid() && Now >= NextSparkle)
	{
		NextSparkle = Now + 0.07f;
		const float HalfW = (BoardInnerW * 3.f) * 0.5f + 3.f;
		FLeoParticle P;
		const bool bEdge = FMath::RandBool();
		P.P = Anchor + FVector(bEdge ? (FMath::RandBool() ? HalfW : -HalfW) + FMath::FRandRange(-2.f, 2.f) : FMath::FRandRange(-HalfW, HalfW),
			FMath::FRandRange(3.f, 6.f), bEdge ? FMath::FRandRange(-11.f, 11.f) : (FMath::RandBool() ? 12.f : -12.f) + FMath::FRandRange(-2.f, 2.f));
		P.P.Y += 6.f;   // in front of the board
		P.V = FVector(0, 0, FMath::FRandRange(1.f, 4.f));
		P.R = FRotator(0.f, 0.f, 45.f);
		P.RV = FRotator(0.f, 0.f, FMath::FRandRange(-90.f, 90.f));
		const float Sz = FMath::FRandRange(1.6f, 2.8f);
		P.Size = FVector(0.1f, Sz, Sz);
		P.C = FMath::Lerp(Col, FLinearColor::White, FMath::FRandRange(0.1f, 0.4f));
		P.Born = Now;
		P.Life = FMath::FRandRange(0.6f, 1.0f);
		P.Glow = 4.f;
		P.bSparkle = true;
		Particles.Add(P);
	}

	// ---- simulate
	TArray<FTransform> Xf;
	TArray<FLinearColor> Cols;
	Xf.Reserve(Particles.Num());
	for (int32 i = Particles.Num() - 1; i >= 0; --i)
	{
		FLeoParticle& P = Particles[i];
		const float Age = Now - P.Born;
		if (Age > P.Life || P.P.Z < -30.f) { Particles.RemoveAtSwap(i); continue; }
		P.V.Z -= (P.bSparkle ? 0.f : 25.f) * Dt;
		P.V *= FMath::Max(0.f, 1.f - (P.bSparkle ? 0.f : 1.4f) * Dt);
		P.P += P.V * Dt;
		if (!P.bSparkle) P.P.X += FMath::Sin(Now * 3.f + P.Phase) * 14.f * Dt;
		P.R += P.RV * Dt;
	}
	for (const FLeoParticle& P : Particles)
	{
		const float Age = Now - P.Born;
		float K = 1.f;
		if (P.bSparkle) K = FMath::Sin(PI * FMath::Clamp(Age / P.Life, 0.f, 1.f));
		else if (P.Life - Age < 0.6f) K = (P.Life - Age) / 0.6f;
		Xf.Add(FTransform(P.R, P.P, P.Size * FMath::Max(K, 0.01f) / 100.f));
		FLinearColor C = P.C;
		C.A = P.Glow;
		Cols.Add(C);
	}
	if (UInstancedStaticMeshComponent* I = FxISM.Get())
	{
		if (Xf.Num() != LastInstanceCount)
		{
			I->ClearInstances();
			if (Xf.Num() > 0) I->AddInstances(Xf, false, true);
			LastInstanceCount = Xf.Num();
		}
		else if (Xf.Num() > 0)
		{
			I->BatchUpdateInstancesTransforms(0, Xf, true, false, true);
		}
		for (int32 i = 0; i < Cols.Num(); ++i)
		{
			I->SetCustomDataValue(i, 0, Cols[i].R);
			I->SetCustomDataValue(i, 1, Cols[i].G);
			I->SetCustomDataValue(i, 2, Cols[i].B);
			I->SetCustomDataValue(i, 3, Cols[i].A);
		}
		if (Xf.Num() > 0) I->MarkRenderStateDirty();
	}

	// ---- coloured light on the leopard and props (cel shader reads MPC_LeopardFX)
	float Env = 0.f;
	if (bActive)
	{
		const float T = Now - AlertStart;
		Env = FMath::Clamp(T / 0.25f, 0.f, 1.f) * (0.9f + 0.1f * FMath::Sin(T * 6.f));
	}
	else if (Now - AlertEnd < 0.6f)
	{
		Env = 1.f - (Now - AlertEnd) / 0.6f;
	}
	// the case lid takes the alert colour (kept dark so its text stays readable) and the light comes from it
	if (UMaterialInstanceDynamic* Lid = LidMID)
	{
		const FLinearColor Want = FMath::Lerp(LidOrig, Col * 0.12f, FMath::Clamp(Env, 0.f, 1.f));
		FLinearColor Have;
		Lid->GetVectorParameterValue(FHashedMaterialParameterInfo(TEXT("Color")), Have);
		if (!Have.Equals(Want, 1e-3f)) Lid->SetVectorParameterValue(TEXT("Color"), Want);
	}
	Env *= FMath::Clamp(S.LightStrength, 0.f, 3.f);
	FVector LightPos = Anchor + FVector(0.f, 22.f, 4.f);
	if (Texts.Num() > 2 && Texts[2].Comp.IsValid()) LightPos = Texts[2].Comp->GetComponentLocation() + FVector(-2.f, 10.f, -3.f);   // lid centre, a little in front
	if (MPC && (Env > 0.f || LastLight != 0.f))
	{
		const FLinearColor L = Col * (0.9f * Env);
		UKismetMaterialLibrary::SetVectorParameterValue(GetWorld(), MPC, TEXT("AlertLight"), FLinearColor(L.R, L.G, L.B, 0.f));
		UKismetMaterialLibrary::SetVectorParameterValue(GetWorld(), MPC, TEXT("AlertLightPos"), FLinearColor(LightPos.X, LightPos.Y, LightPos.Z, 80.f));
		LastLight = Env;
	}

	// ---- neon glow: bloom on bright pixels only while the neon text is up
	if (UCineCameraComponent* Cam = CamComp.Get())
	{
		FPostProcessSettings& PP = Cam->PostProcessSettings;
		const bool bNeon = S.bTextFX && bAlertRunning && bAlertShown && S.NeonGlow > 0.f;
		PP.bOverride_BloomThreshold = true;
		PP.BloomThreshold = bNeon ? 1.0f : -1.f;
		PP.bOverride_BloomIntensity = true;
		PP.BloomIntensity = FMath::Max(FMath::Clamp(S.Bloom, 0.f, 8.f), bNeon ? 3.f * S.NeonGlow : 0.f);
	}
}

// ================================================================ sax: flies case -> hands and back (no teleport)
void ULeopardToolsSubsystem::SaxTick(float Now)
{
	UStaticMeshComponent* Case = CaseSax.Get();
	USkeletalMeshComponent* Sax = SaxMesh.Get();
	if (!Case || !Sax) return;
	const bool bShown = Sax->IsVisible();
	USceneComponent* Parent = Case->GetAttachParent();
	const FTransform Home = Parent ? CaseSaxRel * Parent->GetComponentTransform() : CaseSaxRel;
	// held upright: the case sax lies along X with the bell on the left; tip it so the bell points down
	const FQuat HeldRot = FQuat(FRotator(80.f, 0.f, 0.f)) * Home.GetRotation();
	auto HandsOf = [](USkeletalMeshComponent* M) { return 0.5f * (M->GetBoneLocation(TEXT("Wrist_L")) + M->GetBoneLocation(TEXT("Wrist_R"))); };
	UMaterialInterface* Empty = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Materials/MI_Empty.MI_Empty"));
	auto SaxInHands = [&](bool bVisible)
	{
		for (int32 m = 0; m < SaxMats.Num(); ++m) Sax->SetMaterial(m, bVisible ? SaxMats[m] : Empty);
		TArray<USceneComponent*> SK;
		Sax->GetChildrenComponents(false, SK);
		for (USceneComponent* K : SK)
		{
			if (USkeletalMeshComponent* O = Cast<USkeletalMeshComponent>(K)) { for (int32 m = 0; m < SaxOutlineMats.Num(); ++m) O->SetMaterial(m, bVisible ? SaxOutlineMats[m] : Empty); }
		}
	};
	if (bShown) LastHands = HandsOf(Sax);

	const bool bCan = Settings.bSmoothPoses && Now > 2.f && Empty && SaxMats.Num() > 0;
	if (bCan && bShown && !bSaxWasShown)
	{
		SaxFlight = 1; SaxFlightStart = Now; SaxFrom = Home;
		SaxInHands(false);
		LogLine(TEXT("Sax: case -> hands"));
	}
	else if (bCan && !bShown && bSaxWasShown)
	{
		if (SaxFlight == 1) SaxInHands(true);
		SaxFlight = 2; SaxFlightStart = Now;
		SaxFrom = FTransform(HeldRot, LastHands, Home.GetScale3D());
		LogLine(TEXT("Sax: hands -> case"));
	}
	bSaxWasShown = bShown;
	if (SaxFlight == 0) return;

	const float Dur = 0.5f;
	const float A = FMath::Clamp((Now - SaxFlightStart) / Dur, 0.f, 1.f);
	const float E = FMath::SmoothStep(0.f, 1.f, A);
	const FVector ToLoc = SaxFlight == 1 ? (bShown ? HandsOf(Sax) : LastHands) : Home.GetLocation();
	const FQuat ToRot = SaxFlight == 1 ? HeldRot : Home.GetRotation();
	if (A < 1.f)
	{
		const FVector Loc = FMath::Lerp(SaxFrom.GetLocation(), ToLoc, E) + FVector(0.f, 6.f, 14.f * FMath::Sin(PI * A));
		const FQuat Rot = FQuat::Slerp(SaxFrom.GetRotation(), ToRot, E);
		Case->SetWorldTransform(FTransform(Rot, Loc, Home.GetScale3D()));
		if (!Case->IsVisible()) Case->SetVisibility(true, true);
		return;
	}
	// landed
	Case->SetRelativeTransform(CaseSaxRel);
	if (SaxFlight == 1)
	{
		Case->SetVisibility(false, true);
		SaxInHands(true);
		// little sparkle where it lands so the hand-off reads as a catch
		for (int32 i = 0; i < 14 && Particles.Num() < 500; ++i)
		{
			FLeoParticle P;
			P.P = ToLoc + FVector(FMath::FRandRange(-6.f, 6.f), FMath::FRandRange(6.f, 12.f), FMath::FRandRange(-8.f, 8.f));
			P.V = FVector(FMath::FRandRange(-20.f, 20.f), 0.f, FMath::FRandRange(-5.f, 20.f));
			P.R = FRotator(0.f, 0.f, 45.f);
			P.RV = FRotator(0.f, 0.f, FMath::FRandRange(-90.f, 90.f));
			const float Sz = FMath::FRandRange(1.2f, 2.2f);
			P.Size = FVector(0.1f, Sz, Sz);
			P.C = FLinearColor(1.f, 0.85f, 0.4f);
			P.Born = Now; P.Life = FMath::FRandRange(0.4f, 0.7f); P.Glow = 4.f; P.bSparkle = true;
			Particles.Add(P);
		}
	}
	SaxFlight = 0;
}
// ================================================================ poses (changes 1 + 2)
void ULeopardToolsSubsystem::SetupPoses()
{
	AActor* A = SignActor.Get();
	if (!A) return;
	Pose = MakeShared<FLeoPoseData>();
	TInlineComponentArray<USkeletalMeshComponent*> Sks(A);
	const TCHAR* Mains[] = { TEXT("Mascot_Leopard_Base"), TEXT("SK_Leopard_Sax"), TEXT("SK_LeopardMascot_Sign") };
	for (const TCHAR* M : Mains)
	{
		for (USkeletalMeshComponent* C : Sks)
		{
			if (C->GetName() != M) continue;
			FLeoRig R;
			R.Main = C;
			R.bShown = C->IsVisible();
			Pose->Rigs.Add(R);
		}
	}
	for (USkeletalMeshComponent* C : Sks)
	{
		int32 Rig = INDEX_NONE;
		bool bMain = false;
		for (int32 r = 0; r < Pose->Rigs.Num(); ++r)
		{
			if (Pose->Rigs[r].Main.Get() == C) { Rig = r; bMain = true; }
			else if (C->GetAttachParent() == Pose->Rigs[r].Main.Get()) { Rig = r; }
		}
		if (Rig == INDEX_NONE) continue;
		// fresh animation every frame: update-rate optimisation reuses/interpolates the last pose (which holds our
		// changes) and the head turns built up until the eyes went behind the face
		C->bEnableUpdateRateOptimizations = false;
		C->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		LogLine(FString::Printf(TEXT("Pose hook %s: leader=%d uro=%d"), *C->GetName(), C->LeaderPoseComponent.IsValid() ? 1 : 0, C->bEnableUpdateRateOptimizations ? 1 : 0));
		FLeoCompData D;
		D.Comp = C;
		D.Rig = Rig;
		D.bMain = bMain;
		D.Handle = C->RegisterOnBoneTransformsFinalizedDelegate(FOnBoneTransformsFinalizedMultiCast::FDelegate::CreateUObject(
			this, &ULeopardToolsSubsystem::OnBonesFinalized, TWeakObjectPtr<USkeletalMeshComponent>(C)));
		Pose->Comps.Add(D);
	}
	LogLine(FString::Printf(TEXT("Poses: %d rigs, %d meshes hooked"), Pose->Rigs.Num(), Pose->Comps.Num()));
}

void ULeopardToolsSubsystem::PoseTick(float Now, float Dt)
{
	if (!Pose.IsValid()) return;
	FLeoPoseData& P = *Pose;

	// ---- which pose is showing; start a blend when it changes
	for (int32 r = 0; r < P.Rigs.Num(); ++r)
	{
		FLeoRig& R = P.Rigs[r];
		USkeletalMeshComponent* M = R.Main.Get();
		if (!M) continue;
		const bool bShown = M->IsVisible();
		UAnimSingleNodeInstance* SN = M->GetSingleNodeInstance();
		UObject* Asset = SN ? SN->GetAnimationAsset() : nullptr;
		if (bShown && !R.bShown && Now > 2.f)
		{
			// pick the pose that was showing before (any other rig, newest snapshot)
			int32 Src = INDEX_NONE; float Best = -1000.f;
			for (int32 o = 0; o < P.Rigs.Num(); ++o)
			{
				if (o != r && P.Rigs[o].Snap.Num() > 0 && P.Rigs[o].LastShown > Best) { Best = P.Rigs[o].LastShown; Src = o; }
			}
			if (Src != INDEX_NONE && Now - Best < 1.f)
			{
				R.From.Reset();
				for (int32 i = 0; i < P.Rigs[Src].SnapNames.Num(); ++i) R.From.Add(P.Rigs[Src].SnapNames[i], P.Rigs[Src].Snap[i]);
				R.TransStart = Now;
				LogLine(FString::Printf(TEXT("Pose blend %s -> %s"), *P.Rigs[Src].Main->GetName(), *M->GetName()));
			}
		}
		else if (bShown && R.bShown && Asset && R.LastAsset.IsValid() && Asset != R.LastAsset.Get() && R.Snap.Num() > 0)
		{
			R.From.Reset();
			for (int32 i = 0; i < R.SnapNames.Num(); ++i) R.From.Add(R.SnapNames[i], R.Snap[i]);
			R.TransStart = Now;
			LogLine(FString::Printf(TEXT("Pose blend on %s: new animation %s"), *M->GetName(), *Asset->GetName()));
		}
		R.LastAsset = Asset;
		R.bShown = bShown;
		if (bShown) R.LastShown = Now;
	}

	// ---- idle variety: pick a little behaviour every few seconds (about a 20 s cycle with blinks)
	const bool bIdle = Settings.bIdleVariety && !bAlertRunning;
	P.Weight = FMath::FInterpTo(P.Weight, bIdle ? 1.f : 0.f, Dt, 3.f);
	if (Now >= P.BehaviorEnd)
	{
		// after every move he rests a while (he said it moved all the time); GForceB is test-only
		const bool bRest = GForceB == -1 || (GForceB == -2 && P.LastBehavior >= 0 && P.LastBehavior != 100);
		P.TYaw = P.TTilt = P.TNod = P.TChest = P.TBrow = P.TEyeX = 0.f;
		P.bNodding = false;
		int32 B = -1;
		if (!bRest)
		{
			do { B = P.Rand.RandRange(0, 8); } while (B == P.LastBehavior);
			if (P.Rand.FRand() < 0.3f) B = 4;   // a few nods is the most common move
			if (GForceB >= 0) B = GForceB;
			switch (B)
			{
			case 0: P.TYaw = 12.f; break;                         // look to his right (screen left)
			case 1: P.TYaw = -12.f; break;                         // look to screen right
			case 2: P.TYaw = -16.f; P.TNod = -4.f; P.TBrow = 1.f; break;   // check on the Ghost
			case 3: P.TTilt = (P.Rand.FRand() < 0.5f) ? 11.f : -11.f; P.TBrow = 0.5f; break;      // curious head tilt
			case 4: P.bNodding = true; P.NodPhase = Now; break;                   // a few nods
			case 5: P.TNod = -9.f; P.TBrow = 1.f; break;                          // look up
			case 6: P.TChest = -5.f; P.TNod = -6.f; break;                        // stretch back
			case 7: P.TBrow = 1.f; break;                                         // eyebrows at chat
			case 8: P.TYaw = (P.Rand.FRand() < 0.5f) ? 7.f : -7.f; P.TTilt = 5.f; break;   // small glance
			}
			P.LastBehavior = B;
		}
		P.BehaviorEnd = Now + (bRest ? P.Rand.FRandRange(5.f, 10.f) : P.Rand.FRandRange(1.8f, 3.f));
		if (bRest) P.LastBehavior = 100;
		if (B == 2) GhostHop();
	}
	const float K = 1.f - FMath::Exp(-Dt * 4.f);
	P.Yaw += (P.TYaw - P.Yaw) * K;
	P.Tilt += (P.TTilt - P.Tilt) * K;
	const float NodT = Now - P.NodPhase;   // 3 nods in ~1.9 s, then still
	P.Nod += ((P.bNodding && NodT < 1.9f ? 7.f * FMath::Sin(NodT * 2.f * PI * 1.6f) : P.TNod) - P.Nod) * FMath::Min(1.f, (P.bNodding ? 4.f : 1.f) * K);
	P.Chest += (P.TChest - P.Chest) * K;
	P.Brow += (P.TBrow - P.Brow) * (1.f - FMath::Exp(-Dt * 8.f));
	P.EyeX += (P.TEyeX - P.EyeX) * (1.f - FMath::Exp(-Dt * 10.f));
	// blinks (also during alerts)
	if (Now >= P.NextBlink)
	{
		P.BlinkStart = Now;
		P.bDoubleBlink = P.Rand.FRand() < 0.2f;
		P.NextBlink = Now + P.Rand.FRandRange(2.5f, 5.5f);
	}
	const float Bt = Now - P.BlinkStart;
	auto BlinkCurve = [](float t) { return (t >= 0.f && t < 0.16f) ? FMath::Sin(PI * t / 0.16f) : 0.f; };
	P.Blink = Settings.bIdleVariety ? FMath::Max(BlinkCurve(Bt), P.bDoubleBlink ? BlinkCurve(Bt - 0.25f) : 0.f) : 0.f;
}

static void RotateSubtree(TArray<FTransform>& CS, const TArray<TArray<int32>>& Kids, int32 B, const FQuat& R, const FVector* PivotIn = nullptr)
{
	if (!CS.IsValidIndex(B)) return;
	const FVector Pivot = PivotIn ? *PivotIn : CS[B].GetLocation();
	TArray<int32, TInlineAllocator<64>> Stack;
	Stack.Add(B);
	while (Stack.Num())
	{
		const int32 D = Stack.Pop(EAllowShrinking::No);
		if (!CS.IsValidIndex(D)) continue;
		CS[D].SetLocation(Pivot + R.RotateVector(CS[D].GetLocation() - Pivot));
		CS[D].SetRotation((R * CS[D].GetRotation()).GetNormalized());
		if (Kids.IsValidIndex(D)) Stack.Append(Kids[D]);
	}
}

static void OffsetSubtree(TArray<FTransform>& CS, const TArray<TArray<int32>>& Kids, int32 B, const FVector& O)
{
	if (!CS.IsValidIndex(B)) return;
	TArray<int32, TInlineAllocator<16>> Stack;
	Stack.Add(B);
	while (Stack.Num())
	{
		const int32 D = Stack.Pop(EAllowShrinking::No);
		if (!CS.IsValidIndex(D)) continue;
		CS[D].AddToTranslation(O);
		if (Kids.IsValidIndex(D)) Stack.Append(Kids[D]);
	}
}

void ULeopardToolsSubsystem::OnBonesFinalized(TWeakObjectPtr<USkeletalMeshComponent> CompPtr)
{
	USkeletalMeshComponent* Comp = CompPtr.Get();
	UWorld* World = GetWorld();
	if (!Comp || !Pose.IsValid() || !World) return;
	FLeoPoseData& P = *Pose;
	FLeoCompData* D = P.Comps.FindByPredicate([Comp](const FLeoCompData& X) { return X.Comp.Get() == Comp; });
	if (!D || !P.Rigs.IsValidIndex(D->Rig)) return;
	TArray<FTransform>& CS = const_cast<TArray<FTransform>&>(Comp->GetComponentSpaceTransforms());
	if (CS.Num() == 0) return;

	// bone names / children, rebuilt if the mesh changes
	if (D->NumBones != CS.Num())
	{
		D->NumBones = CS.Num();
		D->Names.SetNum(CS.Num());
		D->Kids.Reset();
		D->Kids.SetNum(CS.Num());
		D->Par.Init(INDEX_NONE, CS.Num());
		D->Index.Reset();
		for (int32 i = 0; i < CS.Num(); ++i) { D->Names[i] = Comp->GetBoneName(i); D->Index.Add(D->Names[i], i); }
		for (int32 i = 0; i < CS.Num(); ++i)
		{
			const FName Parent = Comp->GetParentBone(D->Names[i]);
			if (const int32* Pi = D->Index.Find(Parent)) { if (*Pi != i) { D->Kids[*Pi].Add(i); D->Par[i] = *Pi; } }
		}
	}
	FLeoRig& R = P.Rigs[D->Rig];
	const float Now = World->GetTimeSeconds();

	// When the animation didn't re-evaluate this frame the buffer still holds what we wrote last time;
	// start from the untouched pose again, or the head turns pile up (seen as huge turns + eyes vanishing).
	if (D->LastOut.Num() == CS.Num() && D->LastIn.Num() == CS.Num())
	{
		bool bStale = true;
		for (int32 k = 0; k < CS.Num(); ++k)
		{
			if (!CS[k].Equals(D->LastOut[k], 1e-5f)) { bStale = false; break; }
		}
		if (bStale && GDbgStale) CS = D->LastIn;
	}
	D->LastIn = CS;

	// 1) blend from the previous pose
	const float Ta = (Now - R.TransStart) / GTransDur;
	if (Settings.bSmoothPoses && Ta >= 0.f && Ta < 1.f && R.From.Num() > 0)
	{
		// blend each bone relative to its parent (component-space blending pulled the eyeballs through the head)
		const float W = FMath::SmoothStep(0.f, 1.f, Ta);
		const TArray<FTransform> Orig = CS;
		for (int32 i = 0; i < CS.Num(); ++i)
		{
			const int32 Pa = D->Par.IsValidIndex(i) ? D->Par[i] : INDEX_NONE;
			FTransform L = (Pa != INDEX_NONE && Pa < i) ? Orig[i].GetRelativeTransform(Orig[Pa]) : Orig[i];
			if (const FTransform* F = R.From.Find(D->Names[i]))
			{
				L.SetLocation(FMath::Lerp(F->GetLocation(), L.GetLocation(), W));
				L.SetRotation(FQuat::Slerp(F->GetRotation(), L.GetRotation(), W).GetNormalized());
				L.SetScale3D(FMath::Lerp(F->GetScale3D(), L.GetScale3D(), W));
			}
			CS[i] = (Pa != INDEX_NONE && Pa < i) ? L * CS[Pa] : L;
		}
	}

	// 2) idle variety on top (mascot faces +Y, up is +Z)
	auto Bone = [D](const TCHAR* N) { const int32* I = D->Index.Find(FName(N)); return I ? *I : INDEX_NONE; };
	const float Wt = P.Weight;
	if (Wt > 0.001f)
	{
		auto Q = [](float TiltDeg, float YawDeg, float NodDeg) { return FQuat(FRotator(TiltDeg, YawDeg, NodDeg)); };
		if (FMath::Abs(P.Chest) > 0.01f) RotateSubtree(CS, D->Kids, Bone(TEXT("Chest_M")), Q(0.f, 0.f, P.Chest * Wt));
		// the mesh also has a second face chain (Mascot1 > head > Eyes_white / glassess / eyebrows) that
		// Artdeck's animation moves too; turn it with the same pivot or the face turns away from its eyes
		const int32 NeckB = Bone(TEXT("Neck_M")), HeadB = Bone(TEXT("Head_M")), Face2 = Bone(TEXT("head"));
		if (GDbgPivot != 0 && GDbgRot)
		{
			// one rigid turn for the whole head + face + eyes (splitting it between neck and head let the
			// eyes out-turn the face and sink into it)
			const int32 PB = GDbgPivot == 2 ? Bone(TEXT("Chest_M")) : NeckB;
			if (CS.IsValidIndex(PB))
			{
				const FVector Pv = CS[PB].GetLocation();
				const float Amt = GDbgPivot == 2 ? 0.8f : 1.f;
				RotateSubtree(CS, D->Kids, PB, Q(P.Tilt * Amt * Wt, P.Yaw * Amt * Wt, P.Nod * Amt * Wt), &Pv);
			}
		}
		if (GDbgPivot == 0 && GDbgRot && CS.IsValidIndex(NeckB))
		{
			const FVector Pv = CS[NeckB].GetLocation();
			const FQuat Rq = Q(P.Tilt * 0.4f * Wt, P.Yaw * 0.4f * Wt, P.Nod * 0.4f * Wt);
			RotateSubtree(CS, D->Kids, NeckB, Rq, &Pv);
			if (GDbgFace2 && CS.IsValidIndex(Face2)) RotateSubtree(CS, D->Kids, Face2, Rq, &Pv);
		}
		if (GDbgPivot == 0 && GDbgRot && CS.IsValidIndex(HeadB))
		{
			const FVector Pv = CS[HeadB].GetLocation();
			const FQuat Rq = Q(P.Tilt * 0.6f * Wt, P.Yaw * 0.6f * Wt, P.Nod * 0.6f * Wt);
			RotateSubtree(CS, D->Kids, HeadB, Rq, &Pv);
			if (GDbgFace2 && CS.IsValidIndex(Face2)) RotateSubtree(CS, D->Kids, Face2, Rq, &Pv);
		}
		if (GDbgBrow && P.Brow > 0.01f)
		{
			const FVector Up = FVector(0, 0, 0.45f * P.Brow * Wt);
			for (const TCHAR* N : { TEXT("Eyebrow_L_1"), TEXT("Eyebrow_R_1"), TEXT("eyebrows") })
				OffsetSubtree(CS, D->Kids, Bone(N), Up);
		}
		// no eye moves or blinks of our own: Artdeck's animation already blinks, and squashing/shifting the eye
		// bones hid the eyes behind the glasses (his report Nov 29, confirmed in test frames)
	}

	D->LastOut = CS;

	// 3) remember the final pose of the visible main mesh (source for the next blend)
	if (D->bMain && Comp->IsVisible())
	{
		R.SnapNames = D->Names;
		R.Snap.SetNum(CS.Num());
		for (int32 i = 0; i < CS.Num(); ++i)
		{
			const int32 Pa = D->Par.IsValidIndex(i) ? D->Par[i] : INDEX_NONE;
			R.Snap[i] = (Pa != INDEX_NONE && Pa < i) ? CS[i].GetRelativeTransform(CS[Pa]) : CS[i];   // parent-relative
		}
	}
}
