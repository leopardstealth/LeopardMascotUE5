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

// ================================================================ pose data (changes 1 + 2)
struct FLeoCompData
{
	TWeakObjectPtr<USkeletalMeshComponent> Comp;
	int32 Rig = INDEX_NONE;
	bool bMain = false;
	int32 NumBones = 0;
	TArray<FName> Names;
	TArray<TArray<int32>> Kids;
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
	FFileHelper::SaveStringToFile(Stamp + Line + LINE_TERMINATOR, *(FPaths::ProjectSavedDir() / TEXT("LeopardAlertFX.log")),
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
	TrackAlerts(Now);
	GhostTick(Now);
	TextTick(Now, Dt);
	FxTick(Now, Dt);
	PoseTick(Now, Dt);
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
			for (int32 i = 0; i < H.Num(); ++i)
			{
				const uint8* Item = H.GetRawPtr(i);
				FString Id = PId ? PropString(PId, Item) : FString();
				if (Id.IsEmpty() || Id == TEXT("0")) Id = PropString(PUser, Item) + PropString(PType, Item) + PropString(PCheer, Item) + PropString(PGift, Item) + PropString(PMonths, Item);
				if (SeenIds.Contains(Id)) continue;
				SeenIds.Add(Id);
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
				else if (!Recip.IsEmpty() || TL.Contains(TEXT("gift"))) A.Kind = 3;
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
				if (SeenIds.Num() > 2000) SeenIds.Reset();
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
	GhostHop();
	ConfettiAt = Now + 0.35f;
	LogLine(FString::Printf(TEXT("Alert start: kind %d tier %d bits %d count %d name %s (pending left %d)"), Current.Kind, Current.Tier, Current.Bits, Current.Count, *Current.Name, Pending.Num()));
}

void ULeopardToolsSubsystem::OnAlertEnd(float Now)
{
	bAlertRunning = false;
	AlertEnd = Now;
	LogLine(FString::Printf(TEXT("Alert end after %.1f s"), Now - AlertStart));
}

FLinearColor ULeopardToolsSubsystem::AlertColor() const
{
	switch (Current.Kind)
	{
	case 5:
		if (Current.Bits >= 10000) return FLinearColor(1.f, 0.15f, 0.15f);
		if (Current.Bits >= 5000) return FLinearColor(0.2f, 0.5f, 1.f);
		if (Current.Bits >= 1000) return FLinearColor(0.1f, 1.f, 0.6f);
		if (Current.Bits >= 100) return FLinearColor(0.7f, 0.3f, 1.f);
		return FLinearColor(0.8f, 0.8f, 0.9f);
	case 3: case 4: return FLinearColor(1.f, 0.35f, 0.75f);
	case 1: case 2:
		switch (Current.Tier)
		{
		case 0: return FLinearColor(0.2f, 0.6f, 1.f);
		case 2: return FLinearColor(0.1f, 1.f, 0.9f);
		case 3: return FLinearColor(1.f, 0.8f, 0.1f);
		default: return FLinearColor(0.65f, 0.3f, 1.f);
		}
	default: return FLinearColor(1.f, 0.8f, 0.1f);
	}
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
static const float GMaxInner = 18.f;        // ~57 world units wide at most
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
		Info.LimitLocal = (i == 2) ? 8.2f : (i >= 3 ? 9.f : 0.f);
		if (NeonMat)
		{
			Info.Neon = UMaterialInstanceDynamic::Create(NeonMat, T);
			KeepAlive.Add(Info.Neon);
			Info.Neon->SetScalarParameterValue(TEXT("Glow"), 1.f);
			T->SetTextMaterial(Info.Neon);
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
	if (!SM || !User || !Cube || !Empty || !MatIn || !MatOut) return;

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
	const bool bFx = S.bTextFX && bAlertRunning;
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

		// full name instead of Artdeck's shortened one (long names shrink to fit instead)
		if (S.bFitSign && bAlertRunning && !FullName.IsEmpty() && (i == 0 || i == 2))
		{
			FString Cur = GetTextOf(Tc).ToString().TrimStartAndEnd();
			Cur.RemoveFromEnd(TEXT("..."));
			Cur.RemoveFromEnd(TEXT("…"));
			if (Cur.Len() >= 3 && Cur.Len() < FullName.Len() && FullName.StartsWith(Cur, ESearchCase::IgnoreCase))
			{
				Tc->SetText(FText::FromString(FullName));
			}
		}

		// colour + neon
		FColor Want = Info.OrigColor;
		float Glow = 1.f;
		if (bFx)
		{
			FLinearColor L;
			switch (i)
			{
			case 0: case 2: L = Col; break;
			case 1: L = FMath::Lerp(FLinearColor::White, Col, 0.25f); break;
			case 4: L = FMath::Lerp(Col, FLinearColor::White, 0.3f); break;
			default: L = FLinearColor(Info.OrigColor); break;
			}
			Want = L.ToFColor(true);
			Glow = 2.f + 0.5f * FMath::Sin(T * 6.f);
		}
		if (Tc->TextRenderColor != Want) Tc->SetTextRenderColor(Want);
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

	USkeletalMeshComponent* SM = SignMesh.Get();
	const bool bSignShown = SM && SM->IsVisible();
	if (bSignShown && !bSignWasShown) SignShownAt = Now;
	bSignWasShown = bSignShown;

	if (bSignSetup && Texts.Num() >= 2)
	{
		const float N0 = Natural(Texts[0]);
		const float N1 = Natural(Texts[1]);
		const float Need = FMath::Max(N0, N1) + GMargin;
		const float Target = S.bFitSign ? FMath::Clamp(Need, GDefInner, GMaxInner) : GDefInner;
		BoardInnerW = (FMath::Abs(Target - BoardInnerW) < 0.01f || !bSignShown) ? Target : FMath::Lerp(BoardInnerW, Target, FMath::Min(1.f, Dt * 12.f));
		SetSize(Texts[0], N0, BoardInnerW - GMargin);
		SetSize(Texts[1], N1, BoardInnerW - GMargin);

		const float Open = S.bSmoothPoses ? FMath::SmoothStep(0.f, 1.f, FMath::Clamp((Now - SignShownAt) / 0.35f, 0.f, 1.f)) : 1.f;
		const float W = BoardInnerW * FMath::Lerp(0.2f, 1.f, Open);
		const float Hh = GInnerH * FMath::Lerp(0.2f, 1.f, Open);
		auto Place = [&](UStaticMeshComponent* C, float X, float Thick, float Wd, float Ht)
		{
			if (!C) return;
			const FTransform Local(FRotator::ZeroRotator, FVector(X, GBoardCenter.Y, GBoardCenter.Z), FVector(Thick, Wd, Ht) / 100.f);
			C->SetRelativeTransform(Local * UserTextRel);
			if (C->IsVisible() != bSignShown) C->SetVisibility(bSignShown);
		};
		Place(BoardFrame.Get(), -0.52f, 0.4f, W + 2 * GBorder, Hh + 2 * GBorder);
		Place(BoardInner.Get(), -0.31f, 0.02f, W, Hh);
		Place(BoardOutline.Get(), -0.58f, 0.4f, W + 2 * GBorder + 0.3f, Hh + 2 * GBorder + 0.3f);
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
	if (Texts.Num() > 2 && Texts[2].Comp.IsValid() && Current.Kind >= 3 && Current.Kind <= 4) return Texts[2].Comp->GetComponentLocation();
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
	for (int32 i = 0; i < N && Particles.Num() < 400; ++i)
	{
		FLeoParticle P;
		P.P = At + FVector(FMath::FRandRange(-14.f, 14.f), FMath::FRandRange(2.f, 8.f), FMath::FRandRange(8.f, 14.f));
		P.V = FVector(FMath::FRandRange(-45.f, 45.f), FMath::FRandRange(0.f, 25.f), FMath::FRandRange(25.f, 70.f));
		P.R = FRotator(FMath::FRandRange(0.f, 360.f), FMath::FRandRange(0.f, 360.f), FMath::FRandRange(0.f, 360.f));
		P.RV = FRotator(FMath::FRandRange(-400.f, 400.f), FMath::FRandRange(-400.f, 400.f), FMath::FRandRange(-400.f, 400.f));
		P.Size = FVector(0.05f, FMath::FRandRange(0.7f, 1.1f), FMath::FRandRange(0.4f, 0.6f));
		P.C = Palette[FMath::RandRange(0, 4)];
		P.Born = Now;
		P.Life = FMath::FRandRange(3.f, 4.5f);
		P.Phase = FMath::FRandRange(0.f, 6.28f);
		P.Glow = 1.2f;
		Particles.Add(P);
	}
}

void ULeopardToolsSubsystem::FxTick(float Now, float Dt)
{
	const FLeopardAlertSettings& S = Settings;
	AActor* A = SignActor.Get();
	if (!A) return;
	const bool bActive = bAlertRunning || Now < PreviewUntil;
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
		P.V = FVector(0, 0, FMath::FRandRange(1.f, 4.f));
		P.R = FRotator(0.f, 0.f, 45.f);
		P.RV = FRotator(0.f, 0.f, FMath::FRandRange(-90.f, 90.f));
		const float Sz = FMath::FRandRange(0.5f, 1.1f);
		P.Size = FVector(0.05f, Sz, Sz);
		P.C = FMath::Lerp(Col, FLinearColor::White, FMath::FRandRange(0.3f, 0.7f));
		P.Born = Now;
		P.Life = FMath::FRandRange(0.5f, 0.9f);
		P.Glow = 3.f;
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
		P.V.Z -= (P.bSparkle ? 0.f : 55.f) * Dt;
		P.V *= FMath::Max(0.f, 1.f - (P.bSparkle ? 0.f : 1.1f) * Dt);
		P.P += P.V * Dt;
		if (!P.bSparkle) P.P.X += FMath::Sin(Now * 5.f + P.Phase) * 8.f * Dt;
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
		Env = FMath::Clamp(T / 0.25f, 0.f, 1.f) * (0.75f + 0.25f * FMath::Sin(T * 6.f));
	}
	else if (Now - AlertEnd < 0.6f)
	{
		Env = 1.f - (Now - AlertEnd) / 0.6f;
	}
	Env *= FMath::Clamp(S.LightStrength, 0.f, 3.f);
	if (MPC && (Env > 0.f || LastLight != 0.f))
	{
		const FLinearColor L = Col * (0.6f * Env);
		UKismetMaterialLibrary::SetVectorParameterValue(GetWorld(), MPC, TEXT("AlertLight"), FLinearColor(L.R, L.G, L.B, 0.f));
		UKismetMaterialLibrary::SetVectorParameterValue(GetWorld(), MPC, TEXT("AlertLightPos"), FLinearColor(Anchor.X, Anchor.Y + 30.f, Anchor.Z + 8.f, 0.f));
		LastLight = Env;
	}

	// ---- neon glow: bloom on bright pixels only while the neon text is up
	if (UCineCameraComponent* Cam = CamComp.Get())
	{
		FPostProcessSettings& PP = Cam->PostProcessSettings;
		const bool bNeon = S.bTextFX && bAlertRunning && S.NeonGlow > 0.f;
		PP.bOverride_BloomThreshold = true;
		PP.BloomThreshold = bNeon ? 1.0f : -1.f;
		PP.bOverride_BloomIntensity = true;
		PP.BloomIntensity = FMath::Max(FMath::Clamp(S.Bloom, 0.f, 8.f), bNeon ? S.NeonGlow : 0.f);
	}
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
		const bool bRest = P.LastBehavior >= 0 && P.Rand.FRand() < 0.45f;
		P.TYaw = P.TTilt = P.TNod = P.TChest = P.TBrow = P.TEyeX = 0.f;
		P.bNodding = false;
		int32 B = -1;
		if (!bRest)
		{
			do { B = P.Rand.RandRange(0, 8); } while (B == P.LastBehavior);
			switch (B)
			{
			case 0: P.TYaw = 22.f; P.TEyeX = -1.f; break;                         // look to his right (screen left)
			case 1: P.TYaw = -22.f; P.TEyeX = 1.f; break;                         // look to screen right
			case 2: P.TYaw = -30.f; P.TNod = -4.f; P.TBrow = 1.f; P.TEyeX = 1.f; break;   // check on the Ghost
			case 3: P.TTilt = (P.Rand.FRand() < 0.5f) ? 11.f : -11.f; P.TBrow = 0.5f; break;      // curious head tilt
			case 4: P.bNodding = true; break;                                     // nod along
			case 5: P.TNod = -9.f; P.TBrow = 1.f; break;                          // look up
			case 6: P.TChest = -5.f; P.TNod = -6.f; break;                        // stretch back
			case 7: P.TBrow = 1.f; break;                                         // eyebrows at chat
			case 8: P.TEyeX = (P.Rand.FRand() < 0.5f) ? 1.f : -1.f; break;              // shifty eyes
			}
			P.LastBehavior = B;
		}
		P.BehaviorEnd = Now + (bRest ? P.Rand.FRandRange(1.5f, 3.5f) : P.Rand.FRandRange(1.8f, 3.8f));
		if (B == 2) GhostHop();
	}
	const float K = 1.f - FMath::Exp(-Dt * 4.f);
	P.Yaw += (P.TYaw - P.Yaw) * K;
	P.Tilt += (P.TTilt - P.Tilt) * K;
	P.Nod += ((P.bNodding ? 6.f * FMath::Sin(Now * 7.f) : P.TNod) - P.Nod) * K;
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

static void RotateSubtree(TArray<FTransform>& CS, const TArray<TArray<int32>>& Kids, int32 B, const FQuat& R)
{
	if (!CS.IsValidIndex(B)) return;
	const FVector Pivot = CS[B].GetLocation();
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

// squash a bone (and its children) vertically about its pivot: blinks
static void SquashSubtree(TArray<FTransform>& CS, const TArray<TArray<int32>>& Kids, int32 B, float S)
{
	if (!CS.IsValidIndex(B)) return;
	const FVector Pivot = CS[B].GetLocation();
	TArray<int32, TInlineAllocator<16>> Stack;
	Stack.Add(B);
	while (Stack.Num())
	{
		const int32 D = Stack.Pop(EAllowShrinking::No);
		if (!CS.IsValidIndex(D)) continue;
		FVector L = CS[D].GetLocation() - Pivot;
		L.Z *= S;
		CS[D].SetLocation(Pivot + L);
		// local axis closest to vertical gets the squash
		const FQuat Q = CS[D].GetRotation();
		const float Ax = FMath::Abs(Q.GetAxisX().Z), Ay = FMath::Abs(Q.GetAxisY().Z), Az = FMath::Abs(Q.GetAxisZ().Z);
		FVector Sc = CS[D].GetScale3D();
		if (Ax >= Ay && Ax >= Az) Sc.X *= S; else if (Ay >= Az) Sc.Y *= S; else Sc.Z *= S;
		CS[D].SetScale3D(Sc);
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
		D->Index.Reset();
		for (int32 i = 0; i < CS.Num(); ++i) { D->Names[i] = Comp->GetBoneName(i); D->Index.Add(D->Names[i], i); }
		for (int32 i = 0; i < CS.Num(); ++i)
		{
			const FName Parent = Comp->GetParentBone(D->Names[i]);
			if (const int32* Pi = D->Index.Find(Parent)) { if (*Pi != i) D->Kids[*Pi].Add(i); }
		}
	}
	FLeoRig& R = P.Rigs[D->Rig];
	const float Now = World->GetTimeSeconds();

	// 1) blend from the previous pose
	const float Ta = (Now - R.TransStart) / GTransDur;
	if (Settings.bSmoothPoses && Ta >= 0.f && Ta < 1.f && R.From.Num() > 0)
	{
		const float W = FMath::SmoothStep(0.f, 1.f, Ta);
		for (int32 i = 0; i < CS.Num(); ++i)
		{
			if (const FTransform* F = R.From.Find(D->Names[i]))
			{
				FTransform Out;
				Out.SetLocation(FMath::Lerp(F->GetLocation(), CS[i].GetLocation(), W));
				Out.SetRotation(FQuat::Slerp(F->GetRotation(), CS[i].GetRotation(), W).GetNormalized());
				Out.SetScale3D(FMath::Lerp(F->GetScale3D(), CS[i].GetScale3D(), W));
				CS[i] = Out;
			}
		}
	}

	// 2) idle variety on top (mascot faces +Y, up is +Z)
	auto Bone = [D](const TCHAR* N) { const int32* I = D->Index.Find(FName(N)); return I ? *I : INDEX_NONE; };
	const float Wt = P.Weight;
	if (Wt > 0.001f)
	{
		auto Q = [](float TiltDeg, float YawDeg, float NodDeg) { return FQuat(FRotator(TiltDeg, YawDeg, NodDeg)); };
		if (FMath::Abs(P.Chest) > 0.01f) RotateSubtree(CS, D->Kids, Bone(TEXT("Chest_M")), Q(0.f, 0.f, P.Chest * Wt));
		RotateSubtree(CS, D->Kids, Bone(TEXT("Neck_M")), Q(P.Tilt * 0.4f * Wt, P.Yaw * 0.4f * Wt, P.Nod * 0.4f * Wt));
		RotateSubtree(CS, D->Kids, Bone(TEXT("Head_M")), Q(P.Tilt * 0.6f * Wt, P.Yaw * 0.6f * Wt, P.Nod * 0.6f * Wt));
		if (P.Brow > 0.01f)
		{
			const FVector Up = FVector(0, 0, 0.45f * P.Brow * Wt);
			for (const TCHAR* N : { TEXT("Eyebrow_L_1"), TEXT("Eyebrow_L_2"), TEXT("Eyebrow_L_3"), TEXT("Eyebrow_R_1"), TEXT("Eyebrow_R_2"), TEXT("Eyebrow_R_3") })
				OffsetSubtree(CS, D->Kids, Bone(N), Up);
		}
		if (FMath::Abs(P.EyeX) > 0.01f)
		{
			const FVector Side = FVector(0.35f * P.EyeX * Wt, 0, 0);
			for (const TCHAR* N : { TEXT("Eye_L_black_jnt"), TEXT("Eye_L_dots_jnt"), TEXT("Eye_R_black_jnt"), TEXT("Eye_R_dots_jnt") })
				OffsetSubtree(CS, D->Kids, Bone(N), Side);
		}
	}
	if (P.Blink > 0.01f)
	{
		const float S = 1.f - 0.9f * P.Blink;
		for (const TCHAR* N : { TEXT("Eye_L_white_jnt"), TEXT("Eye_L_black_jnt"), TEXT("Eye_L_dots_jnt"), TEXT("Eye_R_white_jnt"), TEXT("Eye_R_black_jnt"), TEXT("Eye_R_dots_jnt") })
			SquashSubtree(CS, D->Kids, Bone(N), S);
	}

	// 3) remember the final pose of the visible main mesh (source for the next blend)
	if (D->bMain && Comp->IsVisible())
	{
		R.SnapNames = D->Names;
		R.Snap = CS;
	}
}
