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
#include "Animation/AnimSequence.h"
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
#include "ProceduralMeshComponent.h"
#include "HAL/IConsoleManager.h"
#include "AnimationRuntime.h"

// confetti from the case + case growth (his ask Nov 30); test scripts tune them with "dbg <key> <value>"
static float GConfettiSpan = 14.f;   // sax alerts: shots spread over this many seconds (their music is ~15.5 s)
static float GCaseStep = 0.10f;      // sax alerts: the case grows this much per confetti shot
// his pick Dec 11: a gifted sub counts by its price for confetti / case growth (Tier 2 = 2 subs, Tier 3 = 5)
static int32 GiftValue(int32 Tier) { return Tier == 3 ? 5 : (Tier == 2 ? 2 : 1); }
static float GMouthZ = 0.28f;        // where the confetti leaves the case: share of the case's height from the floor
static int32 GShotN = 80;            // confetti pieces per shot
static float GCaseEdge = 2.f;        // gap kept between the growing case and the edge of the picture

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
	// look-hold (his ask Nov 30): Artdeck's idle loop is measured once (eye speed per slice of the loop); the still
	// stretches between head moves then play slower so he looks at each spot longer, the moves keep their speed
	TWeakObjectPtr<UObject> DwellSeq;
	float DwellLen = 0.f;
	TArray<float> DwellSum, DwellSumE, DwellRate;
	TArray<int32> DwellCnt;
	bool bDwellReady = false;
	float DwellLastPos = -1.f;
	FVector DwellLastEye = FVector::ZeroVector, DwellLastHead = FVector::ZeroVector;
	float MicroYaw = 0.f, MicroTilt = 0.f, MicroNod = 0.f;   // small constant sway so he is never frozen
	// head + face pose recorded from one pass of the loop (relative to Chest_M), replayed on the head's own clock
	TArray<FName> HeadNames;
	TArray<FTransform> HeadCache;   // [bin * HeadNames.Num() + k]
	TArray<bool> HeadHave;
	float HeadPos = -1.f, HeadW = 0.f;
};
static const float GHeadBin = 1.f / 60.f;
static float GDwell = 2.2f;     // how much longer he holds a spot; 2.2 measures as twice (his ask Nov 30) since the
                                // edges of each head turn stay at full speed
static float GMicro = 1.f;      // micro-movement strength (degrees-ish)
static const float GDwellBin = 0.05f;

// Santa hat (his ask Nov 30), in the mesh's own units (head top 14.6, glasses ~12.9, head ~7 wide); tunable from test scripts
static float GHatZ = 13.35f;     // brim height (component units, rest pose)
static float GHatY = -0.55f;     // brim centre front/back (the head's centre sits behind the bone)
static float GHatTilt = 12.f;    // degrees the hat leans back
static float GHatRoll = 6.f;     // degrees it leans to his left (picture right)
static float GHatSize = 1.f;     // overall size
static float GHatLine = 0.09f;   // black outline width (component units)
static float GHatFlop = 1.f;     // how far the tip droops
static int32 GHatGen = 0;        // bumped when a tunable changes -> rebuild
static float GHatSignBack = 1.8f;  // sign pose: hat pushed this far back on his head (band behind the board)
static float GHatSignTilt = 12.f;  // sign pose: and leaning this much further back
static float GFlightDur = 0.8f;    // Dec 9 (2): sign fly in/out (up behind the lid, forward, into his hands)
static float GGlowRamp = 0.5f;     // Dec 9 (3): sign glow fade in / out once it is in / leaves his hands
static float GFlightClear = 1.0f;  // board bottom this far above the lid top before it comes forward
static float GHatNear = 0.15f;   // his rule Dec 1: hat only goes back once the sign is near his head: it then slides back over
static float GHatFar = 7.5f;     // GHatNear s once the board centre is within GHatFar of Head_M (mesh units; held = ~5.3..6)
static bool GHatOn = false;      // hat showing (set by HatTick)
// Christmas outfit (his ask Dec 1): fur cuff on each shin at the boot top (rest-pose units; shin 1.0..1.9, ~0.62 x 0.6 radius;
// MI_Xmas_* paint the boot brown below rest height 1.5)
static float GCuffZ = 1.55f;     // cuff centre height
static float GCuffR = 0.72f;     // ring radius (shin ~0.62)
static float GCuffTube = 0.21f;  // fur thickness
static int32 GXmasGen = 0;

static const float GTransDur = 0.45f;

// test-only switches (LeopardTest.cpp "dbg <key> <value>" / "behave <n>")
static int32 GForceB = -2;   // -2 random, -1 rest, 0..8 hold that idle move
static bool GDbgRot = true, GDbgBrow = true, GDbgFace2 = false, GDbgStale = true;
static int32 GDbgPivot = 1;   // 0 neck 40% + head 60%, 1 whole turn at the neck, 2 whole turn at the chest
void LeoSetDebug2(const FString& Key, float V);
void LeoSetDebug(const FString& Key, float V)
{
	LeoSetDebug2(Key, V);
	if (Key == TEXT("behave")) GForceB = (int32)V;
	else if (Key == TEXT("rot")) GDbgRot = V != 0.f;
	else if (Key == TEXT("brow")) GDbgBrow = V != 0.f;
	else if (Key == TEXT("face2")) GDbgFace2 = V != 0.f;
	else if (Key == TEXT("stale")) GDbgStale = V != 0.f;
	else if (Key == TEXT("pivot")) GDbgPivot = (int32)V;
	else if (Key == TEXT("dwell")) GDwell = FMath::Max(1.f, V);
	else if (Key == TEXT("micro")) GMicro = FMath::Max(0.f, V);
	else if (Key == TEXT("hatz")) { GHatZ = V; ++GHatGen; }
	else if (Key == TEXT("haty")) { GHatY = V; ++GHatGen; }
	else if (Key == TEXT("hattilt")) { GHatTilt = V; ++GHatGen; }
	else if (Key == TEXT("hatroll")) { GHatRoll = V; ++GHatGen; }
	else if (Key == TEXT("hatsize")) { GHatSize = FMath::Max(0.3f, V); ++GHatGen; }
	else if (Key == TEXT("hatline")) { GHatLine = FMath::Max(0.f, V); ++GHatGen; }
	else if (Key == TEXT("hatflop")) { GHatFlop = V; ++GHatGen; }
	else if (Key == TEXT("hatsignback")) { GHatSignBack = V; ++GHatGen; }
	else if (Key == TEXT("hatsigntilt")) { GHatSignTilt = V; ++GHatGen; }
	else if (Key == TEXT("hatnear")) GHatNear = V;
	else if (Key == TEXT("hatfar")) GHatFar = V;
	else if (Key == TEXT("cuffz")) { GCuffZ = V; ++GXmasGen; }
	else if (Key == TEXT("cuffr")) { GCuffR = V; ++GXmasGen; }
	else if (Key == TEXT("cufftube")) { GCuffTube = V; ++GXmasGen; }
}

// ================================================================ helpers
int32 GLeoWriteRetried = 0;   // test report: writes that had to wait and try again
static FString GLeoLogPending, GLeoLogPath;
static void LeoFlushLog();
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
	// a write can fail for seconds while something else holds the file (test runs lost lines, Dec 3): lines wait and go
	// out with the next write that works (FlushWrites tries again every half second)
	GLeoLogPath = Path;
	GLeoLogPending += Stamp + Line + LINE_TERMINATOR;
	LeoFlushLog();
}

static void LeoFlushLog()
{
	if (GLeoLogPending.IsEmpty() || GLeoLogPath.IsEmpty()) return;
	if (FFileHelper::SaveStringToFile(GLeoLogPending, *GLeoLogPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append))
	{
		GLeoLogPending.Reset();
		return;
	}
	++GLeoWriteRetried;
	if (GLeoLogPending.Len() > 200000) GLeoLogPending.RightInline(100000);   // never grow without end
}

void ULeopardToolsSubsystem::FlushWrites(float Now)
{
	if (Now < NextFlush) return;
	NextFlush = Now + 0.5f;
	LeoFlushLog();
	if (bLastDirty) SaveLastAlert();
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
	FlushWrites(Now);
	GiftHoldTick(Now);
	TrackAlerts(Now);
	SpeechTick(Now);
	SoundTick(Now);
	GhostTick(Now);
	TextTick(Now, Dt);
	FxTick(Now, Dt);
	PoseTick(Now, Dt);
	HatTick();
	XmasTick();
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
			if (!RecentBombProp && N.StartsWith(TEXT("recentgiftbomb"))) RecentBombProp = CastField<FBoolProperty>(*It);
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
			QueueDropped = LastQueueKeys.Num() - Kept;   // items Artdeck took off the front = alerts it finished
			LastQueueKeys = Keys;
			// a test gift from the menu right after a test bomb: lift Artdeck's "skip the bomb's follow-up gifts"
			if (MenuGiftsPending > 0 && RecentBombProp && H.Num() > 0 && RecentBombProp->GetPropertyValue_InContainer(LSA))
			{
				const uint8* Front = H.GetRawPtr(0);
				const FString R0 = PropString(PRecip, Front);
				if (!R0.IsEmpty() && !R0.Equals(PropString(PUser, Front), ESearchCase::IgnoreCase) && PropInt(PGift, Front) <= 1)
				{
					RecentBombProp->SetPropertyValue_InContainer(LSA, false);
					--MenuGiftsPending;
					LogLine(TEXT("Menu gift after a test bomb: Artdeck's follow-up skip lifted so it shows"));
				}
			}
			if (H.Num() == 0) MenuGiftsPending = 0;
			auto Parse = [&](const uint8* Item, const FString& Id, bool bLog) -> FLeoAlert
			{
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
				A.Months = (int32)Months;
				A.Recip = Recip;
				const FString TL = Type.ToLower();
				if (A.Bits > 0 || TL.Contains(TEXT("cheer"))) A.Kind = 5;
				else if (bBomb || A.Count > 1 || TL.Contains(TEXT("bomb"))) A.Kind = 4;
				// Artdeck's gift event type (1) with one sub and no recipient: a 1-sub community gift note that came through
				// on its own (its real gift never followed within 4 s). It was read as a "NEW SUB" before (Dec 3).
				// Not when it has months: a GIFTED RESUB (someone gifted this user a sub, the user shares it with their months)
				// also comes as type 1 with no recipient. His report Dec 4: Weridogirl34's 65-month resub (gifted by mickeytibbs)
				// showed "GIFTED A SUB" with Weridogirl34 as the gifter -> it is her resub (kind 2).
				else if (Type == TEXT("1") && Recip.IsEmpty() && !bResub && Months <= 1) A.Kind = 3;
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
				if (bLog)
					LogLine(FString::Printf(TEXT("Queued: id=%s type=%s user=%s tier=%s months=%lld bits=%d gifts=%d resub=%d bomb=%d recip=%s -> kind %d tier %d"),
						*Id, *Type, *A.Name, *TierS, Months, A.Bits, A.Count, bResub, bBomb, *Recip, A.Kind, A.Tier));
				return A;
			};
			for (int32 i = Kept; i < H.Num(); ++i)
			{
				Pending.Add(Parse(H.GetRawPtr(i), Keys[i], true));
				if (Pending.Num() > 30) Pending.RemoveAt(0);
			}
			// the item Artdeck is playing (or plays next) is always the front of its queue: read the alert from there
			// (our own copy drifts when Artdeck drops a bomb's follow-up gifts in one go)
			bHaveFront = H.Num() > 0;
			if (bHaveFront) QueueFront = Parse(H.GetRawPtr(0), Keys[0], false);
		}
	}

	if (!bUseSignatureFallback && LSA && RunningProp)
	{
		const bool bRunning = RunningProp->GetPropertyValue_InContainer(LSA);
		// Artdeck finished one and started the next inside the same frame (its 0.2 s queue timer fired right after
		// our skip-ahead ended the last one): we never see "not running", so close the old alert here, or the
		// skip-ahead carries on and eats the new alert (lost the 3rd queued alert, Nov 29)
		if (bRunning && bAlertRunning && QueueDropped > 0)
		{
			LogLine(TEXT("Next alert started in the same frame the last one ended"));
			OnAlertEnd(Now);
		}
		QueueDropped = 0;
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
	if (bSpeechAlert) { Current.Kind = bAdSign ? 7 : 6; Current.Months = bAdSign ? AdShowMin : 0; }   // our speech / ads sign (Artdeck's queue is empty, its running flag is ours)
	else
	{
		if (Pending.Num() > 0) { Current = Pending[0]; Pending.RemoveAt(0); }
		if (bHaveFront) Current = QueueFront;
	}
	bNextFromQueue = false;
	bAlertShown = false;   // confetti, hop, light and neon wait until the sign or sax actually appears (SoundTick)
	bHeardSound = false; QuietSince = -1.f; SoundStart = -1.f; HeardTotal = 0.f;
	bFastForward = false;
	SetAlertClock(1.f);    // a new alert always starts on Artdeck's normal clock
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
	if (bAlertRunning && bAlertShown && !bPoseUp)
	{
		bAlertShown = false;
		bFastForward = false;
		bNextFromQueue = true;
		bHeardSound = false; QuietSince = -1.f; SoundStart = -1.f; HeardTotal = 0.f;
		AlertEnd = Now;
	}
	if (bAlertRunning && !bAlertShown && bPoseUp)
	{
		if (bNextFromQueue && (Pending.Num() > 0 || bHaveFront))
		{
			if (Pending.Num() > 0) { Current = Pending[0]; Pending.RemoveAt(0); }
			if (bHaveFront) Current = QueueFront;
			LogLine(FString::Printf(TEXT("Next queued alert: kind %d tier %d name %s"), Current.Kind, Current.Tier, *Current.Name));
		}
		bNextFromQueue = false;
		bAlertShown = true;
		RememberShown();
AlertStart = Now;
		if (Current.Kind == 6 || Current.Kind == 7)
		{
			// speech sign: no hop, no confetti (his pick list Dec 3: white sign, no sound, no confetti)
			// ads warning (Dec 11): the same, plus its own chime so nobody takes it for a sub alert
			ConfettiShots = 0; ConfettiDone = 0; ConfettiAt = -1.f; bConfettiSax = false;
			if (Current.Kind == 7) { AdsChime(); ++AdShown; LogLine(FString::Printf(TEXT("Ads sign up: %d min"), Current.Months)); }
			else LogLine(TEXT("Speech sign up"));
			VoiceCurN = 0;
		}
		else
		{
		VoiceAlertShown(Now);   // AFK mode (his ask Dec 6): the alert also speaks in his voice

		GhostHop();
		ConfettiAt = Now + 0.35f;
		// his ask Nov 30: one shot per 5 gifted subs / per 500 bits (at least one), spread evenly over the alert
		const bool bSax = SaxMesh.IsValid() && SaxMesh->IsVisible();
		// his pick Dec 11: gifted subs count by price (Tier 2 = 2 subs, Tier 3 = 5) for confetti and case growth;
		// capped at 20 shots (= a 100-sub Tier 1 bomb, the biggest before) so the case never outgrows the screen
		if (Current.Kind == 3 || Current.Kind == 4) ConfettiShots = FMath::Clamp(FMath::Max(1, Current.Count) * GiftValue(Current.Tier) / 5, 1, 20);
		else if (Current.Kind == 5) ConfettiShots = FMath::Max(1, Current.Bits / 500);
		else ConfettiShots = 1;
		ConfettiDone = 0;
		bConfettiSax = bSax;
		ConfettiStep = (bSax ? GConfettiSpan : 5.f) / FMath::Max(1, ConfettiShots);
		LogLine(FString::Printf(TEXT("Confetti: %d shot(s), every %.2f s, case grows %d"), ConfettiShots, ConfettiStep, bSax ? 1 : 0));
		}
	}

	const double Real = FPlatformTime::Seconds();
	const float Dt = FMath::Clamp(Now - LastSoundNow, 0.f, 0.1f);
	LastSoundNow = Now;
	// Artdeck's clock (sign + level Blueprints): 1 = his timing, ~0 = hold, 60 = skip ahead
	float Rate = 1.f;
	if (!bAlertRunning)
	{
		bFastForward = false;
		HeardTotal = 0.f;
	}
	else if (!bAlertShown)
	{
		// between queued alerts (back to sitting, Artdeck still waiting out its 16 s) or a swallowed gift: skip the wait
		HeardTotal = 0.f;
		if (bNextFromQueue || Now - AlertStart > 0.5f) Rate = 60.f;
	}
	else if (Settings.bEndWithSound && Current.Kind != 7)   // the ads sign's chime is ours: its timing is the sign's 6 s
	{
		// subs play ~0.4 s of sound, ~1.8 s of quiet, then the clip: only end after real sound and a longer quiet
		const float Level = (Real - LastEnvReal > 0.25 || Real - LevelChangedReal > 0.3) ? 0.f : SoundLevel;
		if (bFastForward) Rate = 60.f;
		else if (Level > 0.004f)
		{
			if (!bHeardSound) { SoundStart = Now; HoldStartReal = Real; }
			bHeardSound = true;
			HeardTotal += Dt;
			QuietSince = -1.f;
			// hold his pose while the sound plays (the sax music runs longer than Artdeck's 12 s); never stall forever
			if (Real - HoldStartReal < 30.0) Rate = 0.01f;
		}
		else if (bHeardSound)
		{
			if (QuietSince < 0.f) QuietSince = Now;
			else if (Now - QuietSince > 0.6f && HeardTotal >= 1.5f && Now - AlertStart >= 3.f && !VoiceHolds(Now))
			{
				LogLine(FString::Printf(TEXT("Sound ended (%.1f s long, alert up %.1f s): ending the alert"), QuietSince - SoundStart, Now - AlertStart));
				bFastForward = true;
				FastStartReal = Real;
				Rate = 60.f;
			}
		}
	}
	// AFK voice coming or playing: hold the alert (Artdeck's clock waits) until his voice is done
	if (bAlertRunning && bAlertShown && !bFastForward && VoiceHolds(Now)) Rate = 0.01f;
	SetAlertClock(Rate);
}

struct FLeoClockTick : public FTickFunction
{
	TWeakObjectPtr<ULeopardToolsSubsystem> Owner;
	virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override
	{
		if (ULeopardToolsSubsystem* O = Owner.Get()) O->ClockTick(DeltaTime);
	}
	virtual FString DiagnosticMessage() override { return TEXT("LeopardAlertClock"); }
};

void ULeopardToolsSubsystem::SetAlertClock(float Rate)
{
	UWorld* World = GetWorld();
	if (!ClockTickFn && World && World->PersistentLevel)
	{
		ClockTickFn = new FLeoClockTick();
		ClockTickFn->Owner = this;
		ClockTickFn->bCanEverTick = true;
		ClockTickFn->bStartWithTickEnabled = true;
		ClockTickFn->TickGroup = TG_PrePhysics;
		ClockTickFn->RegisterTickFunction(World->PersistentLevel);
		// the level Blueprint ticks (it has an empty Tick event) and would run its Delays first: we go before it
		if (ALevelScriptActor* LSA = World->GetLevelScriptActor()) LSA->PrimaryActorTick.AddPrerequisite(this, *ClockTickFn);
		if (AActor* SA = SignActor.Get()) SA->PrimaryActorTick.AddPrerequisite(this, *ClockTickFn);
		LogLine(TEXT("Alert clock ready"));
	}
	if (FMath::IsNearlyEqual(Rate, ClockRate, 1e-4f)) return;
	ClockRate = Rate;
	LogLine(FString::Printf(TEXT("Alert clock x%.2f"), Rate));
}

void ULeopardToolsSubsystem::ShutdownClock()
{
	if (!ClockTickFn) return;
	ClockTickFn->UnRegisterTickFunction();
	delete ClockTickFn;
	ClockTickFn = nullptr;
}

void ULeopardToolsSubsystem::ClockTick(float DeltaTime)
{
	UWorld* World = GetWorld();
	if (!World || ClockRate < 0.f || FMath::IsNearlyEqual(ClockRate, 1.f)) return;   // at 1x the engine runs them as usual
	FLatentActionManager& LAM = World->GetLatentActionManager();
	// first call this frame for each object wins; the engine's own call for it is then skipped this frame
	if (AActor* SA = SignActor.Get()) LAM.ProcessLatentActions(SA, DeltaTime * ClockRate);
	if (ALevelScriptActor* LSA = World->GetLevelScriptActor()) LAM.ProcessLatentActions(LSA, DeltaTime * ClockRate);
}

void ULeopardToolsSubsystem::OnAlertEnd(float Now)
{
	bAlertRunning = false;
	if (bReplayBombReset && Current.Kind == 4)
	{
		bReplayBombReset = false;
		ALevelScriptActor* LSA = GetWorld()->GetLevelScriptActor();
		if (LSA && RecentBombProp && RecentBombProp->GetPropertyValue_InContainer(LSA))
		{
			RecentBombProp->SetPropertyValue_InContainer(LSA, false);
			LogLine(TEXT("Replayed gift bomb done: Artdeck's skip-next-gift flag cleared (no real follow-up gifts)"));
		}
	}
	if (bAlertShown) AlertEnd = Now;   // a swallowed alert (gift after a bomb) leaves no light fade
	LogLine(FString::Printf(TEXT("Alert end after %.1f s"), Now - AlertStart));
}

FLinearColor ULeopardToolsSubsystem::SignWordsColor() const
{
	return FMath::Lerp(AlertColor(), FLinearColor::White, 0.15f);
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
	case 3: case 4:
		// his pick Dec 11: gifted Tier 2 / 3 subs take the sub colours (cyan / orange); Tier 1 gifts stay pink
		if (Current.Tier == 2) return FLinearColor(0.f, 0.9f, 1.f);
		if (Current.Tier == 3) return FLinearColor(1.f, 0.55f, 0.f);
		return FLinearColor(1.f, 0.05f, 0.45f);
	case 6: return FLinearColor(1.f, 1.f, 1.f);   // speech sign: white (his pick list Dec 3)
	case 7: return FLinearColor(1.f, 0.92f, 0.02f);   // ads warning: yellow (Dec 11), apart from the T3 orange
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

// ================================================================ replay the latest alert (his ask Dec 3)
FString ULeopardToolsSubsystem::FullNameOf(const FString& Name) const
{
	FString Stem = Name;
	const bool bCut = Stem.RemoveFromEnd(TEXT("...")) || Stem.RemoveFromEnd(TEXT("…")) || Stem.RemoveFromEnd(TEXT("-"));
	if (bCut && Stem.Len() >= 3)
	{
		for (int32 n = RecentNames.Num() - 1; n >= 0; --n)
		{
			if (RecentNames[n].Len() > Stem.Len() && RecentNames[n].StartsWith(Stem, ESearchCase::IgnoreCase)) return RecentNames[n];
		}
	}
	return Name;
}

FString ULeopardToolsSubsystem::LastAlertFile() const
{
	return (bTest ? TestOut : FPaths::ProjectSavedDir()) / TEXT("LeopardLastAlert.txt");   // test runs never touch his
}

// called the moment an alert really appears: the front of Artdeck's queue is that alert (swallowed gifts never get here)
void ULeopardToolsSubsystem::RememberShown()
{
	ALevelScriptActor* LSA = GetWorld()->GetLevelScriptActor();
	if (Current.Kind == 6 || bSpeechAlert) return;   // a speech sign is not an alert: F11 replays the alert before it
	if (!LSA || !QueueProp || !bHaveFront) return;
	FScriptArrayHelper H(QueueProp, QueueProp->ContainerPtrToValuePtr<void>(LSA));
	if (H.Num() == 0) return;
	FString Item;
	QueueProp->Inner->ExportTextItem_Direct(Item, H.GetRawPtr(0), nullptr, nullptr, PPF_None);
	if (Item.IsEmpty()) return;
	LastItem = Item;
	LastKind = Current.Kind;
	LastFullName = FullNameOf(Current.Name);
	switch (Current.Kind)
	{
	case 2: LastDesc = FString::Printf(TEXT("%s, %d months"), *LastFullName, Current.Months); break;
	case 3: LastDesc = FString::Printf(TEXT("%s, gifted a sub"), *LastFullName); break;
	case 4: LastDesc = FString::Printf(TEXT("%s, %d gifted subs"), *LastFullName, Current.Count); break;
	case 5: LastDesc = FString::Printf(TEXT("%s, %d bits"), *LastFullName, Current.Bits); break;
	default: LastDesc = FString::Printf(TEXT("%s, new sub"), *LastFullName); break;
	}
	bLastDirty = true;
	SaveLastAlert();
}

void ULeopardToolsSubsystem::SaveLastAlert()
{
	TArray<FString> Lines = { FString::FromInt(LastKind), LastFullName, LastDesc, LastItem };
	if (FFileHelper::SaveStringArrayToFile(Lines, *LastAlertFile(), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)) bLastDirty = false;
	else ++GLeoWriteRetried;   // FlushWrites tries again in half a second
}

void ULeopardToolsSubsystem::LoadLastAlert()
{
	TArray<FString> Lines;
	if (!FFileHelper::LoadFileToStringArray(Lines, *LastAlertFile()) || Lines.Num() < 4) return;
	LastKind = FCString::Atoi(*Lines[0]);
	LastFullName = Lines[1];
	LastDesc = Lines[2];
	LastItem = Lines[3];
}

int32 ULeopardToolsSubsystem::PendingWrites() const
{
	return (GLeoLogPending.IsEmpty() ? 0 : 1) + (bLastDirty ? 1 : 0);
}

FString ULeopardToolsSubsystem::ReplayLabel() const
{
	return LastItem.IsEmpty() ? FString(TEXT("Latest alert: none yet")) : TEXT("Latest alert: ") + LastDesc;
}

void ULeopardToolsSubsystem::ReplayLast()
{
	ALevelScriptActor* LSA = GetWorld() ? GetWorld()->GetLevelScriptActor() : nullptr;
	if (LastItem.IsEmpty()) { LastAction = TEXT("No alert to replay yet"); return; }
	if (!LSA || !QueueProp) { LastAction = TEXT("Can't replay: alert queue not found"); return; }
	FScriptArrayHelper H(QueueProp, QueueProp->ContainerPtrToValuePtr<void>(LSA));
	const bool bQueueWasEmpty = H.Num() == 0;
	const int32 Idx = H.AddValue();
	if (!QueueProp->Inner->ImportText_Direct(*LastItem, H.GetRawPtr(Idx), nullptr, PPF_None))
	{
		H.RemoveValues(Idx, 1);
		LastAction = TEXT("Can't replay: saved alert unreadable");
		LogLine(LastAction + TEXT(": ") + LastItem);
		return;
	}
	NoteName(LastFullName);   // so a long name shows in full again, also after a restart
	if (LastKind == 3) NoteMenuGift();   // a replayed single gift always shows, even right after a bomb
	if (LastKind == 4 && bQueueWasEmpty && !bAlertRunning && RecentBombProp && !RecentBombProp->GetPropertyValue_InContainer(LSA)) bReplayBombReset = true;
	LastAction = TEXT("Replaying: ") + LastDesc;
	LogLine(LastAction);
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
	if (!Sub.GiftRecipientUsername.IsEmpty()) NoteName(Sub.GiftRecipientUsername);   // full recipient name ("REDTROOPER478-" was cut)
	UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	const FString Gifter = Sub.Author.DisplayName.ToLower();
	// AFK mode (his ask Dec 6): a resub's own message is read out after the thanks (Artdeck's queue doesn't keep it)
	{
		const FString Msg = Sub.MessageBody.TrimStartAndEnd();
		if (!Msg.IsEmpty()) SubMessages.Add(Gifter, TPair<FString, float>(Msg, Now));   // only resub alerts read it
	}
	// his ask Dec 3: one gifted sub showed "NEW SUB (TIER 1)" first, then "GIFTED A SUB TO ...". Twitch sends a 1-sub
	// community-gift note (gift size 1, no recipient), then the real gift with the recipient (0.3-0.7 s later on Dec 2/3).
	// Hold the note back; the real gift replaces it. If no real gift comes within 4 s, the note shows after all.
	if (Sub.bWasGift && Sub.SubGiftSize == 1 && Sub.GiftRecipientUsername.IsEmpty())
	{
		if (const float* At = RecentRealGifts.Find(Gifter); At && Now - *At < 5.f)
		{
			LogLine(FString::Printf(TEXT("Gift note from %s dropped: its real gift already came"), *Sub.Author.DisplayName));
			return;
		}
		HeldGifts.Add({ Sub, Now });
		LogLine(FString::Printf(TEXT("Gift note from %s held: waiting for the gift with the recipient"), *Sub.Author.DisplayName));
		return;
	}
	if (Sub.bWasGift && !Sub.GiftRecipientUsername.IsEmpty())
	{
		RecentRealGifts.Add(Gifter, Now);
		for (int32 i = HeldGifts.Num() - 1; i >= 0; --i)
		{
			if (HeldGifts[i].Sub.Author.DisplayName.ToLower() == Gifter)
			{
				LogLine(FString::Printf(TEXT("Gift note from %s dropped: real gift to %s came %.2f s later"), *Sub.Author.DisplayName, *Sub.GiftRecipientUsername, Now - HeldGifts[i].At));
				HeldGifts.RemoveAt(i);
				break;
			}
		}
	}
	PassSub(Sub);   // Artdeck's OnSub, unchanged
}

void ULeopardToolsSubsystem::GiftHoldTick(float Now)
{
	for (int32 i = 0; i < HeldGifts.Num(); )
	{
		if (Now - HeldGifts[i].At >= 4.f)
		{
			const FTwitchSubscription Sub = HeldGifts[i].Sub;
			HeldGifts.RemoveAt(i);
			LogLine(FString::Printf(TEXT("Gift note from %s: no real gift came in 4 s, showing it"), *Sub.Author.DisplayName));
			PassSub(Sub);
			continue;
		}
		++i;
	}
	for (auto It = RecentRealGifts.CreateIterator(); It; ++It) { if (Now - It->Value > 10.f) It.RemoveCurrent(); }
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
static const float GMargin = 1.2f;

void ULeopardToolsSubsystem::SetupSignAndTexts()
{
	AActor* A = SignActor.Get();
	if (!A) return;
	static const TCHAR* Names[] = { TEXT("USERNAME"), TEXT("ACTION NAME"), TEXT("USERNAME_Case"), TEXT("Has Gifted"), TEXT("SUBS AMOUNT") };
	UMaterialInterface* NeonMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/LeopardTools/M_TextNeon.M_TextNeon"));
	UMaterialInterface* CardMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/LeopardTools/M_GlowCard.M_GlowCard"));
	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	// the sign's texts (and our board) hang off a pivot at the right-wrist socket, so the whole sign can fly
	if (USkeletalMeshComponent* SMp = SignMesh.Get())
	{
		UTextRenderComponent* U0 = FindCompNamed<UTextRenderComponent>(A, TEXT("USERNAME"));
		if (U0 && U0->GetAttachParent() == SMp)
		{
			SignSocket = U0->GetAttachSocketName();
			USceneComponent* Pv = NewObject<USceneComponent>(A, TEXT("LeopardSignPivot"));
			Pv->SetMobility(EComponentMobility::Movable);
			Pv->SetupAttachment(SMp, SignSocket);
			Pv->RegisterComponent();
			A->AddInstanceComponent(Pv);
			SignPivot = Pv;
			for (const TCHAR* N : { TEXT("USERNAME"), TEXT("ACTION NAME") })
			{
				if (UTextRenderComponent* T = FindCompNamed<UTextRenderComponent>(A, N)) T->AttachToComponent(Pv, FAttachmentTransformRules::KeepRelativeTransform);
			}
		}
		LogLine(FString::Printf(TEXT("Sign pivot: %d at socket %s"), SignPivot.IsValid(), *SignSocket.ToString()));
	}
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
			// 1 copy right behind the letters + 12 around them (2 rings): the font's own glow data only reaches a few
			// pixels (wider showed boxes), so the reach comes from the ring. Children of the text: they follow it.
			Info.HaloMID = UMaterialInstanceDynamic::Create(HaloMat, T);
			KeepAlive.Add(Info.HaloMID);
			for (int32 k = 0; k < 13; ++k)
			{
				UTextRenderComponent* H = NewObject<UTextRenderComponent>(A, *FString::Printf(TEXT("LeopardHalo_%s_%d"), *FString(Names[i]).Replace(TEXT(" "), TEXT("_")), k));
				H->SetupAttachment(T);
				H->SetFont(T->Font);
				H->SetHorizontalAlignment(T->HorizontalAlignment);
				H->SetVerticalAlignment(T->VerticalAlignment);
				H->SetXScale(T->XScale); H->SetYScale(T->YScale);
				H->SetHorizSpacingAdjust(T->HorizSpacingAdjust); H->SetVertSpacingAdjust(T->VertSpacingAdjust);
				H->SetWorldSize(T->WorldSize);
				H->SetCastShadow(false);
				H->SetTextMaterial(Info.HaloMID);
				H->SetVisibility(false);
				H->RegisterComponent();
				A->AddInstanceComponent(H);
				if (k == 0) Info.Halo = H; else Info.HaloRing.Add(H);
			}
		}
		// wide soft glow behind the line, child of the text so it follows its size, pop and position
		if (CardMat && CubeMesh)
		{
			UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(A, *(FString(TEXT("LeopardGlow_")) + FString(Names[i]).Replace(TEXT(" "), TEXT("_"))));
			C->SetStaticMesh(CubeMesh);
			Info.CardMID = UMaterialInstanceDynamic::Create(CardMat, C);
			KeepAlive.Add(Info.CardMID);
			C->SetMaterial(0, Info.CardMID);
			C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			C->SetCastShadow(false);
			C->SetMobility(EComponentMobility::Movable);
			C->SetupAttachment(T);
			C->SetVisibility(false);
			C->RegisterComponent();
			A->AddInstanceComponent(C);
			Info.Card = C;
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
		if (SignPivot.IsValid()) C->SetupAttachment(SignPivot.Get());
		else C->SetupAttachment(SM, Socket);
		C->RegisterComponent();
		A->AddInstanceComponent(C);
		return C;
	};
	BoardFrame = MakePiece(TEXT("LeopardBoardFrame"), MatOut);
	BoardInner = MakePiece(TEXT("LeopardBoardInner"), MatIn);
	BoardOutline = MakePiece(TEXT("LeopardBoardOutline"), MatLine ? MatLine : MatOut);
	BoardInnerW = GDefInner;
	NeonSetup(A, SM, Socket);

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

// hand grip + glow tunables (test scripts can change them with "dbg <key> <value>")
static float GGripT = 0.6f;      // grip point: wrist -> middle knuckle
static float GGripZ = -0.35f;    // frame's bottom edge relative to the grip points (fingers wrap over it). His ask Nov 30 (2):
                                 // hands on the BOTTOM corners; -0.9 (up the sides) pushed the sign down into his head
static float GGripX = -0.55f;    // board face behind the fingers
static float GGripPad = 1.4f;    // board reaches this far past each hand
static float GCornerIn = -0.6f;  // grip point this far in from the frame's outer edge; his ask Nov 30: hands on the OUTSIDE edge
                                 // (0.7 had the fingers over the board) -> negative = outside the frame
// Santa hat vs sign: moving the board 1.45 toward the camera (build 18) left his hands off its border (his rule Nov 30 (2):
// hands touch the border) and his arms can't reach that far forward (2 units short, c69). So the board stays where it was
// and the hat is pushed back on his head while he holds the sign (GHatSignBack/Tilt). GGripXHat kept for tests only.
static float GGripXHat = -0.55f;
static float GripX() { return GHatOn ? GGripXHat : GGripX; }
static float HandFwd() { return GripX() - GGripX; }
static float GHandInset = 0.f;   // F12 slider (his ask Nov 30 (3)): hands this far in from the corners
static float CornerIn() { return GCornerIn + GHandInset; }
// his ask Nov 30 (2): sign frame = glowing white neon tube with round corners, a little light on him
static float GNeonR = 0.17f;      // tube radius (board units; the old frame border was 0.4)
static float GNeonCorner = 0.75f; // corner radius (glow strength / size and tube brightness: F12 sliders, Settings.SignGlow...)
static float GNeonLight = 0.12f;  // light from the frame onto him (x Alert light setting)
static float GSignGrow = 2.0f;   // his note Nov 30: text enlarged until it almost reaches the sign / lid edges (at most this x)
static float GLidGrow = 1.7f;    // one line on the lid (the name)
static float GLidGrow2 = 1.1f;   // two lines on the lid (sax alerts: name + amount)
static float GFillMargin = 0.6f; // gap left at the sign's sides when the text fills it
static float GLidW = 1.0f;       // share of Artdeck's lid text width the lid lines may fill
static float GIKMax = 1.f;       // 0 = Artdeck's arms (hands near the middle), 1 = full bend to the corners
static float GCardGlow = 0.02f;   // wide soft glow behind each line
static float GTextGlow = 0.85f;  // letter brightness (1 = washes toward white after exposure)
static float GLidTextGlow = 0.95f; // lid letters a bit brighter (on the blue lid)
static float GCardPad = 0.7f;    // how far the soft glow reaches past the letters, in line heights
static float GHaloGlow = 0.065f;  // per copy (13 copies overlap)
static float GHaloR = 0.12f;     // ring spacing, in font heights
static float GHaloEdge = 0.34f;  // where the font's glow data starts (lower showed boxes)   // glow hugging the letters
static float GSignMaxInner = 16.f;   // widest sign (local units); longer names shrink (also capped by his arm reach)
static float GSignMinInner = 6.5f;   // narrowest sign (short names): hands come in to its corners
static float GReachUse = 1.0f;       // share of his full arm length the corner grip may use (his hold pose is already ~99% straight)
static bool GTrace = false;          // test only: per-frame pose trace into report.jsonl
static bool GAnimLinear = true;      // his ask Nov 29 (2): Artdeck's animations are Step-keyed at 30 fps (held every other frame at 60,
                                     // longer when slowed) -> blend between keys so every frame moves

// ---- his wording (Nov 30): sign alerts = the alert on the sign, the name on the case lid; sax alerts = name on top
// of the lid, the amount under it. Defaults below; Saved\LeopardAlertWords.txt ("key.s1 = TEXT", keys s1 s2 l1 l2,
// plus "anon = ...") overrides them without a rebuild. {name} {bits} {count} {months} {tier} {recipient}.
struct FLeoWords { FString S1, S2, L1, L2; };
static TMap<FString, FLeoWords> GWords;
static FString GAnonWord = TEXT("ANONYMOUS");
static bool GWordsOn = true;
static FDateTime GWordsStamp = FDateTime::MinValue();
static float GWordsCheckAt = -100.f;
static void WordsDefaults()
{
	GWords.Reset();
	auto D = [](const TCHAR* K, const TCHAR* S1, const TCHAR* S2, const TCHAR* L1, const TCHAR* L2) { GWords.Add(K, FLeoWords{ S1, S2, L1, L2 }); };
	// his answers in the wording form (Nov 30) + his notes ({tiername} on resubs, T2/T3 on gifted subs)
	D(TEXT("sub1"), TEXT("NEW SUB"), TEXT("(TIER 1)"), TEXT("{name}"), TEXT(""));
	D(TEXT("subprime"), TEXT("PRIME SUB"), TEXT(""), TEXT("{name}"), TEXT(""));
	D(TEXT("sub2"), TEXT("NEW SUB"), TEXT("(TIER 2)"), TEXT("{name}"), TEXT(""));
	D(TEXT("sub3"), TEXT("NEW SUB"), TEXT("(TIER 3)"), TEXT("{name}"), TEXT(""));
	D(TEXT("resub"), TEXT("{months} MONTHS"), TEXT("{tiername}"), TEXT("{name}"), TEXT(""));
	D(TEXT("resub23"), TEXT("{months} MONTHS"), TEXT("TIER {tier}"), TEXT("{name}"), TEXT(""));
	D(TEXT("gift1"), TEXT("GIFTED {t}SUB TO"), TEXT("{recipient}"), TEXT("{name}"), TEXT(""));   // his words Dec 3: "GIFTED SUB TO" / name
	// his rule Dec 11 (2): no repeat - lid "NAME / GIFTED N MONTHS TO", sign only the recipient
	D(TEXT("gift1m"), TEXT("{recipient}"), TEXT(""), TEXT("{name}"), TEXT("GIFTED {months} MONTHS TO"));
	D(TEXT("ads"), TEXT("ADS IN {minutes} MIN"), TEXT(""), TEXT("SUB TO SKIP ADS"), TEXT(""));   // his pick Dec 11
	D(TEXT("giftx"), TEXT("GIFTED A {t}SUB"), TEXT(""), TEXT("{name}"), TEXT(""));   // a 1-sub gift note whose real gift never came
	D(TEXT("gifts"), TEXT("{count} GIFTED {t}SUBS"), TEXT(""), TEXT("{name}"), TEXT(""));
	D(TEXT("cheer"), TEXT("{bits} BITS"), TEXT(""), TEXT("{name}"), TEXT(""));
	D(TEXT("bigcheer"), TEXT(""), TEXT(""), TEXT("{name}"), TEXT("{bits} BITS"));
	D(TEXT("bomb"), TEXT(""), TEXT(""), TEXT("{name}"), TEXT("{count} GIFTED {t}SUBS"));   // his ask Nov 30 (2): "5 GIFTED SUBS"
	GAnonWord = TEXT("ANONYMOUS");
}
static void WordsMaybeReload(float Now, TFunctionRef<void(const FString&)> Log)
{
	if (GWords.Num() == 0) WordsDefaults();
	if (Now - GWordsCheckAt < 2.f) return;
	GWordsCheckAt = Now;
	const FString File = FPaths::ProjectSavedDir() / TEXT("LeopardAlertWords.txt");
	const FDateTime Stamp = IFileManager::Get().GetTimeStamp(*File);
	if (Stamp == GWordsStamp) return;
	GWordsStamp = Stamp;
	WordsDefaults();
	TArray<FString> Lines;
	if (Stamp == FDateTime::MinValue() || !FFileHelper::LoadFileToStringArray(Lines, *File)) { Log(TEXT("Wording: defaults (no LeopardAlertWords.txt)")); return; }
	int32 N = 0;
	for (const FString& L : Lines)
	{
		FString K, V;
		if (L.TrimStart().StartsWith(TEXT("#")) || !L.Split(TEXT("="), &K, &V)) continue;
		K = K.TrimStartAndEnd().ToLower(); V = V.TrimStartAndEnd();
		if (K == TEXT("anon")) { GAnonWord = V; ++N; continue; }
		FString Base, Part;
		if (!K.Split(TEXT("."), &Base, &Part)) continue;
		FLeoWords& W = GWords.FindOrAdd(Base);
		if (Part == TEXT("s1")) W.S1 = V; else if (Part == TEXT("s2")) W.S2 = V; else if (Part == TEXT("l1")) W.L1 = V; else if (Part == TEXT("l2")) W.L2 = V; else continue;
		++N;
	}
	Log(FString::Printf(TEXT("Wording: %d lines from %s"), N, *File));
}
// "1 BITS" -> "1 BIT" (only a lone 1, not 21 or 100)
static FString WordsSingular(FString S)
{
	static const TCHAR* Pl[] = { TEXT("BITS"), TEXT("SUBS"), TEXT("MONTHS") };
	for (const TCHAR* P : Pl)
	{
		const FString Find = FString(TEXT("1 ")) + P;
		int32 From = 0, At;
		while ((At = S.Find(Find, ESearchCase::CaseSensitive, ESearchDir::FromStart, From)) != INDEX_NONE)
		{
			const int32 End = At + Find.Len();
			const bool bStart = At == 0 || !FChar::IsDigit(S[At - 1]);
			const bool bEnd = End >= S.Len() || !FChar::IsAlpha(S[End]);
			if (bStart && bEnd) S.RemoveAt(End - 1, 1);
			From = At + 1;
		}
	}
	return S;
}
static FString WordsFill(const FString& Tpl, const FLeoAlert& A, const FString& Name)
{
	FString S = Tpl;
	S = S.Replace(TEXT("{name}"), *Name, ESearchCase::IgnoreCase);
	S = S.Replace(TEXT("{bits}"), *FString::FromInt(A.Bits), ESearchCase::IgnoreCase);
	S = S.Replace(TEXT("{count}"), *FString::FromInt(FMath::Max(1, A.Count)), ESearchCase::IgnoreCase);
	S = S.Replace(TEXT("{months}"), *FString::FromInt(FMath::Max(1, A.Months)), ESearchCase::IgnoreCase);
	S = S.Replace(TEXT("{minutes}"), *FString::FromInt(FMath::Max(1, A.Months)), ESearchCase::IgnoreCase);   // ads warning
	// {tiername} = PRIME / TIER 1..3 (his note: resub line 2 says Tier 1 or Prime); {t} = "T2 " / "T3 " before SUB(S)
	// on gifted Tier 2/3 subs, nothing for Tier 1 (his note Nov 30)
	S = S.Replace(TEXT("{tiername}"), A.Tier == 0 ? TEXT("PRIME") : *FString::Printf(TEXT("TIER %d"), FMath::Max(1, A.Tier)), ESearchCase::IgnoreCase);
	S = S.Replace(TEXT("{t}"), A.Tier >= 2 ? *FString::Printf(TEXT("T%d "), A.Tier) : TEXT(""), ESearchCase::IgnoreCase);
	S = S.Replace(TEXT("{tier}"), *FString::FromInt(FMath::Max(1, A.Tier)), ESearchCase::IgnoreCase);
	S = S.Replace(TEXT("{recipient}"), *A.Recip, ESearchCase::IgnoreCase);
	return WordsSingular(S.ToUpper().TrimStartAndEnd());
}

void LeoSetDebug2(const FString& Key, float V)
{
	if (Key == TEXT("words")) { GWordsOn = V != 0.f; return; }
	if (Key == TEXT("signgrow")) { GSignGrow = V; return; }
	if (Key == TEXT("lidgrow")) { GLidGrow = V; return; }
	if (Key == TEXT("fillmargin")) { GFillMargin = V; return; }
	if (Key == TEXT("lidw")) { GLidW = V; return; }
	if (Key == TEXT("lidgrow2")) { GLidGrow2 = V; return; }
	if (Key == TEXT("confspan")) { GConfettiSpan = V; return; }
	if (Key == TEXT("casestep")) { GCaseStep = V; return; }
	if (Key == TEXT("mouthz")) { GMouthZ = V; return; }
	if (Key == TEXT("shotn")) { GShotN = (int32)V; return; }
	if (Key == TEXT("caseedge")) { GCaseEdge = V; return; }
	if (Key == TEXT("gript")) GGripT = V;
	else if (Key == TEXT("gripz")) GGripZ = V;
	else if (Key == TEXT("gripx")) GGripX = V;
	else if (Key == TEXT("neonr")) GNeonR = V;
	else if (Key == TEXT("neoncorner")) GNeonCorner = V;
	else if (Key == TEXT("neonlight")) GNeonLight = V;
	else if (Key == TEXT("grippad")) GGripPad = V;
	else if (Key == TEXT("cornerin")) GCornerIn = V;
	else if (Key == TEXT("ik")) GIKMax = V;
	else if (Key == TEXT("cardglow")) GCardGlow = V;
	else if (Key == TEXT("haloglow")) GHaloGlow = V;
	else if (Key == TEXT("signmax")) GSignMaxInner = V;
	else if (Key == TEXT("textglow")) GTextGlow = V;
	else if (Key == TEXT("halor")) GHaloR = V;
	else if (Key == TEXT("lidtextglow")) GLidTextGlow = V;
	else if (Key == TEXT("haloedge")) GHaloEdge = V;
	else if (Key == TEXT("cardpad")) GCardPad = V;
	else if (Key == TEXT("trace")) GTrace = V != 0.f;
	else if (Key == TEXT("signmin")) GSignMinInner = V;
	else if (Key == TEXT("animlinear")) GAnimLinear = V != 0.f;
	else if (Key == TEXT("reachuse")) GReachUse = V;
}

// how far a text reaches above its origin, by vertical alignment (H = its height)
static float TextAbove(const UTextRenderComponent* Tc, float H)
{
	switch (Tc->VerticalAlignment)
	{
	case EVRTA_TextTop: case EVRTA_QuadTop: return 0.f;
	case EVRTA_TextBottom: return H;
	default: return 0.5f * H;
	}
}

void ULeopardToolsSubsystem::CardTick(FTextInfo& Info, bool bShow, const FLinearColor& Col, float Strength, float MaxHW)
{
	UStaticMeshComponent* C = Info.Card.Get();
	UTextRenderComponent* T = Info.Comp.Get();
	if (!C || !T) return;
	const bool bVis = bShow && Strength > 0.f && T->ShouldRender() && !GetTextOf(T).IsEmpty();
	if (C->IsVisible() != bVis) C->SetVisibility(bVis);
	if (!bVis || !Info.CardMID) return;
	const FBoxSphereBounds B = T->CalcBounds(FTransform::Identity);   // the text's own space
	const float Pad = FMath::Max(GCardPad * 2.f * B.BoxExtent.Z, 0.2f);
	float HW = B.BoxExtent.Y + Pad;
	if (MaxHW > 0.f) HW = FMath::Min(HW, MaxHW);   // stays on the board (outside it the glow floated in the air)
	const float HH = B.BoxExtent.Z + Pad;
	const float Sx = FMath::Max(T->GetComponentScale().X, 0.01f);
	const FTransform Want(FRotator::ZeroRotator, FVector(B.Origin.X - 0.03f / Sx, B.Origin.Y, B.Origin.Z), FVector(0.0005f, HW * 2.f / 100.f, HH * 2.f / 100.f));
	if (!C->GetRelativeTransform().Equals(Want, 1e-4f)) C->SetRelativeTransform(Want);
	Info.CardMID->SetScalarParameterValue(TEXT("HW"), HW);
	Info.CardMID->SetScalarParameterValue(TEXT("HH"), HH);
	Info.CardMID->SetScalarParameterValue(TEXT("Pad"), Pad);
	Info.CardMID->SetScalarParameterValue(TEXT("Glow"), Strength);
	Info.CardMID->SetVectorParameterValue(TEXT("Color"), Col);
}

FTransform ULeopardToolsSubsystem::SignHideXf() const
{
	// tucked behind the open case lid: a little further from the camera than the lid, and down
	FVector Lid = SignActor.IsValid() ? SignActor->GetActorLocation() + FVector(30.f, 0.f, 15.f) : FVector::ZeroVector;
	if (Texts.Num() > 3 && Texts[3].Comp.IsValid()) Lid = Texts[3].Comp->GetComponentLocation();
	FVector Away(0.f, -1.f, 0.f);
	if (CamComp.IsValid()) Away = CamComp->GetForwardVector().GetSafeNormal2D();
	return FTransform(FQuat::Identity, Lid + Away * 14.f + FVector(0.f, 0.f, -15.f), FVector::OneVector);
}

void ULeopardToolsSubsystem::SignFlightTick(float Now)
{
	USceneComponent* Pv = SignPivot.Get();
	USkeletalMeshComponent* SM = SignMesh.Get();
	if (!Pv || !SM) return;
	// his ask Dec 9 (3): the glow around the sign only starts once the sign touches his hands and takes 0.5 s to reach full
	// power; it fades the same way (0.5 s) as the sign leaves his hands. Nothing glows while the sign flies.
	if (SignGlowDir > 0) SignGlowK = FMath::Min(1.f, SignGlowK0 + (Now - SignGlowT0) / GGlowRamp);
	else if (SignGlowDir < 0) SignGlowK = FMath::Max(0.f, SignGlowK0 - (Now - SignGlowT0) / GGlowRamp);
	if (NeonHaloMID) NeonHaloMID->SetScalarParameterValue(TEXT("Glow"), Settings.SignGlow * SignGlowK);
	if (SignFlight == 0)
	{
		if (!Pv->GetRelativeTransform().Equals(FTransform::Identity, 1e-4f)) Pv->SetRelativeTransform(FTransform::Identity);
		return;
	}
	const float Dur = GFlightDur;
	const float A = FMath::Clamp((Now - SignFlightStart) / Dur, 0.f, 1.f);
	if (A >= 1.f)
	{
		if (SignFlight == 2)
		{
			for (UStaticMeshComponent* C : { BoardFrame.Get(), BoardInner.Get(), BoardOutline.Get() }) { if (C) C->SetVisibility(false); }
			NeonShow(false);
		}
		if (SignFlight == 1) { SignGlowK0 = 0.f; SignGlowT0 = Now; SignGlowDir = 1; }   // in his hands now: glow comes up
		SignFlight = 0;
		Pv->SetRelativeTransform(FTransform::Identity);
		return;
	}
	// his ask Dec 9 (2): the sign must come from BEHIND the case lid, never through it. The old curve cut straight from
	// behind the lid to his hands, so it crossed the lid below its top (seen in front of the lid, behind the sax). Now, in
	// the board centre's own coordinates (depth from the camera, sideways, height):
	//   0.00-0.40  straight up behind the lid until the whole board is above the lid top
	//   0.40-0.70  forward, toward the camera (over the lid, in front of his face height, never through his head)
	//   0.60-1.00  sideways into his hands and down/up to his grip height
	// Going away (2) runs the same path backwards.
	const float U = SignFlight == 1 ? A : 1.f - A;   // 0 = behind the lid, 1 = in his hands
	const FTransform Held = SignFlight == 1 ? SM->GetSocketTransform(SignSocket) : SignFlightFrom;
	FTransform Hide = SignHideXf();
	Hide.SetRotation(Held.GetRotation());
	Hide.SetScale3D(Held.GetScale3D() * 0.4f);
	// where the board sits in the pivot's own space (from the last frame's layout; kept between alerts)
	UPrimitiveComponent* BdNow = (NeonTube.IsValid() && NeonTube->IsVisible()) ? (UPrimitiveComponent*)NeonTube.Get() : (UPrimitiveComponent*)BoardInner.Get();
	if (BdNow && BdNow->IsVisible())
	{
		const FTransform PvXf = Pv->GetComponentTransform();
		const FVector Sc = PvXf.GetScale3D();
		if (Sc.Z > KINDA_SMALL_NUMBER)
		{
			SignBoardLocal = PvXf.InverseTransformPosition(BdNow->Bounds.Origin);
			SignBoardHalfH = BdNow->Bounds.BoxExtent.Z / FMath::Abs(Sc.Z);
		}
	}
	FVector Fwd(0.f, -1.f, 0.f);
	if (CamComp.IsValid()) Fwd = CamComp->GetForwardVector().GetSafeNormal2D();
	const FVector Rt = FVector::CrossProduct(FVector::UpVector, Fwd);
	const float LidTop = CaseBody.IsValid() ? CaseBody->Bounds.GetBox().Max.Z : Hide.GetLocation().Z + 30.f;
	const FVector Cb = Hide.GetLocation();                      // board centre behind the lid
	const FVector Ch = Held.TransformPosition(SignBoardLocal);  // board centre in his hands
	const float Zc = LidTop + SignBoardHalfH * FMath::Abs(Held.GetScale3D().Z) + GFlightClear;   // whole board above the lid
	auto Ss = [U](float X0, float X1) { return FMath::SmoothStep(X0, X1, U); };
	const float D = FVector::DotProduct(Cb, Fwd) + (FVector::DotProduct(Ch, Fwd) - FVector::DotProduct(Cb, Fwd)) * Ss(0.40f, 0.70f);
	const float R = FVector::DotProduct(Cb, Rt) + (FVector::DotProduct(Ch, Rt) - FVector::DotProduct(Cb, Rt)) * Ss(0.60f, 1.00f);
	const float Z = Cb.Z + (FMath::Max(Zc, Cb.Z) - Cb.Z) * Ss(0.f, 0.40f) + (Ch.Z - FMath::Max(Zc, Cb.Z)) * Ss(0.70f, 1.00f);
	const FVector C = Fwd * D + Rt * R + FVector::UpVector * Z;
	const float Ws = Ss(0.f, 1.f);
	const FQuat Q = FQuat::Slerp(Hide.GetRotation(), Held.GetRotation(), Ws);
	const FVector Scl = FMath::Lerp(Hide.GetScale3D(), Held.GetScale3D(), Ws);
	Pv->SetWorldTransform(FTransform(Q, C - Q.RotateVector(Scl * SignBoardLocal), Scl));
}

void ULeopardToolsSubsystem::TextTick(float Now, float Dt)
{
	GHandInset = FMath::Clamp(Settings.HandInset, -0.4f, 3.f);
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

	// his wording (Nov 30): sign = the alert, lid = the name; sax = name + amount on the lid
	const bool bSignNow = SignMesh.IsValid() && SignMesh->IsVisible();
	const bool bSaxNow = SaxMesh.IsValid() && SaxMesh->IsVisible();
	bool bWords = false;
	if (GWordsOn && bAlertRunning && Current.Kind > 0 && Texts.Num() >= 5 && (bSignNow || bSaxNow))
	{
		WordsMaybeReload(Now, [this](const FString& M) { LogLine(M); });
		FLeoAlert A = Current;
		A.Recip = FullNameOf(A.Recip);   // Artdeck cuts the recipient's name too ("REDTROOPER478-")
		FString Key;
		FLeoWords SpeechW;
		switch (A.Kind)
		{
		case 1: Key = A.Tier == 0 ? TEXT("subprime") : A.Tier == 2 ? TEXT("sub2") : A.Tier == 3 ? TEXT("sub3") : TEXT("sub1"); break;
		case 2: Key = A.Tier >= 2 ? TEXT("resub23") : TEXT("resub"); break;
		case 3: Key = A.Recip.IsEmpty() ? TEXT("giftx") : (A.Months > 1 ? TEXT("gift1m") : TEXT("gift1")); break;   // giftx: a gift whose recipient never came
		case 7: Key = TEXT("ads"); break;
		case 4: Key = bSignNow ? TEXT("gifts") : TEXT("bomb"); break;
		case 6:
		{
			// his words on the sign (two lines), nothing on the lid; {braces} in what he said are kept as said
			Key = TEXT("speech");
			FString L1 = SpeechNow, L2;
			SpeechNow.Split(TEXT("\n"), &L1, &L2);
			SpeechW.S1 = L1.Replace(TEXT("{"), TEXT("(")).Replace(TEXT("}"), TEXT(")"));
			SpeechW.S2 = L2.Replace(TEXT("{"), TEXT("(")).Replace(TEXT("}"), TEXT(")"));
			break;
		}
		default: Key = bSignNow ? TEXT("cheer") : TEXT("bigcheer"); break;
		}
		if (const FLeoWords* W = A.Kind == 6 ? &SpeechW : GWords.Find(Key))
		{
			bWords = true;
			FString Nm = FullName.TrimStartAndEnd();
			// Artdeck's queue has long names cut ("THISISAVERYLO-"): the full one from the names we've seen
			Nm = FullNameOf(Nm).ToUpper();
if (Nm.IsEmpty() || Nm.StartsWith(TEXT("ANANONYMOUS")) || Nm == TEXT("ANONYMOUS")) Nm = GAnonWord.ToUpper();
			auto Put = [&](int32 i, const FString& Str)
			{
				UTextRenderComponent* Tc = Texts[i].Comp.Get();
				if (Tc && !GetTextOf(Tc).ToString().Equals(Str, ESearchCase::CaseSensitive)) Tc->SetText(FText::FromString(Str));
			};
			FString SignS;
			if (bSignNow)
			{
				// speech: his words exactly (upper case like every sign), no fill-ins or "1 BITS" -> "1 BIT"
				const FString S1 = A.Kind == 6 ? W->S1.ToUpper() : WordsFill(W->S1, A, Nm), S2 = A.Kind == 6 ? W->S2.ToUpper() : WordsFill(W->S2, A, Nm);
				SignS = S1.IsEmpty() ? S2 : (S2.IsEmpty() ? S1 : S1 + TEXT("\n") + S2);
				Put(0, FString());
				Put(1, SignS);
			}
			const FString L1 = A.Kind == 6 ? FString() : WordsFill(W->L1, A, Nm), L2 = A.Kind == 6 ? FString() : WordsFill(W->L2, A, Nm);
			Put(2, L1); Put(3, FString()); Put(4, L2);
			for (int32 i = 2; i < 5; ++i)
			{
				// lines with words on, empty lines off (their glow copies follow)
				if (UTextRenderComponent* Tc = Texts[i].Comp.Get()) { const bool bOn = !GetTextOf(Tc).IsEmpty(); if (Tc->IsVisible() != bOn) Tc->SetVisibility(bOn); }
			}
			if (bSignNow) { if (UTextRenderComponent* Tc = Texts[0].Comp.Get()) { if (Tc->IsVisible()) Tc->SetVisibility(false); } }
			bLidWords = true;
			const FString Logged = Key + TEXT(": sign [") + SignS.Replace(TEXT("\n"), TEXT(" / ")) + TEXT("] lid [") + L1 + TEXT(" / ") + L2 + TEXT("]");
			if (Logged != WordsLogged) { WordsLogged = Logged; LogLine(TEXT("Wording ") + Logged); }
		}
	}
	else if (bLidWords && !bSignNow && !bSaxNow)
	{
		// sign alert over: the lid goes back to how Artdeck had it (no text between alerts)
		for (int32 i = 2; i < 5 && i < Texts.Num(); ++i)
		{
			if (UTextRenderComponent* Tc = Texts[i].Comp.Get()) { if (Tc->IsVisible()) Tc->SetVisibility(false); }
		}
		bLidWords = false;
		WordsLogged.Reset();
	}
	// AFK mode (his ask Dec 6): the lid says "AFK" between alerts (an alert puts its own words there as usual)
	const bool bAfkLidNow = Settings.bAfkLid && bAfk && !bWords && !bAlertRunning && !bSignNow && !bSaxNow && Texts.Num() >= 5 && Texts[2].Comp.IsValid();
	if (bAfkLidNow)
	{
		auto PutL = [&](int32 i, const FString& Str, bool bVis)
		{
			UTextRenderComponent* Tc = Texts[i].Comp.Get();
			if (!Tc) return;
			if (!GetTextOf(Tc).ToString().Equals(Str, ESearchCase::CaseSensitive)) Tc->SetText(FText::FromString(Str));
			if (Tc->IsVisible() != bVis) Tc->SetVisibility(bVis);
		};
		PutL(2, TEXT("AFK"), true); PutL(3, FString(), false); PutL(4, FString(), false);
		if (!bLidAfk) { bLidAfk = true; LogLine(TEXT("Lid: AFK")); }
	}
	else if (bLidAfk)
	{
		if (!bWords) { for (int32 i = 2; i < 5 && i < Texts.Num(); ++i) { if (UTextRenderComponent* Tc = Texts[i].Comp.Get()) { if (Tc->IsVisible()) Tc->SetVisibility(false); } } }
		bLidAfk = false;
	}

	for (int32 i = 0; i < Texts.Num(); ++i)
	{
		FTextInfo& Info = Texts[i];
		UTextRenderComponent* Tc = Info.Comp.Get();
		if (!Tc) continue;

		// full name instead of Artdeck's shortened one ("THISISAVERYLO-"); long names shrink to fit instead
		if (!bWords && S.bFitSign && bAlertRunning && (!FullName.IsEmpty() || RecentNames.Num() > 0) && (i == 0 || i == 2))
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
		// "GIFTED A SUB / TO / NAME" -> "GIFTED A SUB TO / NAME" (his ask, Nov 29)
		if (i == 1 && bAlertRunning && !bWords)
		{
			const FString Cur = GetTextOf(Tc).ToString();
			FString Fixed = Cur.Replace(TEXT("\r\nTO\r\n"), TEXT(" TO\r\n")).Replace(TEXT("\nTO\n"), TEXT(" TO\n"));
			if (Fixed != Cur) Tc->SetText(FText::FromString(Fixed));
		}

		// colour: the letters keep the alert colour (not over-bright, so it doesn't wash to white); the glow is
		// around them (halo + wide card), like an outer glow
		FColor Want = Info.OrigColor;
		if (bFx)
		{
			FLinearColor L;
			switch (i)
			{
			case 0: L = Col; break;
			case 1: L = SignWordsColor(); break;   // the sign's words; the neon frame uses the same colour
			default: L = FMath::Lerp(Col, FLinearColor::White, 0.45f); break;   // lid: lighter core so it reads on the blue lid
			}
			Want = L.ToFColor(false);   // text vertex colour is read as linear: no sRGB step (that washed it toward lavender)
		}
		else if (bLidAfk && i == 2)
		{
			// "AFK": warm amber, breathing slowly so it reads as a status, not a stuck alert
			const float P = 0.55f + 0.45f * (0.5f + 0.5f * FMath::Sin(Now * 2.4f));
			Want = FLinearColor(1.f * P, 0.62f * P, 0.12f * P, 1.f).ToFColor(false);
		}
		if (Tc->TextRenderColor != Want) Tc->SetTextRenderColor(Want);
		// speech sign: white letters with a white halo blurred into each other (test c110) -> plain crisp letters
		const bool bShowHalo = bFx && S.NeonGlow > 0.f && GHaloGlow > 0.f && Tc->ShouldRender() && Current.Kind != 6;
		{
			const FText Tx = GetTextOf(Tc);
			const FColor HC = Col.ToFColor(false);
			const float R = GHaloR * Tc->WorldSize;
			for (int32 k = 0; k <= Info.HaloRing.Num(); ++k)
			{
				UTextRenderComponent* H = k == 0 ? Info.Halo.Get() : Info.HaloRing[k - 1].Get();
				if (!H) continue;
				if (H->IsVisible() != bShowHalo) H->SetVisibility(bShowHalo);
				if (!bShowHalo) continue;
				if (!GetTextOf(H).EqualTo(Tx)) H->SetText(Tx);
				if (H->WorldSize != Tc->WorldSize) H->SetWorldSize(Tc->WorldSize);
				if (H->TextRenderColor != HC) H->SetTextRenderColor(HC);
				// behind the letters; ring 1 (6 copies) at R, ring 2 (6 copies, turned 30 deg) at 2R
				float Dy = 0.f, Dz = 0.f;
				if (k > 0)
				{
					const int32 Ring = (k - 1) / 6;
					const float Ang = FMath::DegreesToRadians(60.f * ((k - 1) % 6) + 30.f * Ring);
					Dy = (Ring + 1) * R * FMath::Cos(Ang);
					Dz = (Ring + 1) * R * FMath::Sin(Ang);
				}
				const FTransform HaloXf(FRotator::ZeroRotator, FVector(-0.05f, Dy, Dz));
				if (!H->GetRelativeTransform().Equals(HaloXf, 1e-4f)) H->SetRelativeTransform(HaloXf);
			}
			if (bShowHalo && Info.HaloMID)
			{
				Info.HaloMID->SetScalarParameterValue(TEXT("Glow"), GHaloGlow * (1.0f + 0.12f * FMath::Sin(T * 6.f)) * FMath::Clamp(S.NeonGlow, 0.f, 4.f) * (i < 2 ? SignGlowK : 1.f)
					* (Current.Kind == 7 ? 0.45f : 1.f));   // yellow is so bright its full glow smeared the letters (c138)
				Info.HaloMID->SetScalarParameterValue(TEXT("HaloEdge"), GHaloEdge);
			}
		}
		if (Info.Neon) Info.Neon->SetScalarParameterValue(TEXT("Glow"), bFx ? (i >= 2 ? GLidTextGlow : GTextGlow) : 1.f);
		if (i >= 2 || !bSignSetup)
		{
			const FVector WantScale = Info.OrigScale * Pop;
			if (!Tc->GetRelativeScale3D().Equals(WantScale, 1e-4)) Tc->SetRelativeScale3D(WantScale);
		}
	}

	// ---- fit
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
	// grow or shrink so the line is Allowed wide (never more than MaxGrow x Artdeck's size)
	auto SetFill = [](FTextInfo& Info, float Natural, float Allowed, float MaxGrow)
	{
		UTextRenderComponent* Tc = Info.Comp.Get();
		if (!Tc) return;
		const float Want = Natural > 0.f ? Info.OrigSize * FMath::Min(Allowed / Natural, MaxGrow) : Info.OrigSize;
		if (FMath::Abs(Tc->WorldSize - Want) > 1e-3f) Tc->SetWorldSize(Want);
	};

	USkeletalMeshComponent* SM = SignMesh.Get();
	const bool bSignShown = SM && SM->IsVisible();
	if (bSignShown && !bSignWasShown)
	{
		SignShownAt = Now;
		SignWidthLatched = -1.f;
		SignGlowK = 0.f;
		if (S.bSmoothPoses && Now > 2.f && SignPivot.IsValid()) { SignFlight = 1; SignFlightStart = Now; SignGlowDir = 0; }
		else { SignGlowK0 = 0.f; SignGlowT0 = Now; SignGlowDir = 1; }   // no flight: in his hands at once
	}
	else if (!bSignShown && bSignWasShown)
	{
		if (S.bSmoothPoses && Now > 2.f && SignPivot.IsValid())
		{
			SignFlight = 2; SignFlightStart = Now; SignFlightFrom = SignPivot->GetComponentTransform();
			SignGlowK0 = SignGlowK; SignGlowT0 = Now; SignGlowDir = -1;   // leaving his hands: glow fades
		}
		else { SignGlowK = 0.f; SignGlowDir = 0; }
	}
	bSignWasShown = bSignShown;

	// ---- sign: laid out from his hands every frame (centred between them, tilted with them, bottom edge in his fingers)
	if (bSignSetup && bSignShown && Texts.Num() >= 2 && Texts[0].Comp.IsValid() && Texts[1].Comp.IsValid())
	{
		UTextRenderComponent* UserT = Texts[0].Comp.Get();
		UTextRenderComponent* ActT = Texts[1].Comp.Get();
		const FTransform NameW = UserTextRel * SM->GetSocketTransform(SignSocket);
		// grips from Artdeck's pose (before our arm bend, or the board would chase the hands it moves)
		auto Grip = [&](int32 Side, const TCHAR* Wrist, const TCHAR* Knuckle)
		{
			return NameW.InverseTransformPosition(bHavePreGrip ? SignPreGrip[Side] : FMath::Lerp(SM->GetBoneLocation(Wrist), SM->GetBoneLocation(Knuckle), GGripT));
		};
		const FVector GL = Grip(0, TEXT("Wrist_L"), TEXT("MiddleFinger2_L"));
		const FVector GR = Grip(1, TEXT("Wrist_R"), TEXT("MiddleFinger2_R"));
		const FVector Lo = GL.Y < GR.Y ? GL : GR;
		const FVector Hi = GL.Y < GR.Y ? GR : GL;
		const float Span = FVector2D(Hi.Y - Lo.Y, Hi.Z - Lo.Z).Size();
		const FQuat Tilt(FVector::ForwardVector, FMath::Atan2(Hi.Z - Lo.Z, Hi.Y - Lo.Y));
		const FVector Mid = 0.5f * (Lo + Hi);
		const FTransform BoardF(Tilt, FVector(FMath::Max(Lo.X, Hi.X), Mid.Y, Mid.Z));   // board frame: origin between his grips

		const float N0 = Natural(Texts[0]);
		const float N1 = Natural(Texts[1]);
		const float Need = FMath::Max(N0, N1) + GMargin;
		// his ask Nov 29 (2): the sign follows the name (short names = small sign, hands come in to its corners) but is
		// never wider than his arms reach; longer names shrink to fit
		const float OX = BoardF.GetLocation().X;
		float ReachInner = GSignMaxInner;
		FVector ReachDbg[2] = { FVector::ZeroVector, FVector::ZeroVector };
		if (bHaveReach && GIKMax > 0.f)
		{
			const float Sc = FMath::Max(KINDA_SMALL_NUMBER, NameW.GetScale3D().GetAbsMax());
			float MaxHalf = BIG_NUMBER;
			for (int32 Side = 0; Side < 2; ++Side)
			{
				// grip target (OX + 0, y, 0) in the board frame must stay within L of the reach centre C
				const FVector RC = BoardF.InverseTransformPosition(NameW.InverseTransformPosition(SignReachC[Side]));
				const FVector RG = BoardF.InverseTransformPosition(Side == 0 ? GL : GR);
				const float RL = SignReachL[Side] * GReachUse / Sc;
				const float D2 = RL * RL - FMath::Square(RG.X + HandFwd() - RC.X) - FMath::Square(RC.Z);
				if (D2 <= 0.f) { MaxHalf = FMath::Min(MaxHalf, FMath::Abs(RG.Y)); continue; }
				const float Out = RG.Y < 0.f ? -(RC.Y - FMath::Sqrt(D2)) : RC.Y + FMath::Sqrt(D2);
				ReachDbg[Side] = FVector(RC.X - RG.X, RC.Y, RC.Z) * Sc;
				MaxHalf = FMath::Min(MaxHalf, Out);
			}
			if (MaxHalf < BIG_NUMBER) ReachInner = 2.f * (MaxHalf - GBorder + CornerIn());
		}
		// the reach limit only ever narrows during one alert (his arms are still moving into the hold pose at first),
		// so the sign never ends up wider than his hands reach and doesn't breathe with his idle
		if (Now - SignShownAt >= 0.25f) SignWidthLatched = SignWidthLatched < 0.f ? ReachInner : FMath::Min(SignWidthLatched, ReachInner);
		const float ReachNow = SignWidthLatched > 0.f ? SignWidthLatched : ReachInner;
		const float MaxInner = FMath::Max(GSignMinInner, FMath::Min(GSignMaxInner, ReachNow));
		BoardInnerW = S.bFitSign ? FMath::Clamp(Need, GSignMinInner, MaxInner) : FMath::Min(GDefInner, MaxInner);
		if (bWords && S.bFitSign)
		{
			// his note Nov 30: the sign's text is enlarged until it almost reaches the edges -> the sign is as wide as
			// his arms reach and the text fills it (shrinks if it's still too long)
			BoardInnerW = MaxInner;
			SetFill(Texts[0], N0, BoardInnerW - GFillMargin, GSignGrow);
			SetFill(Texts[1], N1, BoardInnerW - GFillMargin, GSignGrow);
		}
		else
		{
			SetSize(Texts[0], N0, BoardInnerW - GMargin);
			SetSize(Texts[1], N1, BoardInnerW - GMargin);
		}

		// hands to the bottom corners: grip targets on the board's bottom line, just in from each outer edge
		{
			const float Half = 0.5f * BoardInnerW + GBorder - CornerIn();
			const FVector TLo = NameW.TransformPosition(BoardF.TransformPosition(FVector(Lo.X - OX + HandFwd(), -Half, 0.f)));
			const FVector THi = NameW.TransformPosition(BoardF.TransformPosition(FVector(Hi.X - OX + HandFwd(), Half, 0.f)));
			const bool bLLo = GL.Y < GR.Y;
			SignIKTarget[0] = bLLo ? TLo : THi;
			SignIKTarget[1] = bLLo ? THi : TLo;
			SignIKWeight = GIKMax * FMath::SmoothStep(0.f, 1.f, (Now - SignShownAt) / 0.45f);
		}

		// stack from the bottom edge up: action text, then the name
		const FVector Su = UserTextRel.GetScale3D();
		const FVector ScU = FVector(Pop);
		const FVector ScA = Texts[1].OrigScale * Pop / Su;
		const bool bNoUser = GetTextOf(UserT).IsEmpty();   // his wording: the name is on the lid, the sign has only the alert
		const float UserH = bNoUser ? 0.f : UserT->GetTextLocalSize().Z * ScU.Z;
		const float ActH = ActT->GetTextLocalSize().Z * ScA.Z;
		const float InBot = GGripZ + GBorder;
		const float ActBottom = InBot + 0.45f;
		const float UserBottom = ActBottom + ActH + (bNoUser ? 0.f : 0.3f);
		const float InTop = UserBottom + UserH + 0.5f;
		const float InH = InTop - InBot;
		const float TextX = GripX() + 0.35f;
		auto HOff = [](const UTextRenderComponent* Tc, float W)
		{
			return Tc->HorizontalAlignment == EHTA_Left ? -0.5f * W : (Tc->HorizontalAlignment == EHTA_Right ? 0.5f * W : 0.f);
		};
		const FQuat RotA = (Texts[1].OrigRel * UserTextRel.Inverse()).GetRotation();
		const FVector UserLoc(TextX, HOff(UserT, UserT->GetTextLocalSize().Y * ScU.Y), UserBottom + UserH - TextAbove(UserT, UserH));
		const FVector ActLoc(TextX, HOff(ActT, ActT->GetTextLocalSize().Y * ScA.Y), ActBottom + ActH - TextAbove(ActT, ActH));
		const FTransform UserRel = FTransform(FQuat::Identity, UserLoc, ScU) * BoardF * UserTextRel;
		const FTransform ActRel = FTransform(RotA, ActLoc, ScA) * BoardF * UserTextRel;
		if (!UserT->GetRelativeTransform().Equals(UserRel, 1e-4f)) UserT->SetRelativeTransform(UserRel);
		if (!ActT->GetRelativeTransform().Equals(ActRel, 1e-4f)) ActT->SetRelativeTransform(ActRel);

		static float LoggedShow = -1.f;
		if (Now - SignShownAt >= 0.7f && LoggedShow != SignShownAt && (LoggedShow = SignShownAt) == SignShownAt)
			LogLine(FString::Printf(TEXT("Sign grip: L(%.2f %.2f %.2f) R(%.2f %.2f %.2f) span %.2f tilt %.1f deg, inner %.2f x %.2f, need %.2f, max %.2f (reach %.2f), corner bend %.2f, hands short by %.2f / %.2f (world); ik dist/len L %.2f/%.2f R %.2f/%.2f, reach C-G L(%.2f %.2f %.2f) R(%.2f %.2f %.2f) len %.2f/%.2f scale %s"),
				GL.X, GL.Y, GL.Z, GR.X, GR.Y, GR.Z, Span, FMath::RadiansToDegrees(FMath::Atan2(Hi.Z - Lo.Z, Hi.Y - Lo.Y)), BoardInnerW, InH, Need, MaxInner, ReachInner, SignIKWeight, SignIKMiss[0], SignIKMiss[1], SignIKDbg[0], SignIKDbg[1], SignIKDbg[2], SignIKDbg[3], ReachDbg[0].X, ReachDbg[0].Y, ReachDbg[0].Z, ReachDbg[1].X, ReachDbg[1].Y, ReachDbg[1].Z, SignReachL[0], SignReachL[1], *NameW.GetScale3D().ToString()));

		const float InCZ = 0.5f * (InTop + InBot);
		auto Place = [&](UStaticMeshComponent* C, float X, float Thick, float Wd, float Ht)
		{
			if (!C) return;
			C->SetRelativeTransform(FTransform(FQuat::Identity, FVector(GripX() + X, 0.f, InCZ), FVector(Thick, Wd, Ht) / 100.f) * BoardF * UserTextRel);
			if (!C->IsVisible()) C->SetVisibility(true);
		};
		Place(BoardFrame.Get(), -0.25f, 0.4f, BoardInnerW + 2 * GBorder, InH + 2 * GBorder);
		if (Settings.bNeonFrame && NeonTube.IsValid())
		{
			// his report Nov 30 (5): a gap showed between the neon tube and the sign panel. The panel now reaches in under
			// the tube (its edge inside the tube), its square corners stay hidden inside the tube's round corners.
			const float TW = BoardInnerW + 2.f * (GBorder - GNeonR), TH = InH + 2.f * (GBorder - GNeonR);   // tube centreline
			const float Rc = FMath::Clamp(GNeonCorner, GNeonR * 1.5f, FMath::Min(0.5f * TW, 0.5f * TH) * 0.95f);
			const float D = FMath::Clamp(Rc - (Rc + GNeonR) / UE_SQRT_2 + 0.02f, 0.3f * GNeonR, 0.9f * GNeonR);   // panel edge in from the centreline
			NeonPanelGap = D - GNeonR;   // < 0 = panel edge sits under the tube (no gap)
			NeonPanelCorner = (Rc + GNeonR) - UE_SQRT_2 * (Rc - D);              // > 0 = panel corner stays inside the tube
			Place(BoardInner.Get(), 0.f, 0.02f, TW - 2.f * D, TH - 2.f * D);
		}
		else Place(BoardInner.Get(), 0.f, 0.02f, BoardInnerW, InH);
		Place(BoardOutline.Get(), -0.35f, 0.4f, BoardInnerW + 2 * GBorder + 0.3f, InH + 2 * GBorder + 0.3f);
		NeonPlace(FTransform(FQuat::Identity, FVector(GripX(), 0.f, InCZ)) * BoardF * UserTextRel, BoardInnerW + 2.f * (GBorder - GNeonR), InH + 2.f * (GBorder - GNeonR));   // tube's outer edge = the old frame's (his hands grip it there)
		if (UStaticMeshComponent* In = BoardInner.Get())
		{
			UMaterialInterface* WantMat = (bFx && BoardMatDark) ? BoardMatDark : BoardMatIn;
			if (WantMat && In->GetMaterial(0) != WantMat) In->SetMaterial(0, WantMat);
		}
	}
	else if (!bSignShown && SignFlight != 2)
	{
		SignIKWeight = 0.f;
		for (UStaticMeshComponent* C : { BoardFrame.Get(), BoardInner.Get(), BoardOutline.Get() }) { if (C && C->IsVisible()) C->SetVisibility(false); }
		NeonShow(false);
	}
	else if (!bSignShown && SignFlight == 2)
	{
		const bool bNeonOn = Settings.bNeonFrame && NeonTube.IsValid();
		for (UStaticMeshComponent* C : { BoardFrame.Get(), BoardInner.Get(), BoardOutline.Get() }) { if (C && !C->IsVisible() && !(bNeonOn && C != BoardInner.Get())) C->SetVisibility(true); }
		NeonShow(bNeonOn);
	}
	SignFlightTick(Now);

	// ---- case lid texts: shrink to fit, then stack the visible lines so they never overlap (they did while popping)
	for (int32 i = 2; i < Texts.Num(); ++i)
	{
		if (Texts[i].LimitLocal <= 0.f) continue;
		if (bWords || bLidAfk)
		{
			// his note: fill the lid. Two lines share its height (test c39: "1000 BITS" at the one-line size ran off the lid)
			int32 NLid = 0;
			for (int32 j = 2; j < Texts.Num() && j < 5; ++j) { if (Texts[j].Comp.IsValid() && !GetTextOf(Texts[j].Comp.Get()).IsEmpty()) ++NLid; }
			SetFill(Texts[i], Natural(Texts[i]), FMath::Min(Texts[i].LimitLocal, 8.2f) * GLidW, NLid > 1 ? GLidGrow2 : GLidGrow);
		}
		else SetSize(Texts[i], Natural(Texts[i]), Texts[i].LimitLocal);
	}
	if (Texts.Num() >= 5 && Texts[2].Comp.IsValid())
	{
		const FTransform& R0 = Texts[2].OrigRel;
		const FVector Up = R0.GetRotation().GetUpVector();
		TArray<int32, TInlineAllocator<3>> Lines;
		float Total = 0.f, Zc = 0.f;
		for (int32 i = 2; i < 5; ++i)
		{
			UTextRenderComponent* Tc = Texts[i].Comp.Get();
			if (!Tc || !Tc->ShouldRender() || GetTextOf(Tc).IsEmpty()) continue;
			Lines.Add(i);
			Total += Tc->GetTextLocalSize().Z * Tc->GetRelativeScale3D().Z;
			Zc += FVector::DotProduct(Texts[i].OrigRel.GetLocation() - R0.GetLocation(), Up);
		}
		if (Lines.Num() > 0)
		{
			const float Gap = 0.35f;
			Total += Gap * (Lines.Num() - 1);
			Zc /= Lines.Num();
			if (bWords || bLidAfk)
			{
				// his ask Nov 30: one line (the name) sits in the middle of the lid, not at the top -> centre on the
				// middle of Artdeck's three-line block, whatever is showing
				Zc = 0.f;
				for (int32 i = 2; i < 5; ++i) Zc += FVector::DotProduct(Texts[i].OrigRel.GetLocation() - R0.GetLocation(), Up);
				Zc /= 3.f;
			}
			float Top = Zc + 0.5f * Total;
			for (int32 i : Lines)
			{
				UTextRenderComponent* Tc = Texts[i].Comp.Get();
				const float H = Tc->GetTextLocalSize().Z * Tc->GetRelativeScale3D().Z;
				const float Z = Top - TextAbove(Tc, H);
				const float Zo = FVector::DotProduct(Texts[i].OrigRel.GetLocation() - R0.GetLocation(), Up);
				const FVector Loc = Texts[i].OrigRel.GetLocation() + Up * (Z - Zo);
				if (!Tc->GetRelativeLocation().Equals(Loc, 1e-3)) Tc->SetRelativeLocation(Loc);

				Top -= H + Gap;
			}
		}
	}

	// ---- wide soft glow behind every line
	for (int32 i = 0; i < Texts.Num(); ++i)
	{
		const bool bShow = bFx && S.NeonGlow > 0.f && Current.Kind != 6;
		float MaxHW = 0.f;
		if (i < 2 && Texts[i].Comp.IsValid())
		{
			const float Ratio = FMath::Max(Texts[i].Comp->GetRelativeScale3D().Y / FMath::Max(UserTextRel.GetScale3D().Y, 0.01f), 0.01f);
			MaxHW = 0.5f * BoardInnerW / Ratio;
		}
		CardTick(Texts[i], bShow, Col, GCardGlow * FMath::Clamp(S.NeonGlow, 0.f, 4.f) * (i >= 2 ? 0.7f : SignGlowK), MaxHW);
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

// where confetti leaves the case: the middle of the open case, a little above its floor (follows the case's growth)
FVector ULeopardToolsSubsystem::CaseMouth() const
{
	const UStaticMeshComponent* C = CaseBody.Get();
	if (!C) return AlertAnchor();
	const FBox B = C->Bounds.GetBox();
	return FVector(B.GetCenter().X, B.GetCenter().Y + 0.15f * B.GetExtent().Y, B.Min.Z + GMouthZ * (B.Max.Z - B.Min.Z));
}

void ULeopardToolsSubsystem::PreviewFX()
{
	if (UWorld* World = GetWorld())
	{
		const float Now = World->GetTimeSeconds();
		PreviewUntil = Now + 3.f;
		ConfettiAt = Now;
		ConfettiShots = 1; ConfettiDone = 0; bConfettiSax = false;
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
	// his ask Nov 30: no rain from above; every piece shoots up out of the open case (At = the case's mouth).
	// Camera sees about x -80..84 and z -19..73 at the leopard; 1 unit ~ 12 px at 1080p; +y = towards the camera.
	const float HalfW = bCaseOrig ? FMath::Max(4.f, 0.4f * (CaseOrigMax.X - CaseOrigMin.X) * CaseScale) : 12.f;
	for (int32 i = 0; i < N && Particles.Num() < 700; ++i)
	{
		FLeoParticle P;
		P.P = At + FVector(FMath::FRandRange(-HalfW, HalfW), FMath::FRandRange(-2.f, 3.f), FMath::FRandRange(-1.f, 2.f));
		const float Out = (P.P.X - At.X) / HalfW;   // pieces near the ends fan out sideways
		P.V = FVector(Out * FMath::FRandRange(15.f, 45.f) + FMath::FRandRange(-10.f, 10.f), FMath::FRandRange(2.f, 18.f), FMath::FRandRange(70.f, 125.f));
		P.R = FRotator(FMath::FRandRange(0.f, 360.f), FMath::FRandRange(0.f, 360.f), FMath::FRandRange(0.f, 360.f));
		P.RV = FRotator(FMath::FRandRange(-300.f, 300.f), FMath::FRandRange(-300.f, 300.f), FMath::FRandRange(-300.f, 300.f));
		P.Size = FVector(0.1f, FMath::FRandRange(2.4f, 3.4f), FMath::FRandRange(1.4f, 2.0f));
		P.C = Palette[FMath::RandRange(0, 4)];
		P.Born = Now;
		P.Life = FMath::FRandRange(3.2f, 4.5f);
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
	// the case: remember how Artdeck placed it (world), so it can grow from its floor-side corner and go back
	UStaticMeshComponent* CaseC = CaseBody.Get();
	if (CaseC && !bCaseOrig)
	{
		bCaseOrig = true;
		CaseOrigXf = CaseC->GetComponentTransform();
		CaseOrigMin = CaseC->Bounds.GetBox().Min;
		CaseOrigMax = CaseC->Bounds.GetBox().Max;
		LogLine(FString::Printf(TEXT("Case: at %s, box %s .. %s"), *CaseOrigXf.GetLocation().ToString(), *CaseOrigMin.ToString(), *CaseOrigMax.ToString()));
	}
	// confetti shots: the first 0.35 s after the alert shows, the rest evenly spread (his ask Nov 30)
	const bool bShotsLive = (bAlertRunning && bAlertShown) || Now < PreviewUntil;
	if (ConfettiAt > 0.f && Now >= ConfettiAt)
	{
		if (!bShotsLive || ConfettiDone >= FMath::Max(1, ConfettiShots)) ConfettiAt = -1.f;
		else
		{
			++ConfettiDone;
			ConfettiAt = ConfettiDone < ConfettiShots ? ConfettiAt + ConfettiStep : -1.f;
			if (S.bConfetti && FxISM.IsValid())
			{
				int32 N = GShotN;
				if (Current.Kind == 1 || Current.Kind == 2) N = Current.Tier >= 3 ? GShotN * 2 : (Current.Tier == 2 ? GShotN * 3 / 2 : GShotN);
				SpawnConfetti(CaseMouth(), N, Col);
			}
			if (bConfettiSax && CaseC) CaseScaleTarget = 1.f + GCaseStep * ConfettiDone;
			if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"confetti\",\"t\":%.3f,\"shot\":%d,\"of\":%d,\"case\":%.2f}"), Now, ConfettiDone, ConfettiShots, CaseScaleTarget));
		}
	}
	// case growth: pops up 10% per shot during a sax alert, eases back once the alert is over
	if (!(bAlertRunning && bAlertShown && bConfettiSax)) CaseScaleTarget = 1.f;
	if (CaseC && bCaseOrig)
	{
		const float Speed = CaseScaleTarget > CaseScale ? 6.f : 2.5f;
		CaseScale = FMath::FInterpTo(CaseScale, CaseScaleTarget, Dt, Speed);
		if (FMath::Abs(CaseScale - CaseScaleTarget) < 1e-3f) CaseScale = CaseScaleTarget;
		const float Sc = CaseScale;
		const FVector O = CaseOrigXf.GetLocation();
		// the floor (min Z) stays put: it grows upward. Sideways (his ask Nov 30, 3): both sides stay in the camera's view as
		// long as possible - the left side stays until the right side reaches the frame's edge, then the case slides left;
		// only once it's wider than the whole view is it centred (and runs off both sides equally)
		FVector Loc = O;
		Loc.Z = O.Z + (1.f - Sc) * (CaseOrigMin.Z - O.Z);
		float Left = CaseOrigMin.X;
		const float W = Sc * (CaseOrigMax.X - CaseOrigMin.X);
		if (const UCineCameraComponent* Cam = CamComp.Get())
		{
			// view edges along world X at the case's front face (the nearest part looks widest)
			const FVector CL = Cam->GetComponentLocation();
			const FVector Fw = Cam->GetForwardVector();
			const FVector Cc = 0.5f * (CaseOrigMin + CaseOrigMax);
			const float FrontY = Cc.Y + Sc * 0.5f * (CaseOrigMax.Y - CaseOrigMin.Y) * FMath::Sign(-Fw.Y);
			const float D = FMath::Max(1.f, FVector::DotProduct(FVector(Cc.X, FrontY, Cc.Z) - CL, Fw));
			const float Half = D * FMath::Tan(FMath::DegreesToRadians(0.5f * Cam->FieldOfView)) - GCaseEdge;
			const float VL = CL.X - Half, VR = CL.X + Half;
			if (Left + W > VR) Left = VR - W;
			if (Left < VL) Left = 0.5f * (VL + VR) - 0.5f * W;
			static float LoggedSc = -1.f;
			if (FMath::Abs(Sc - CaseScaleTarget) < 1e-3f && Sc != LoggedSc && Sc > 1.f)
			{
				LoggedSc = Sc;
				LogLine(FString::Printf(TEXT("Case x%.2f: view %.1f..%.1f at depth %.1f, case %.1f..%.1f"), Sc, VL, VR, D, Left, Left + W));
			}
		}
		Loc.X = Left - Sc * (CaseOrigMin.X - O.X);
		const FTransform Want(CaseOrigXf.GetRotation(), Loc, CaseOrigXf.GetScale3D() * Sc);
		if (!CaseC->GetComponentTransform().Equals(Want, 1e-3f)) CaseC->SetWorldTransform(Want);
	}
	if (bActive && S.bSparkles && Current.Kind != 6 && FxISM.IsValid() && Now >= NextSparkle)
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
	if (Current.Kind == 6) Env = 0.f;   // speech sign: no alert light, the lid stays as it is (test c110: the empty lid lit up lavender)
	// the light comes from the case lid. Sign alerts: the lid itself glows in the alert colour. Alerts with text
	// on the lid: the lid stays blue and its glowing text is the light (his ask, Nov 29)
	bool bLidText = false;
	for (int32 i = 2; i < Texts.Num(); ++i)
	{
		const UTextRenderComponent* Tc = Texts[i].Comp.Get();
		if (Tc && Tc->ShouldRender() && !GetTextOf(Tc).IsEmpty()) bLidText = true;
	}
	if (UMaterialInstanceDynamic* Lid = LidMID)
	{
		const FLinearColor Want = bLidText ? LidOrig : FMath::Lerp(LidOrig, Col * 0.55f, FMath::Clamp(Env, 0.f, 1.f));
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
	// ---- light from the neon sign frame (his ask Nov 30 (2)): small, white, from just in front of the frame's bottom edge
	{
		UProceduralMeshComponent* NT = NeonTube.Get();
		const bool bOn = NT && NT->IsVisible() && S.bNeonFrame;
		// Dec 9 (3): the frame's light on him is part of its glow: it follows the 0.5 s fade in / out exactly
		const float Want = bOn ? GNeonLight * FMath::Clamp(S.LightStrength, 0.f, 3.f) * SignGlowK : 0.f;
		NeonLightLevel = Want;
		if (NeonLightLevel < 0.002f && Want <= 0.f) NeonLightLevel = 0.f;
		if (MPC && (NeonLightLevel > 0.f || LastNeonLight != 0.f))
		{
			const FTransform NX = NT ? NT->GetComponentTransform() : FTransform::Identity;
			const FVector P = NX.TransformPosition(FVector(1.5f, 0.f, -0.5f * NeonH));
			const float Rad = FMath::Max(10.f, (float)NX.TransformVector(FVector(0.f, NeonW, 0.f)).Size() * 1.1f);
			const float L = NeonLightLevel;
			const FLinearColor NC = SignWordsColor();   // light has the frame's (= the words') colour
			UKismetMaterialLibrary::SetVectorParameterValue(GetWorld(), MPC, TEXT("SignLight"), FLinearColor(L * NC.R, L * NC.G, L * NC.B, 0.f));
			UKismetMaterialLibrary::SetVectorParameterValue(GetWorld(), MPC, TEXT("SignLightPos"), FLinearColor(P.X, P.Y, P.Z, Rad));
			LastNeonLight = L;
		}
	}

	// ---- neon glow: bloom on bright pixels only while the neon text is up
	if (UCineCameraComponent* Cam = CamComp.Get())
	{
		FPostProcessSettings& PP = Cam->PostProcessSettings;
		const bool bNeon = S.bTextFX && bAlertRunning && bAlertShown && S.NeonGlow > 0.f;
		PP.bOverride_BloomThreshold = true;
		PP.BloomThreshold = bNeon ? 1.0f : -1.f;
		PP.bOverride_BloomIntensity = true;
		// letters stay at brightness 1 (no bloom on them, so their colour shows); sparkles still bloom
		// Dec 9 (3): while the sign is out, the neon bloom follows the sign's glow (none in flight, 0.5 s up / down)
		const bool bSignOut = (SignMesh.IsValid() && SignMesh->IsVisible()) || SignFlight != 0;
		PP.BloomIntensity = FMath::Max(FMath::Clamp(S.Bloom, 0.f, 8.f), bNeon ? 1.2f * S.NeonGlow * (bSignOut ? SignGlowK : 1.f) : 0.f);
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

	// ---- idle speed (his ask Nov 29: idle too jerky): Artdeck's sitting animation plays slower while no alert runs,
	// and our own looks / nods move slower and last longer
	const float Ts = FMath::Clamp(Settings.IdleSpeed, 0.3f, 1.f);
	for (FLeoCompData& C : P.Comps)
	{
		USkeletalMeshComponent* M = C.Comp.Get();
		if (!M || !P.Rigs.IsValidIndex(C.Rig)) continue;
		const bool bBase = P.Rigs[C.Rig].Main.IsValid() && P.Rigs[C.Rig].Main->GetName() == TEXT("Mascot_Leopard_Base");
		// look-hold: only the head + face run on their own slower clock (HeadPos); the body (feet kicking, arms) keeps
		// Artdeck's speed (his rule Nov 30)
		if (C.bMain && bBase && M->GetAnimationMode() == EAnimationMode::AnimationSingleNode)
		{
			const float BodyPos = M->GetPosition();
			const bool bOn = P.bDwellReady && GDwell > 1.f && !bAlertRunning && M->IsVisible() && P.DwellLen > 0.f;
			P.HeadW = FMath::FInterpTo(P.HeadW, bOn ? 1.f : 0.f, Dt, 3.f);
			if (P.HeadW <= 0.001f || P.HeadPos < 0.f) P.HeadPos = BodyPos;
			else
			{
				const float F = FMath::Fmod(FMath::Max(0.f, P.HeadPos), P.DwellLen) / GDwellBin;
				const int32 I0 = FMath::Clamp((int32)F, 0, P.DwellRate.Num() - 1), I1 = (I0 + 1) % P.DwellRate.Num();
				const float Dw = FMath::Lerp(P.DwellRate[I0], P.DwellRate[I1], FMath::Frac(F));   // 1 = moves / eye flicks, lower = holds
				// fade to the body's clock speed while blending out, so nothing jumps
				P.HeadPos = FMath::Fmod(P.HeadPos + Dt * Ts * FMath::Lerp(1.f, Dw, P.HeadW), P.DwellLen);
			}
		}
		const float Want = (bBase && !bAlertRunning) ? Ts : 1.f;
		if (M->GlobalAnimRateScale != Want) M->GlobalAnimRateScale = Want;
		// smooth playback: interpolate between Artdeck's keys (they were set to Step)
		if (UAnimSingleNodeInstance* SI = M->GetSingleNodeInstance())
		{
			if (UAnimSequence* Seq = Cast<UAnimSequence>(SI->GetAnimationAsset()))
			{
				const EAnimInterpolationType WantI = GAnimLinear ? EAnimInterpolationType::Linear : EAnimInterpolationType::Step;
				if (Seq->Interpolation != WantI)
				{
					if (!AnimInterpLogged.Contains(Seq->GetFName()))
					{
						AnimInterpLogged.Add(Seq->GetFName());
						LogLine(FString::Printf(TEXT("Anim %s: %d keys at %.1f fps, interpolation %s -> %s"), *Seq->GetName(), Seq->GetNumberOfSampledKeys(),
							Seq->GetSamplingFrameRate().AsDecimal(), Seq->Interpolation == EAnimInterpolationType::Step ? TEXT("Step") : TEXT("Linear"), GAnimLinear ? TEXT("Linear") : TEXT("Step")));
					}
					Seq->Interpolation = WantI;
				}
			}
		}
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
		// his ask Nov 30: hold each spot twice as long (GDwell) -> our own looks hold and rest longer too
		P.BehaviorEnd = Now + (bRest ? P.Rand.FRandRange(5.f, 10.f) * GDwell : P.Rand.FRandRange(1.8f, 3.f) * FMath::Max(1.f, GDwell * 0.75f)) / Ts;
		if (bRest) P.LastBehavior = 100;
		if (B == 2) GhostHop();
	}
	const float K = 1.f - FMath::Exp(-Dt * 4.f * Ts);
	P.Yaw += (P.TYaw - P.Yaw) * K;
	P.Tilt += (P.TTilt - P.Tilt) * K;
	const float NodT = (Now - P.NodPhase) * Ts;   // 3 nods in ~1.9 s at speed 1, then still
	P.Nod += ((P.bNodding && NodT < 1.9f ? 7.f * FMath::Sin(NodT * 2.f * PI * 1.6f) : P.TNod) - P.Nod) * FMath::Min(1.f, (P.bNodding ? 4.f : 1.f) * K);
	P.Chest += (P.TChest - P.Chest) * K;
	P.Brow += (P.TBrow - P.Brow) * (1.f - FMath::Exp(-Dt * 8.f));
	P.EyeX += (P.TEyeX - P.EyeX) * (1.f - FMath::Exp(-Dt * 10.f));
	// micro-movements: slow, uneven sway (a few sines that never line up) so a held look never freezes
	{
		const float t = Now;
		P.MicroYaw = GMicro * (0.9f * FMath::Sin(t * 0.41f + 0.3f) + 0.5f * FMath::Sin(t * 1.07f + 2.1f) + 0.25f * FMath::Sin(t * 2.3f));
		P.MicroTilt = GMicro * (0.6f * FMath::Sin(t * 0.53f + 1.7f) + 0.3f * FMath::Sin(t * 1.31f + 0.4f));
		P.MicroNod = GMicro * (0.6f * FMath::Sin(t * 0.37f + 4.0f) + 0.35f * FMath::Sin(t * 0.97f + 1.2f) + 0.2f * FMath::Sin(t * 2.7f + 0.8f));
	}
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
	bool bTraceStale = false;
	if (D->LastOut.Num() == CS.Num() && D->LastIn.Num() == CS.Num())
	{
		bool bStale = true;
		for (int32 k = 0; k < CS.Num(); ++k)
		{
			if (!CS[k].Equals(D->LastOut[k], 1e-5f)) { bStale = false; break; }
		}
		if (bStale && GDbgStale) CS = D->LastIn;
		bTraceStale = bStale;
	}
	D->LastIn = CS;
	// look-hold profile (his ask Nov 30): per slice of Artdeck's idle loop, how fast the head moves and how fast the eyes
	// move inside the head (raw animation). Head turns and eye flicks keep their speed; the rest of each head hold
	// plays slower so the whole hold lasts GDwell times as long.
	if (D->bMain && !P.bDwellReady && R.Main.IsValid() && R.Main->GetName() == TEXT("Mascot_Leopard_Base")
		&& Comp->GetAnimationMode() == EAnimationMode::AnimationSingleNode && !bTraceStale)
	{
		UAnimSingleNodeInstance* SI = Comp->GetSingleNodeInstance();
		UAnimSequenceBase* Seq = SI ? Cast<UAnimSequenceBase>(SI->GetAnimationAsset()) : nullptr;
		const int32* EI = D->Index.Find(FName(TEXT("Eye_L_black_jnt")));
		const int32* HI = D->Index.Find(FName(TEXT("Head_M")));
		if (Seq && EI && HI && CS.IsValidIndex(*EI) && CS.IsValidIndex(*HI))
		{
			if (P.DwellSeq.Get() != Seq)
			{
				P.DwellSeq = Seq;
				P.DwellLen = Seq->GetPlayLength();
				const int32 N = FMath::Max(1, FMath::CeilToInt(P.DwellLen / GDwellBin));
				P.DwellSum.Init(0.f, N); P.DwellSumE.Init(0.f, N); P.DwellCnt.Init(0, N); P.DwellRate.Init(1.f, N);
				P.DwellLastPos = -1.f;
				// head + face bones: everything under Neck_M, plus the second face chain under "head"
				P.HeadNames.Reset();
				TSet<int32> Seen;
				for (const TCHAR* Root : { TEXT("Neck_M"), TEXT("head") })
				{
					const int32* RI = D->Index.Find(FName(Root));
					if (!RI) continue;
					TArray<int32> St; St.Add(*RI);
					while (St.Num())
					{
						const int32 B = St.Pop();
						if (Seen.Contains(B)) continue;
						Seen.Add(B);
						P.HeadNames.Add(D->Names[B]);
						if (D->Kids.IsValidIndex(B)) St.Append(D->Kids[B]);
					}
				}
				const int32 NB = FMath::Max(1, FMath::CeilToInt(P.DwellLen / GHeadBin));
				P.HeadCache.Init(FTransform::Identity, NB * P.HeadNames.Num());
				P.HeadHave.Init(false, NB);
				LogLine(FString::Printf(TEXT("Look hold: head clock moves %d bones"), P.HeadNames.Num()));
			}
			// record the head pose relative to the chest for this moment of the loop
			if (const int32* CI = D->Index.Find(FName(TEXT("Chest_M"))))
			{
				const int32 K = P.HeadNames.Num();
				const int32 NB = P.HeadHave.Num();
				const int32 Hb = FMath::RoundToInt(Comp->GetPosition() / GHeadBin) % FMath::Max(1, NB);
				if (K > 0 && NB > 0 && !P.HeadHave[Hb] && CS.IsValidIndex(*CI))
				{
					for (int32 k = 0; k < K; ++k)
					{
						const int32* BI = D->Index.Find(P.HeadNames[k]);
						if (BI && CS.IsValidIndex(*BI)) P.HeadCache[Hb * K + k] = CS[*BI].GetRelativeTransform(CS[*CI]);
					}
					P.HeadHave[Hb] = true;
				}
			}
			const float Pos = Comp->GetPosition();
			const FVector Hd = CS[*HI].GetLocation();
			const FVector E = CS[*EI].GetRelativeTransform(CS[*HI]).GetLocation();   // eye inside the head
			const float Dp = Pos - P.DwellLastPos;
			if (P.DwellLastPos >= 0.f && Dp > 1e-4f && Dp < 0.2f)
			{
				const int32 Bi = FMath::Clamp((int32)(P.DwellLastPos / GDwellBin), 0, P.DwellSum.Num() - 1);
				P.DwellSum[Bi] += (float)FVector::Dist(Hd, P.DwellLastHead) / Dp;
				P.DwellSumE[Bi] += (float)FVector::Dist(E, P.DwellLastEye) / Dp;
				P.DwellCnt[Bi]++;
			}
			P.DwellLastPos = Pos;
			P.DwellLastHead = Hd;
			P.DwellLastEye = E;
			int32 Filled = 0;
			for (int32 c : P.DwellCnt) Filled += c > 0 ? 1 : 0;
			int32 HeadFilled = 0;
			for (bool h : P.HeadHave) HeadFilled += h ? 1 : 0;
			if (Filled >= P.DwellCnt.Num() - 1 && HeadFilled >= (int32)(P.HeadHave.Num() * 0.9f))
			{
				const int32 N = P.DwellSum.Num();
				auto Smooth = [N](const TArray<float>& In, TArray<float>& Out, float& Mx)
				{
					Out.Init(0.f, N); Mx = 0.f;
					for (int32 i = 0; i < N; ++i)
					{
						float Acc = 0.f;
						for (int32 k = -2; k <= 2; ++k) Acc += In[(i + k + N) % N];
						Out[i] = Acc / 5.f; Mx = FMath::Max(Mx, Out[i]);
					}
				};
				TArray<float> SH, SE; SH.Init(0.f, N); SE.Init(0.f, N);
				for (int32 i = 0; i < N; ++i) if (P.DwellCnt[i]) { SH[i] = P.DwellSum[i] / P.DwellCnt[i]; SE[i] = P.DwellSumE[i] / P.DwellCnt[i]; }
				TArray<float> BH, BE; float MxH, MxE;
				Smooth(SH, BH, MxH); Smooth(SE, BE, MxE);
				// his rule Nov 30: a head turn must never start slow. Moving = clearly faster than the slow drift, then
				// widened 0.1 s before / 0.15 s after so the whole turn (its start and its landing) runs at full speed.
				// Eye flicks the same, 0.05 s each side. Speed changes only happen inside the still part of a hold.
				TArray<bool> Mv; Mv.Init(false, N);
				TArray<float> H3; H3.Init(0.f, N);
				float Mx3 = 0.f;
				for (int32 i = 0; i < N; ++i) { H3[i] = (SH[(i + N - 1) % N] + SH[i] + SH[(i + 1) % N]) / 3.f; Mx3 = FMath::Max(Mx3, H3[i]); }
				// turns peak 3-5.5, his slow drift stays under ~1.35 (measured Nov 30): core = above 28% of the peak
				for (int32 i = 0; i < N; ++i) if (H3[i] > 0.28f * Mx3) for (int32 k = -2; k <= 3; ++k) Mv[(i + k + N) % N] = true;
				TArray<bool> Flick; Flick.Init(false, N);
				for (int32 i = 0; i < N; ++i)
				{
					const float S3 = (SE[(i + N - 1) % N] + SE[i] + SE[(i + 1) % N]) / 3.f;
					if (MxE > 0.f && S3 > 0.4f * MxE) for (int32 k = -1; k <= 1; ++k) Flick[(i + k + N) % N] = true;
				}
				// distance (in slices) to the nearest fast slice -> rate ramps 1 -> X over 4 slices inside a hold
				TArray<int32> Dist; Dist.Init(1000, N);
				for (int32 i = 0; i < N; ++i) if (Mv[i] || Flick[i]) Dist[i] = 0;
				for (int32 pass = 0; pass < 2; ++pass)
				{
					for (int32 i = 0; i < 2 * N; ++i) { const int32 a = i % N, b = (i + N - 1) % N; Dist[a] = FMath::Min(Dist[a], Dist[b] + 1); }
					for (int32 i = 2 * N; i > 0; --i) { const int32 a = i % N, b = (i + 1) % N; Dist[a] = FMath::Min(Dist[a], Dist[b] + 1); }
				}
				auto RateAt = [&](int32 i, float X) { return Dist[i] == 0 ? 1.f : FMath::Lerp(1.f, X, FMath::Min(1.f, Dist[i] / 3.f)); };
				P.DwellRate.Init(1.f, N);
				int32 Start = 0;
				for (int32 i = 0; i < N; ++i) if (Mv[i]) { Start = i; break; }
				int32 Holds = 0;
				FString Xs;
				for (int32 j = 0; j < N; )
				{
					if (Mv[(Start + j) % N]) { ++j; continue; }
					int32 Len = 0;
					while (j + Len < N && !Mv[(Start + j + Len) % N]) ++Len;
					const float H = Len * GDwellBin;
					auto HoldTime = [&](float X)
					{
						float T = 0.f;
						for (int32 k = 0; k < Len; ++k) T += GDwellBin / RateAt((Start + j + k) % N, X);
						return T;
					};
					float Lo = 0.08f, Hi = 1.f;
					for (int32 it = 0; it < 30; ++it) { const float Mid = 0.5f * (Lo + Hi); if (HoldTime(Mid) > GDwell * H) Lo = Mid; else Hi = Mid; }
					const float X = Hi;
					for (int32 k = 0; k < Len; ++k) { const int32 Ii = (Start + j + k) % N; P.DwellRate[Ii] = RateAt(Ii, X); }
					Xs += FString::Printf(TEXT(" %.2fs@x%.2f"), H, X);
					++Holds;
					j += Len;
				}
				TArray<float> Mh; Mh.Init(0.f, N);
				for (int32 i = 0; i < N; ++i) Mh[i] = Mv[i] ? 1.f : 0.f;
				// fill any head-pose gaps from the nearest recorded moment
				{
					const int32 NB = P.HeadHave.Num(), K = P.HeadNames.Num();
					TArray<bool> Had = P.HeadHave;
					for (int32 i = 0; i < NB; ++i)
					{
						if (Had[i]) continue;
						for (int32 d = 1; d < NB; ++d)
						{
							const int32 s = Had[(i + d) % NB] ? (i + d) % NB : (Had[(i - d + NB) % NB] ? (i - d + NB) % NB : -1);
							if (s < 0) continue;
							for (int32 k = 0; k < K; ++k) P.HeadCache[i * K + k] = P.HeadCache[s * K + k];
							break;
						}
						P.HeadHave[i] = true;
					}
				}
				P.bDwellReady = true;
				FString Map;
				for (int32 i = 0; i < N; ++i) Map += Mh[i] >= 0.5f ? TEXT("#") : (Flick[i] ? TEXT("e") : TEXT("."));
				LogLine(FString::Printf(TEXT("Look hold: idle loop %.2f s, %d head holds, hold x%.1f:%s  [%s]"), P.DwellLen, Holds, GDwell, *Xs, *Map));
			}
		}
	}
	// look-hold replay: head + face come from the recorded loop at the head's own (slower) clock; body untouched
	if (P.bDwellReady && P.HeadW > 0.001f && P.HeadPos >= 0.f && P.HeadNames.Num() > 0 && P.HeadHave.Num() > 0
		&& R.Main.IsValid() && R.Main->GetName() == TEXT("Mascot_Leopard_Base"))
	{
		const int32* CI = D->Index.Find(FName(TEXT("Chest_M")));
		if (CI && CS.IsValidIndex(*CI))
		{
			const int32 NB = P.HeadHave.Num(), K = P.HeadNames.Num();
			const float F = P.HeadPos / GHeadBin;
			const int32 B0 = FMath::Clamp((int32)F, 0, NB - 1), B1 = (B0 + 1) % NB;
			const float A = FMath::Frac(F);
			const FTransform Chest = CS[*CI];
			const float Hw = FMath::Clamp(P.HeadW, 0.f, 1.f);
			for (int32 k = 0; k < K; ++k)
			{
				const int32* BI = D->Index.Find(P.HeadNames[k]);
				if (!BI || !CS.IsValidIndex(*BI)) continue;
				const FTransform& T0 = P.HeadCache[B0 * K + k];
				const FTransform& T1 = P.HeadCache[B1 * K + k];
				FTransform Rel;
				Rel.SetLocation(FMath::Lerp(T0.GetLocation(), T1.GetLocation(), A));
				Rel.SetRotation(FQuat::Slerp(T0.GetRotation(), T1.GetRotation(), A).GetNormalized());
				Rel.SetScale3D(FMath::Lerp(T0.GetScale3D(), T1.GetScale3D(), A));
				const FTransform Tgt = Rel * Chest;
				FTransform& Cur = CS[*BI];
				if (Hw >= 0.999f) Cur = Tgt;
				else
				{
					Cur.SetLocation(FMath::Lerp(Cur.GetLocation(), Tgt.GetLocation(), Hw));
					Cur.SetRotation(FQuat::Slerp(Cur.GetRotation(), Tgt.GetRotation(), Hw).GetNormalized());
					Cur.SetScale3D(FMath::Lerp(Cur.GetScale3D(), Tgt.GetScale3D(), Hw));
				}
			}
		}
	}
	if (GTrace && TestFile && D->bMain)
	{
		// test only: raw animation pose per frame (find steps / held frames in Artdeck's animation)
		const int32* HI = D->Index.Find(FName(TEXT("Head_M")));
		const FVector H = (HI && CS.IsValidIndex(*HI)) ? CS[*HI].GetLocation() : FVector::ZeroVector;
		const int32* CI = D->Index.Find(FName(TEXT("Chest_M")));
		const FQuat Cq = (CI && CS.IsValidIndex(*CI)) ? CS[*CI].GetRotation() : FQuat::Identity;
		const int32* FI = D->Index.Find(FName(TEXT("Ankle_L")));
		if (!FI) FI = D->Index.Find(FName(TEXT("Toes_L")));
		const FVector Ft = (FI && CS.IsValidIndex(*FI)) ? CS[*FI].GetLocation() : FVector::ZeroVector;
		TestWrite(FString::Printf(TEXT("{\"ev\":\"pose\",\"t\":%.4f,\"rig\":\"%s\",\"vis\":%d,\"h\":[%.4f,%.4f,%.4f],\"cq\":[%.5f,%.5f,%.5f,%.5f],\"stale\":%d,\"rate\":%.2f,\"mode\":%d,\"pos\":%.4f,\"uro\":%d,\"skip\":%d,\"ov\":[%.3f,%.3f,%.3f],\"ft\":[%.4f,%.4f,%.4f],\"hp\":%.4f,\"hw\":%.3f}"),
			Now, *P.Rigs[D->Rig].Main->GetName(), Comp->IsVisible() ? 1 : 0, H.X, H.Y, H.Z, Cq.X, Cq.Y, Cq.Z, Cq.W, bTraceStale ? 1 : 0, Comp->GlobalAnimRateScale,
			(int32)Comp->GetAnimationMode(), Comp->GetAnimationMode() == EAnimationMode::AnimationSingleNode ? Comp->GetPosition() : -1.f,
			Comp->bEnableUpdateRateOptimizations ? 1 : 0, Comp->AnimUpdateRateParams ? Comp->AnimUpdateRateParams->UpdateRate : -1,
			(P.Yaw + P.MicroYaw) * P.Weight, (P.Tilt + P.MicroTilt) * P.Weight, (P.Nod + P.MicroNod) * P.Weight, Ft.X, Ft.Y, Ft.Z, P.HeadPos, P.HeadW));
	}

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
				RotateSubtree(CS, D->Kids, PB, Q((P.Tilt + P.MicroTilt) * Amt * Wt, (P.Yaw + P.MicroYaw) * Amt * Wt, (P.Nod + P.MicroNod) * Amt * Wt), &Pv);
			}
		}
		if (GDbgPivot == 0 && GDbgRot && CS.IsValidIndex(NeckB))
		{
			const FVector Pv = CS[NeckB].GetLocation();
			const FQuat Rq = Q((P.Tilt + P.MicroTilt) * 0.4f * Wt, (P.Yaw + P.MicroYaw) * 0.4f * Wt, (P.Nod + P.MicroNod) * 0.4f * Wt);
			RotateSubtree(CS, D->Kids, NeckB, Rq, &Pv);
			if (GDbgFace2 && CS.IsValidIndex(Face2)) RotateSubtree(CS, D->Kids, Face2, Rq, &Pv);
		}
		if (GDbgPivot == 0 && GDbgRot && CS.IsValidIndex(HeadB))
		{
			const FVector Pv = CS[HeadB].GetLocation();
			const FQuat Rq = Q((P.Tilt + P.MicroTilt) * 0.6f * Wt, (P.Yaw + P.MicroYaw) * 0.6f * Wt, (P.Nod + P.MicroNod) * 0.6f * Wt);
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

	// 3) sign: bend the arms so the hands hold the board's bottom corners (his ask Nov 29; Artdeck's pose holds it
	//    near the middle of the bottom edge). Two-bone IK shoulder -> elbow -> wrist, hand keeps its own angle.
	if (R.Main.IsValid() && R.Main->GetName() == TEXT("SK_LeopardMascot_Sign"))
	{
		const FTransform CX = Comp->GetComponentTransform();
		auto Up = [D](int32 From, const TCHAR* Want) -> int32
		{
			for (int32 B = D->Par.IsValidIndex(From) ? D->Par[From] : INDEX_NONE, n = 0; B != INDEX_NONE && n < 8; B = D->Par.IsValidIndex(B) ? D->Par[B] : INDEX_NONE, ++n)
			{
				const FString S = D->Names[B].ToString();
				if (S.Contains(Want) && !S.Contains(TEXT("Part"))) return B;
			}
			return INDEX_NONE;
		};
		for (int32 Side = 0; Side < 2; ++Side)
		{
			const int32 Wr = Bone(Side == 0 ? TEXT("Wrist_L") : TEXT("Wrist_R"));
			const int32 Fi = Bone(Side == 0 ? TEXT("MiddleFinger2_L") : TEXT("MiddleFinger2_R"));
			if (!CS.IsValidIndex(Wr) || !CS.IsValidIndex(Fi)) continue;
			const FVector GripCS = FMath::Lerp(CS[Wr].GetLocation(), CS[Fi].GetLocation(), GGripT);
			if (D->bMain) { SignPreGrip[Side] = CX.TransformPosition(GripCS); bHavePreGrip = true; }
			int32 El = Up(Wr, TEXT("Elbow"));
			if (El == INDEX_NONE) El = D->Par[Wr];
			int32 Sh = Up(El, TEXT("Shoulder"));
			if (Sh == INDEX_NONE && D->Par.IsValidIndex(El)) Sh = D->Par[El];
			if (!CS.IsValidIndex(El) || !CS.IsValidIndex(Sh)) continue;
			const FVector S = CS[Sh].GetLocation(), E = CS[El].GetLocation(), Wp = CS[Wr].GetLocation();
			if (D->bMain)
			{
				// how far the grip point can reach (sets the widest sign)
				SignReachC[Side] = CX.TransformPosition(S + (GripCS - Wp));
				SignReachL[Side] = CX.TransformVector(E - S).Size() + CX.TransformVector(Wp - E).Size();
				bHaveReach = true;
			}
			const float W = FMath::Clamp(SignIKWeight, 0.f, 1.f);
			if (W <= 0.001f || !Comp->IsVisible()) { if (D->bMain) SignIKMiss[Side] = 0.f; continue; }

			const FVector TgtW = Wp + W * ((CX.InverseTransformPosition(SignIKTarget[Side]) - (GripCS - Wp)) - Wp);
			const float A = (E - S).Size(), Bl = (Wp - E).Size();
			FVector ToT = TgtW - S;
			const float Dist = ToT.Size();
			if (A < 1e-3f || Bl < 1e-3f || Dist < 1e-3f) continue;
			const FVector Dir = ToT / Dist;
			const float Dc = FMath::Clamp(Dist, FMath::Abs(A - Bl) + 1e-3f, (A + Bl) * 0.999f);
			FVector Pole = (E - S) - Dir * FVector::DotProduct(E - S, Dir);
			if (!Pole.Normalize()) { Pole = FVector::CrossProduct(Dir, FVector::ForwardVector); if (!Pole.Normalize()) continue; }
			const float CosA = FMath::Clamp((A * A + Dc * Dc - Bl * Bl) / (2.f * A * Dc), -1.f, 1.f);
			const FVector E2 = S + Dir * A * CosA + Pole * A * FMath::Sqrt(FMath::Max(0.f, 1.f - CosA * CosA));
			const FQuat Hand0 = CS[Wr].GetRotation();
			RotateSubtree(CS, D->Kids, Sh, FQuat::FindBetweenNormals((E - S).GetSafeNormal(), (E2 - S).GetSafeNormal()), &S);
			const FVector E1 = CS[El].GetLocation();
			const FVector W1 = CS[Wr].GetLocation();
			RotateSubtree(CS, D->Kids, El, FQuat::FindBetweenNormals((W1 - E1).GetSafeNormal(), (S + Dir * Dc - E1).GetSafeNormal()), &E1);
			const FVector Wn = CS[Wr].GetLocation();
			RotateSubtree(CS, D->Kids, Wr, (Hand0 * CS[Wr].GetRotation().Inverse()).GetNormalized(), &Wn);
			if (D->bMain) { SignIKMiss[Side] = CX.TransformVector(TgtW - CS[Wr].GetLocation()).Size(); SignIKDbg[Side * 2] = CX.TransformVector(ToT).Size(); SignIKDbg[Side * 2 + 1] = CX.TransformVector(FVector(A + Bl, 0, 0)).Size(); }
		}
	}

	D->LastOut = CS;

	// 4) remember the final pose of the visible main mesh (source for the next blend)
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

// ================================================================ Santa hat (his ask Nov 30)
// Our own hat, built in code: white fluffy band just above the glasses, red cone over his spiky hair that bends back and
// flops to his left, white pom-pom on the tip, black outline like the rest of him (inverted hull). One copy is pinned to
// Head_M of each of his three meshes (sitting, sign, sax) and shows only while that mesh shows. Geometry is made in the
// mesh's rest-pose (component) space from measurements of his head, then moved into Head_M's space.
namespace
{
struct FHatPart
{
	TArray<FVector> V, N;
	TArray<int32> T;
	TArray<FVector2D> UV;
};

// a closed grid (rings x Segs, each ring a loop) -> triangles, smooth normals; Out = desired outward direction per vertex
static void HatGrid(FHatPart& P, const TArray<FVector>& Pts, const TArray<FVector>& Out, int32 Rings, int32 Segs, bool bCloseRings)
{
	const int32 Base = P.V.Num();
	P.V.Append(Pts);
	P.N.Append(Out);
	for (int32 r = 0; r < Rings; ++r) for (int32 s = 0; s < Segs; ++s) P.UV.Add(FVector2D((float)s / Segs, (float)r / FMath::Max(1, Rings - 1)));
	const int32 RL = bCloseRings ? Rings : Rings - 1;
	for (int32 r = 0; r < RL; ++r)
	{
		const int32 r2 = (r + 1) % Rings;
		for (int32 s = 0; s < Segs; ++s)
		{
			const int32 s2 = (s + 1) % Segs;
			const int32 a = Base + r * Segs + s, b = Base + r * Segs + s2, c = Base + r2 * Segs + s, d = Base + r2 * Segs + s2;
			P.T.Append({ a, b, d, a, d, c });
		}
	}
}

// UE draws a triangle's front where (C-A)x(B-A) points; turn every triangle to face its vertices' outward normals
// (or inward for the outline shell)
static void HatFixWinding(FHatPart& P, bool bInward)
{
	for (int32 i = 0; i + 2 < P.T.Num(); i += 3)
	{
		const FVector& A = P.V[P.T[i]]; const FVector& B = P.V[P.T[i + 1]]; const FVector& C = P.V[P.T[i + 2]];
		const FVector Fn = FVector::CrossProduct(C - A, B - A);
		const FVector Nn = P.N[P.T[i]] + P.N[P.T[i + 1]] + P.N[P.T[i + 2]];
		if ((FVector::DotProduct(Fn, Nn) < 0.f) != bInward) Swap(P.T[i + 1], P.T[i + 2]);
	}
}

static void HatNormalize(TArray<FVector>& N) { for (FVector& n : N) n = n.GetSafeNormal(); }

struct FHatGeo { FHatPart Red, White, Line; };

static void HatMakeGeometry(FHatGeo& G, float Back = 0.f, float ExtraTilt = 0.f)
{
	const float S = GHatSize;
	// hat frame in the rest pose: origin = brim centre, Z = hat axis (leans back by Tilt, to his left by Roll)
	const FVector O(0.f, GHatY - Back, GHatZ);
	const FQuat Q = FQuat(FVector(1, 0, 0), FMath::DegreesToRadians(GHatTilt + ExtraTilt)) * FQuat(FVector(0, 1, 0), FMath::DegreesToRadians(GHatRoll));
	auto ToComp = [&](const FVector& L) { return O + Q.RotateVector(L * S); };
	auto DirComp = [&](const FVector& L) { return Q.RotateVector(L).GetSafeNormal(); };
	// his head at brim height: half width 3.55, half depth 2.65 (measured from the mesh)
	const float Rx = 3.72f, Ry = 2.86f;

	// ---- red body: tube along a curve that rises over the hair, bends back and droops to his left
	const FVector B0(0, 0, -0.35f), B1(0, 0, 3.4f), B2(1.2f * GHatFlop, -1.0f, 6.1f), B3(4.6f * GHatFlop, -1.9f, 6.1f - 3.0f * GHatFlop);
	auto Bez = [&](float t) { const float u = 1 - t; return B0 * u * u * u + B1 * 3 * u * u * t + B2 * 3 * u * t * t + B3 * t * t * t; };
	const int32 NR = 40, NS = 28;
	TArray<FVector> Sp; Sp.SetNum(NR + 1);
	for (int32 i = 0; i <= NR; ++i) Sp[i] = Bez((float)i / NR);
	// rotation-minimising frame along the curve
	TArray<FVector> Tn, Xn, Yn; Tn.SetNum(NR + 1); Xn.SetNum(NR + 1); Yn.SetNum(NR + 1);
	for (int32 i = 0; i <= NR; ++i) Tn[i] = (Sp[FMath::Min(i + 1, NR)] - Sp[FMath::Max(i - 1, 0)]).GetSafeNormal();
	Xn[0] = FVector(1, 0, 0); Yn[0] = FVector::CrossProduct(Tn[0], Xn[0]).GetSafeNormal();
	for (int32 i = 1; i <= NR; ++i)
	{
		const FQuat R = FQuat::FindBetweenNormals(Tn[i - 1], Tn[i]);
		Xn[i] = R.RotateVector(Xn[i - 1]).GetSafeNormal();
		Yn[i] = FVector::CrossProduct(Tn[i], Xn[i]).GetSafeNormal();
	}
	FVector2D EndR;
	{
		TArray<FVector> Pts, Nrm;
		for (int32 i = 0; i <= NR; ++i)
		{
			const float t = (float)i / NR;
			// taper: full head size at the band, ~0.32 at the tip; the ellipse turns round as it narrows
			const float K = FMath::Lerp(1.f, 0.09f, FMath::Pow(t, 0.8f));
			const float Ex = Rx * K, Ey = FMath::Lerp(Ry, Rx, FMath::Min(1.f, t * 2.f)) * K;
			if (i == NR) EndR = FVector2D(Ex, Ey);
			for (int32 s = 0; s < NS; ++s)
			{
				const float A = 2.f * PI * s / NS;
				const float c = FMath::Cos(A), sn = FMath::Sin(A);
				// soft folds in the cloth toward the tip
				const float Fold = 1.f + 0.035f * FMath::Sin(5.f * A + 2.f) * FMath::SmoothStep(0.2f, 0.7f, t);
				const FVector L = Sp[i] + (Xn[i] * c * Ex + Yn[i] * sn * Ey) * Fold;
				Pts.Add(ToComp(L));
				Nrm.Add(DirComp(Xn[i] * c / FMath::Max(Ex, 0.01f) + Yn[i] * sn / FMath::Max(Ey, 0.01f)));
			}
		}
		HatGrid(G.Red, Pts, Nrm, NR + 1, NS, false);
	}

	// ---- white band: fluffy ring around the head at the bottom of the cone
	{
		const int32 NA = 64, NB = 14;
		const float Tube = 0.78f;
		TArray<FVector> Pts, Nrm;
		for (int32 a = 0; a < NA; ++a)
		{
			const float A = 2.f * PI * a / NA;
			const FVector C(FMath::Cos(A) * (Rx + 0.12f), FMath::Sin(A) * (Ry + 0.12f), 0.05f);
			const FVector Rad = FVector(FMath::Cos(A) / (Rx + 0.12f), FMath::Sin(A) / (Ry + 0.12f), 0.f).GetSafeNormal();
			for (int32 b = 0; b < NB; ++b)
			{
				const float Bt = 2.f * PI * b / NB;
				const FVector D = Rad * FMath::Cos(Bt) + FVector(0, 0, 1) * FMath::Sin(Bt);
				const float Fluff = 1.f + 0.07f * FMath::Sin(11.f * A) * FMath::Cos(3.f * Bt + A) + 0.04f * FMath::Sin(23.f * A + 1.f);
				const FVector P = C + D * Tube * Fluff * FVector(1.f, 1.f, 0.85f);
				Pts.Add(ToComp(P));
				Nrm.Add(DirComp(D));
			}
		}
		HatGrid(G.White, Pts, Nrm, NA, NB, true);
	}

	// ---- white pom-pom on the tip
	{
		const FVector Tip = Sp[NR] + Tn[NR] * 0.45f;
		const float Rp = 1.05f;
		const int32 NLat = 16, NLon = 24;
		TArray<FVector> Pts, Nrm;
		for (int32 la = 0; la <= NLat; ++la)
		{
			const float Th = PI * la / NLat;
			for (int32 lo = 0; lo < NLon; ++lo)
			{
				const float Ph = 2.f * PI * lo / NLon;
				const FVector D(FMath::Sin(Th) * FMath::Cos(Ph), FMath::Sin(Th) * FMath::Sin(Ph), FMath::Cos(Th));
				const float Fluff = 1.f + 0.06f * FMath::Sin(7.f * Ph) * FMath::Sin(5.f * Th) + 0.04f * FMath::Sin(13.f * Ph + 4.f * Th);
				Pts.Add(ToComp(Tip + D * Rp * Fluff));
				Nrm.Add(DirComp(D));
			}
		}
		HatGrid(G.White, Pts, Nrm, NLat + 1, NLon, false);
	}
	HatNormalize(G.Red.N); HatNormalize(G.White.N);
	HatFixWinding(G.Red, false); HatFixWinding(G.White, false);

	// ---- outline: both parts pushed out along their normals, drawn inside-out in black
	for (const FHatPart* Src : { &G.Red, &G.White })
	{
		const int32 Base = G.Line.V.Num();
		for (int32 i = 0; i < Src->V.Num(); ++i) { G.Line.V.Add(Src->V[i] + Src->N[i] * GHatLine); G.Line.N.Add(Src->N[i]); G.Line.UV.Add(Src->UV[i]); }
		for (int32 k : Src->T) G.Line.T.Add(Base + k);
	}
	HatFixWinding(G.Line, true);
	for (FVector& n : G.Line.N) n = -n;
}
}

void ULeopardToolsSubsystem::HatBuild()
{
	for (TWeakObjectPtr<UProceduralMeshComponent>& H : Hats) { if (H.IsValid()) H->DestroyComponent(); }
	Hats.Reset();
	HatOwners.Reset();
	AActor* A = SignActor.Get();
	if (!A) return;
	UMaterialInterface* RedBase = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Materials/MI_Cellshaded_RedPants.MI_Cellshaded_RedPants"));
	UMaterialInterface* WhiteBase = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Materials/MI_Cellshaded_EyesWhite.MI_Cellshaded_EyesWhite"));
	UMaterialInterface* LineMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Materials/MI_Cellshaded_EyesBlack.MI_Cellshaded_EyesBlack"));
	FHatGeo G;
	HatMakeGeometry(G);
	// his rule Dec 1: the sign-pose hat starts where it always sits and only slides back as the sign comes near his head.
	// The pushed-back hat is a rigid move of the normal one (brim origin + tilt), so it's a component transform blended in HatTick.
	const FVector On(0.f, GHatY, GHatZ), Ob(0.f, GHatY - GHatSignBack, GHatZ);
	const FQuat Qy(FVector(0, 1, 0), FMath::DegreesToRadians(GHatRoll));
	const FQuat Qn = FQuat(FVector(1, 0, 0), FMath::DegreesToRadians(GHatTilt)) * Qy;
	const FQuat Qb = FQuat(FVector(1, 0, 0), FMath::DegreesToRadians(GHatTilt + GHatSignTilt)) * Qy;
	const FTransform BackComp = FTransform(FQuat::Identity, -On) * FTransform(Qb * Qn.Inverse()) * FTransform(FQuat::Identity, Ob);
	SignHatIdx = INDEX_NONE;
	int32 Made = 0;
	for (USkeletalMeshComponent* M : { BaseMesh.Get(), SignMesh.Get(), SaxMesh.Get() })
	{
		if (!M || !M->GetSkinnedAsset()) continue;
		const FReferenceSkeleton& RS = M->GetSkinnedAsset()->GetRefSkeleton();
		const int32 HB = RS.FindBoneIndex(TEXT("Head_M"));
		if (HB == INDEX_NONE) continue;
		const FTransform HeadRef = FAnimationRuntime::GetComponentSpaceTransformRefPose(RS, HB);
		UProceduralMeshComponent* H = NewObject<UProceduralMeshComponent>(A, *FString::Printf(TEXT("LeopardSantaHat_%s"), *M->GetName()));
		H->SetupAttachment(M, TEXT("Head_M"));
		H->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		H->SetCastShadow(false);
		H->bUseAsyncCooking = false;
		H->RegisterComponent();
		A->AddInstanceComponent(H);
		auto Section = [&](int32 Idx, const FHatPart& P, UMaterialInterface* Mat, const FLinearColor* Col)
		{
			TArray<FVector> V, N;
			V.Reserve(P.V.Num()); N.Reserve(P.N.Num());
			for (const FVector& v : P.V) V.Add(HeadRef.InverseTransformPosition(v));
			for (const FVector& n : P.N) N.Add(HeadRef.InverseTransformVectorNoScale(n).GetSafeNormal());
			H->CreateMeshSection_LinearColor(Idx, V, P.T, N, P.UV, TArray<FLinearColor>(), TArray<FProcMeshTangent>(), false);
			if (Mat)
			{
				if (Col)
				{
					UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(Mat, H);
					MID->SetVectorParameterValue(TEXT("Color"), *Col);
					H->SetMaterial(Idx, MID);
				}
				else H->SetMaterial(Idx, Mat);
			}
		};
		const FLinearColor Red(0.42f, 0.012f, 0.014f), White(0.86f, 0.86f, 0.86f);
		const FHatGeo& Use = G;
		if (M == SignMesh.Get())
		{
			SignHatIdx = Hats.Num();
			SignHatBack = HeadRef * BackComp * HeadRef.Inverse();   // in Head_M space: head -> comp, push back, comp -> head
		}
		Section(0, Use.Red, RedBase, &Red);
		Section(1, Use.White, WhiteBase, &White);
		if (GHatLine > 0.f) Section(2, Use.Line, LineMat, nullptr);
		H->SetVisibility(false);
		Hats.Add(H);
		HatOwners.Add(M);
		++Made;
	}
	LogLine(FString::Printf(TEXT("Santa hat: %d copies, %d+%d+%d verts, red=%d white=%d line=%d, z %.2f tilt %.0f roll %.0f size %.2f"), Made,
		G.Red.V.Num(), G.White.V.Num(), G.Line.V.Num(), RedBase != nullptr, WhiteBase != nullptr, LineMat != nullptr, GHatZ, GHatTilt, GHatRoll, GHatSize));
}

void ULeopardToolsSubsystem::HatTick()
{
	if (HatGen != GHatGen || (Hats.Num() == 0 && HatGen < 0))
	{
		HatGen = GHatGen;
		HatBuild();
	}
	GHatOn = Settings.bSantaHat && Hats.Num() > 0;
	for (int32 i = 0; i < Hats.Num(); ++i)
	{
		UProceduralMeshComponent* H = Hats[i].Get();
		USkeletalMeshComponent* M = HatOwners.IsValidIndex(i) ? HatOwners[i].Get() : nullptr;
		if (!H) continue;
		const bool bOn = Settings.bSantaHat && M && M->IsVisible() && !M->bHiddenInGame;
		if (H->IsVisible() != bOn) H->SetVisibility(bOn);
		if (i == SignHatIdx && M)
		{
			// how near the sign is to his head (board centre to Head_M, in mesh units); no sign showing = far away
			HatSignDist = -1.f;
			UStaticMeshComponent* Bd = BoardInner.Get();
			if (Bd && Bd->IsVisible())
				HatSignDist = FVector::Dist(Bd->GetComponentLocation(), M->GetSocketLocation(TEXT("Head_M"))) / FMath::Max(1e-3f, M->GetComponentScale().X);
			const float Want = (HatSignDist >= 0.f && HatSignDist < GHatFar) ? 1.f : 0.f;
			// slides back over GHatNear s once the sign is close; sign gone / away: back to normal over 0.3 s
			const float Dt = GetWorld()->GetDeltaSeconds();
			HatBackW = Want > HatBackW ? FMath::Min(Want, HatBackW + Dt / FMath::Max(0.01f, GHatNear)) : FMath::Max(Want, HatBackW - Dt / 0.3f);
			FTransform T;
			T.Blend(FTransform::Identity, SignHatBack, FMath::SmoothStep(0.f, 1.f, HatBackW));
			if (!H->GetRelativeTransform().Equals(T, 1e-4f)) H->SetRelativeTransform(T);
		}
	}
}
// ================================================================ Christmas outfit (his ask Dec 1, his picture)
// "make the character's jacket be red with snowflakes ... give the character brown Santa boots with white fur at the top".
// Materials: MI_Xmas_Jacket (red + white 6-arm snowflakes glued to the rest pose), MI_Xmas_Shirt / MI_Xmas_Skin (his shoes
// live in the shirt slot and his shins in the skin slot: both brown below rest height 1.5 = the boot). Fur: a fluffy white
// ring with a black outline round each shin at the boot top, pinned to Knee_L / Knee_R of each of his three meshes.
void ULeopardToolsSubsystem::XmasBuild()
{
	for (TWeakObjectPtr<UProceduralMeshComponent>& C : Cuffs) { if (C.IsValid()) C->DestroyComponent(); }
	Cuffs.Reset();
	CuffOwners.Reset();
	AActor* A = SignActor.Get();
	if (!A) return;
	const TCHAR* Dir = TEXT("/Game/LeopardTools/");
	auto Load = [&](const TCHAR* N) { UMaterialInterface* M = LoadObject<UMaterialInterface>(nullptr, *FString::Printf(TEXT("%s%s.%s"), Dir, N, N)); if (M) KeepAlive.Add(M); return M; };
	UMaterialInterface* XJacket = Load(TEXT("MI_Xmas_Jacket"));
	UMaterialInterface* XShirt = Load(TEXT("MI_Xmas_Shirt"));
	UMaterialInterface* XSkin = Load(TEXT("MI_Xmas_Skin"));
	UMaterialInterface* XPants = Load(TEXT("MI_Xmas_Pants"));   // his ask Dec 1 (2): green pants
	UMaterialInterface* WhiteBase = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Materials/MI_Cellshaded_EyesWhite.MI_Cellshaded_EyesWhite"));
	UMaterialInterface* LineMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Characters/MiniLep/Materials/MI_Cellshaded_EyesBlack.MI_Cellshaded_EyesBlack"));
	const bool bFirst = XmasSwaps.Num() == 0;
	int32 NSwap = 0, NCuff = 0;
	for (USkeletalMeshComponent* M : { BaseMesh.Get(), SignMesh.Get(), SaxMesh.Get() })
	{
		if (!M || !M->GetSkinnedAsset()) continue;
		if (bFirst)
		{
			const TPair<const TCHAR*, UMaterialInterface*> Want[] = { { TEXT("Jacket"), XJacket }, { TEXT("shirt"), XShirt }, { TEXT("Skin"), XSkin }, { TEXT("Pants_red"), XPants } };
			for (const auto& W : Want)
			{
				const int32 Slot = M->GetMaterialIndex(FName(W.Key));
				if (Slot == INDEX_NONE || !W.Value) continue;
				FXmasSwap S; S.M = M; S.Slot = Slot; S.Orig = M->GetMaterial(Slot); S.Xmas = W.Value;
				if (S.Orig) KeepAlive.Add(S.Orig);
				XmasSwaps.Add(S);
				++NSwap;
			}
		}
		// fur cuffs: torus round each shin (rest pose), shin axis from Knee to Ankle
		const FReferenceSkeleton& RS = M->GetSkinnedAsset()->GetRefSkeleton();
		for (int32 Side = 0; Side < 2; ++Side)
		{
			const int32 KB = RS.FindBoneIndex(Side == 0 ? TEXT("Knee_L") : TEXT("Knee_R"));
			const int32 AB = RS.FindBoneIndex(Side == 0 ? TEXT("Ankle_L") : TEXT("Ankle_R"));
			if (KB == INDEX_NONE || AB == INDEX_NONE) continue;
			const FTransform KneeRef = FAnimationRuntime::GetComponentSpaceTransformRefPose(RS, KB);
			const FVector K = KneeRef.GetLocation(), An = FAnimationRuntime::GetComponentSpaceTransformRefPose(RS, AB).GetLocation();
			const FVector Ax = (K - An).GetSafeNormal();
			// the shin mesh is centred slightly in front of the bone line (measured: x +-3.0, y 0.03 at z 1.5)
			const float T = FMath::Clamp((K.Z - GCuffZ) / FMath::Max(0.01f, K.Z - An.Z), 0.f, 1.f);
			FVector Ctr = FMath::Lerp(K, An, T);
			Ctr.X = FMath::Sign(K.X) * 3.0f; Ctr.Y = 0.03f;
			const FVector U = FVector::CrossProduct(Ax, FVector(0, 0, 1)).IsNearlyZero() ? FVector(1, 0, 0) : FVector::CrossProduct(FVector(0, 1, 0), Ax).GetSafeNormal();
			const FVector Vv = FVector::CrossProduct(Ax, U).GetSafeNormal();
			FHatPart Fur, Line;
			{
				const int32 NA = 40, NB = 12;
				TArray<FVector> Pts, Nrm;
				for (int32 a = 0; a < NA; ++a)
				{
					const float Ang = 2.f * PI * a / NA;
					const FVector Rad = U * FMath::Cos(Ang) + Vv * FMath::Sin(Ang);
					const FVector C0 = Ctr + Rad * GCuffR;
					for (int32 b = 0; b < NB; ++b)
					{
						const float Bt = 2.f * PI * b / NB;
						const FVector D = Rad * FMath::Cos(Bt) + Ax * FMath::Sin(Bt);
						const float Fluff = 1.f + 0.08f * FMath::Sin(9.f * Ang + Side) * FMath::Cos(3.f * Bt + Ang) + 0.05f * FMath::Sin(17.f * Ang + 1.f);
						Pts.Add(C0 + D * GCuffTube * Fluff);
						Nrm.Add(D);
					}
				}
				HatGrid(Fur, Pts, Nrm, NA, NB, true);
				HatNormalize(Fur.N);
				HatFixWinding(Fur, false);
				for (int32 i = 0; i < Fur.V.Num(); ++i) { Line.V.Add(Fur.V[i] + Fur.N[i] * GHatLine * 0.8f); Line.N.Add(Fur.N[i]); Line.UV.Add(Fur.UV[i]); }
				Line.T = Fur.T;
				HatFixWinding(Line, true);
				for (FVector& n : Line.N) n = -n;
			}
			UProceduralMeshComponent* H = NewObject<UProceduralMeshComponent>(A, *FString::Printf(TEXT("LeopardFurCuff_%s_%d"), *M->GetName(), Side));
			H->SetupAttachment(M, RS.GetBoneName(KB));
			H->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			H->SetCastShadow(false);
			H->bUseAsyncCooking = false;
			H->RegisterComponent();
			A->AddInstanceComponent(H);
			auto Section = [&](int32 Idx, const FHatPart& P, UMaterialInterface* Mat, bool bWhite)
			{
				TArray<FVector> V, N;
				for (const FVector& v : P.V) V.Add(KneeRef.InverseTransformPosition(v));
				for (const FVector& n : P.N) N.Add(KneeRef.InverseTransformVectorNoScale(n).GetSafeNormal());
				H->CreateMeshSection_LinearColor(Idx, V, P.T, N, P.UV, TArray<FLinearColor>(), TArray<FProcMeshTangent>(), false);
				if (!Mat) return;
				if (bWhite)
				{
					UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(Mat, H);
					MID->SetVectorParameterValue(TEXT("Color"), FLinearColor(0.86f, 0.86f, 0.86f));
					H->SetMaterial(Idx, MID);
				}
				else H->SetMaterial(Idx, Mat);
			};
			Section(0, Fur, WhiteBase, true);
			if (GHatLine > 0.f) Section(1, Line, LineMat, false);
			H->SetVisibility(false);
			Cuffs.Add(H);
			CuffOwners.Add(M);
			++NCuff;
		}
	}
	bXmasBuilt = true;
	LogLine(FString::Printf(TEXT("Christmas outfit: %d slot swaps (jacket=%d shirt=%d skin=%d pants=%d), %d fur cuffs, cuff z %.2f r %.2f tube %.2f"),
		XmasSwaps.Num(), XJacket != nullptr, XShirt != nullptr, XSkin != nullptr, XPants != nullptr, NCuff, GCuffZ, GCuffR, GCuffTube));
}

void ULeopardToolsSubsystem::XmasTick()
{
	if (!bXmasBuilt || XmasGen != GXmasGen)
	{
		if (!SignActor.IsValid() || !BaseMesh.IsValid()) return;
		XmasGen = GXmasGen;
		XmasBuild();
	}
	const bool bOn = Settings.bXmasOutfit;
	XmasOnSlots = 0;
	for (const FXmasSwap& S : XmasSwaps)
	{
		USkeletalMeshComponent* M = S.M.Get();
		if (!M) continue;
		UMaterialInterface* Want = bOn ? S.Xmas : S.Orig;
		if (Want && M->GetMaterial(S.Slot) != Want) M->SetMaterial(S.Slot, Want);
		if (M->GetMaterial(S.Slot) == S.Xmas) ++XmasOnSlots;
	}
	XmasCuffsVis = 0;
	for (int32 i = 0; i < Cuffs.Num(); ++i)
	{
		UProceduralMeshComponent* C = Cuffs[i].Get();
		USkeletalMeshComponent* M = CuffOwners.IsValidIndex(i) ? CuffOwners[i].Get() : nullptr;
		if (!C) continue;
		const bool bVis = bOn && M && M->IsVisible() && !M->bHiddenInGame;
		if (C->IsVisible() != bVis) C->SetVisibility(bVis);
		XmasCuffsVis += bVis ? 1 : 0;
	}
}

// ================================================================ neon tube sign frame (his ask Nov 30 (2))
// "neon tubing cylinder shaped glowing white with curved corners", a little light like the lid's neon. A round tube along a
// rounded rectangle around the board (board units: Y across, Z up, X toward the camera), a soft additive glow shell
// around it, and a small white light from it onto him (MPC SignLight, read by the cel shader).
namespace
{
static void NeonRing(FHatPart& P, float A, float B, float Rc, float R)
{
	const int32 NC = 12, NS = 16;
	TArray<FVector2D> Path, Out;   // centreline points + outward normals in the board plane (Y, Z)
	const FVector2D Cs[4] = { FVector2D(A - Rc, B - Rc), FVector2D(-(A - Rc), B - Rc), FVector2D(-(A - Rc), -(B - Rc)), FVector2D(A - Rc, -(B - Rc)) };
	for (int32 c = 0; c < 4; ++c)
	{
		for (int32 i = 0; i <= NC; ++i)
		{
			const float Ang = HALF_PI * (c + (float)i / NC);
			const FVector2D D(FMath::Cos(Ang), FMath::Sin(Ang));
			Path.Add(Cs[c] + D * Rc);
			Out.Add(D);
		}
	}
	TArray<FVector> Pts, Nrm;
	for (int32 k = 0; k < Path.Num(); ++k)
	{
		for (int32 s = 0; s < NS; ++s)
		{
			const float Ph = 2.f * PI * s / NS;
			const FVector N = FVector(0.f, Out[k].X, Out[k].Y) * FMath::Cos(Ph) + FVector(1.f, 0.f, 0.f) * FMath::Sin(Ph);
			Pts.Add(FVector(0.f, Path[k].X, Path[k].Y) + N * R);
			Nrm.Add(N);
		}
	}
	HatGrid(P, Pts, Nrm, Path.Num(), NS, true);
	HatFixWinding(P, false);
}
}

void ULeopardToolsSubsystem::NeonSetup(AActor* A, USkeletalMeshComponent* SM, FName Socket)
{
	UMaterialInterface* TubeMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/LeopardTools/M_NeonTube.M_NeonTube"));
	UMaterialInterface* HaloMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/LeopardTools/M_NeonHalo.M_NeonHalo"));
	if (!A || !TubeMat || !HaloMat) { LogLine(FString::Printf(TEXT("Neon frame: missing tube=%d halo=%d"), TubeMat != nullptr, HaloMat != nullptr)); return; }
	auto Make = [&](const TCHAR* Name) -> UProceduralMeshComponent*
	{
		UProceduralMeshComponent* C = NewObject<UProceduralMeshComponent>(A, Name);
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->SetCastShadow(false);
		C->bUseAsyncCooking = false;
		if (SignPivot.IsValid()) C->SetupAttachment(SignPivot.Get());
		else if (SM) C->SetupAttachment(SM, Socket);
		C->RegisterComponent();
		A->AddInstanceComponent(C);
		C->SetVisibility(false);
		return C;
	};
	NeonTube = Make(TEXT("LeopardNeonTube"));
	NeonHalo = Make(TEXT("LeopardNeonHalo"));
	// his report Nov 30 (2): the transparency glow rule must only touch the neon glow (not confetti / background specks).
	// This copy of the glow shape never draws on screen; it only marks custom stencil 77, which M_LeopardAlphaFlip reads.
	NeonMask = Make(TEXT("LeopardNeonMask"));
	NeonMask->SetRenderInMainPass(false);
	NeonMask->SetRenderInDepthPass(false);
	NeonMask->SetRenderCustomDepth(true);
	NeonMask->SetCustomDepthStencilValue(77);
	if (IConsoleVariable* CV = IConsoleManager::Get().FindConsoleVariable(TEXT("r.CustomDepth")))
	{
		if (CV->GetInt() < 3) CV->Set(3, ECVF_SetByCode);   // 3 = custom depth with stencil
	}
	NeonTubeMID = UMaterialInstanceDynamic::Create(TubeMat, NeonTube.Get());
	NeonHaloMID = UMaterialInstanceDynamic::Create(HaloMat, NeonHalo.Get());
	KeepAlive.Add(NeonTubeMID);
	KeepAlive.Add(NeonHaloMID);
	LogLine(TEXT("Neon frame: ready"));
}

void ULeopardToolsSubsystem::NeonShow(bool bOn)
{
	for (UProceduralMeshComponent* C : { NeonTube.Get(), NeonHalo.Get(), NeonMask.Get() }) { if (C && C->IsVisible() != bOn) C->SetVisibility(bOn); }
}

void ULeopardToolsSubsystem::NeonPlace(const FTransform& Rel, float W, float H)
{
	UProceduralMeshComponent* T = NeonTube.Get();
	UProceduralMeshComponent* G = NeonHalo.Get();
	const bool bOn = Settings.bNeonFrame && T && G;
	if (!bOn) { NeonShow(false); return; }
	for (UStaticMeshComponent* C : { BoardFrame.Get(), BoardOutline.Get() }) { if (C && C->IsVisible()) C->SetVisibility(false); }
	// F12 sliders (his ask Nov 30 (3)): glow strength / size, tube brightness
	const float HaloR = FMath::Max(GNeonR + 0.05f, Settings.SignGlowSize);
	const FVector4 Key(FMath::RoundToFloat(W * 200.f), FMath::RoundToFloat(H * 200.f), GNeonR * 1000.f + GNeonCorner, FMath::RoundToFloat(HaloR * 200.f));
	if (Key != NeonBuiltKey)
	{
		NeonBuiltKey = Key;
		NeonW = W; NeonH = H;
		const float A = 0.5f * W, B = 0.5f * H;
		const float Rc = FMath::Clamp(GNeonCorner, GNeonR * 1.5f, FMath::Min(A, B) * 0.95f);
		FHatPart Tube, Halo;
		NeonRing(Tube, A, B, Rc, GNeonR);
		NeonRing(Halo, A, B, Rc, HaloR);
		T->CreateMeshSection_LinearColor(0, Tube.V, Tube.T, Tube.N, Tube.UV, TArray<FLinearColor>(), TArray<FProcMeshTangent>(), false);
		G->CreateMeshSection_LinearColor(0, Halo.V, Halo.T, Halo.N, Halo.UV, TArray<FLinearColor>(), TArray<FProcMeshTangent>(), false);
		T->SetMaterial(0, NeonTubeMID);
		G->SetMaterial(0, NeonHaloMID);
		if (UProceduralMeshComponent* Mk = NeonMask.Get())
		{
			Mk->CreateMeshSection_LinearColor(0, Halo.V, Halo.T, Halo.N, Halo.UV, TArray<FLinearColor>(), TArray<FProcMeshTangent>(), false);
			Mk->SetMaterial(0, NeonTubeMID);   // opaque; only drawn into the stencil pass
		}
	}
	// x0.25: slider 3 (default) = tube renders the words' colour (measured: emissive 3 burned to near white f1d1f8,
	// 1 = d8a3e9, letters c282dc); higher still goes brighter / whiter
	if (NeonTubeMID) NeonTubeMID->SetScalarParameterValue(TEXT("Glow"), Settings.SignTube * 0.25f);
	if (NeonHaloMID) NeonHaloMID->SetScalarParameterValue(TEXT("Glow"), Settings.SignGlow);
	// his rule (Nov 30 (4)): the neon frame is the same colour as the sign's words
	const FLinearColor NC = SignWordsColor();
	for (UMaterialInstanceDynamic* M : { NeonTubeMID, NeonHaloMID })
	{
		if (!M) continue;
		FLinearColor Have;
		M->GetVectorParameterValue(FHashedMaterialParameterInfo(TEXT("Color")), Have);
		if (!Have.Equals(NC, 1e-3f)) M->SetVectorParameterValue(TEXT("Color"), NC);
	}
	for (UProceduralMeshComponent* C : { T, G, NeonMask.Get() })
	{
		if (C && !C->GetRelativeTransform().Equals(Rel, 1e-4f)) C->SetRelativeTransform(Rel);
	}
	NeonShow(true);
}