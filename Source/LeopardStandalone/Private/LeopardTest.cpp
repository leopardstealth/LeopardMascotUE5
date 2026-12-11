// Test mode for Claude's build/run/look loop. Started with:
//   LeopardStandalone.exe -LeoTest -LeoTestOut=<dir> [-LeoTestScript=<file>] [-LeoTestScale=2] -RenderOffScreen -ResX=1920 -ResY=1080 -windowed
// Plays a script of test alerts, saves frames (PNG with alpha) + report.jsonl into <dir>, then quits.
// Never saves his settings, mutes audio, runs a fixed 30 fps clock so runs are comparable.
#include "LeopardToolsSubsystem.h"

#include "Async/Async.h"
#include "ProceduralMeshComponent.h"
#include "AudioDevice.h"
#include "Sound/SoundSubmix.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LevelScriptActor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "CineCameraComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "TimerManager.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/SlateRenderer.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include "UnrealClient.h"
#include "UObject/UnrealType.h"

static std::atomic<int32> GTestPending{ 0 };
extern int32 GLeoWriteRetried;   // LeopardAlertFX.cpp
void LeoSetDebug(const FString& Key, float V);   // LeopardAlertFX.cpp

static const TCHAR* GDefaultScript = TEXT(
	"# default run\n"
	"mark idle\n"
	"wait 20\n"
	"name TestViewer\n"
	"mark prime\n sub 0\n idle 40\n wait 2\n"
	"mark tier1\n sub 1\n idle 40\n wait 2\n"
	"mark tier2\n sub 2\n idle 40\n wait 2\n"
	"mark tier3\n sub 3\n idle 40\n wait 2\n"
	"mark resub\n resub 1 14\n idle 40\n wait 2\n"
	"mark gift\n gift 1\n idle 40\n wait 2\n"
	"mark bomb20\n bomb 20\n idle 60\n wait 2\n"
	"mark cheer100\n cheer 100\n idle 40\n wait 2\n"
	"mark cheer10000\n cheer 10000\n idle 40\n wait 2\n"
	"name ThisIsAVeryLongTwitchName25\n"
	"mark longname\n sub 1\n idle 40\n wait 2\n"
	"name TestViewer\n"
	"mark queue\n queue\n idle 90\n wait 2\n"
	"mark preview\n preview\n wait 4\n"
	"quit\n");

static FString JsonEsc(const FString& In)
{
	FString O;
	O.Reserve(In.Len() + 8);
	for (TCHAR C : In)
	{
		if (C == TEXT('"')) O += TEXT("\\\"");
		else if (C == TEXT('\\')) O += TEXT("\\\\");
		else if (C == TEXT('\n')) O += TEXT("\\n");
		else if (C == TEXT('\r')) O += TEXT("\\r");
		else if (C < 32) O += TEXT(" ");
		else O.AppendChar(C);
	}
	return O;
}

static FText TestTextOf(const UTextRenderComponent* T)
{
	static FTextProperty* TextProp = FindFProperty<FTextProperty>(UTextRenderComponent::StaticClass(), TEXT("Text"));
	return TextProp ? TextProp->GetPropertyValue_InContainer(T) : FText();
}

void ULeopardToolsSubsystem::TestWrite(const FString& Line)
{
	if (!TestFile) return;
	FTCHARToUTF8 U(*(Line + TEXT("\n")));
	TestFile->Serialize((void*)U.Get(), U.Length());
	TestFile->Flush();
}

void ULeopardToolsSubsystem::TestBegin()
{
	if (!FParse::Param(FCommandLine::Get(), TEXT("LeoTest"))) return;
	bTest = true;
	if (!FParse::Value(FCommandLine::Get(), TEXT("LeoTestOut="), TestOut)) TestOut = FPaths::ProjectSavedDir() / TEXT("LeoTest");
	IFileManager::Get().MakeDirectory(*TestOut, true);
	FString ScriptPath, Script;
	if (FParse::Value(FCommandLine::Get(), TEXT("LeoTestScript="), ScriptPath) && FFileHelper::LoadFileToString(Script, *ScriptPath)) {}
	else Script = GDefaultScript;
	FParse::Value(FCommandLine::Get(), TEXT("LeoTestMax="), TestMaxTime);
	FParse::Value(FCommandLine::Get(), TEXT("LeoTestEvery="), TestEvery);
	TestEvery = FMath::Max(1, TestEvery);
	TArray<FString> Lines;
	Script.ParseIntoArrayLines(Lines);
	for (FString L : Lines)
	{
		L.TrimStartAndEndInline();
		if (!L.IsEmpty() && !L.StartsWith(TEXT("#"))) TestSteps.Add(L);
	}
	TestFile = IFileManager::Get().CreateFileWriter(*(TestOut / TEXT("report.jsonl")));
	TestWrite(FString::Printf(TEXT("{\"ev\":\"begin\",\"steps\":%d,\"cmd\":\"%s\"}"), TestSteps.Num(), *JsonEsc(FCommandLine::Get())));

	// fixed 30 fps clock (game time steps 1/30 s each frame, paced to real time when it can keep up)
	if (GEngine)
	{
		GEngine->bUseFixedFrameRate = true;
		GEngine->FixedFrameRate = 30.f;
	}
	// start from default settings (his saved tweaks would hide things, e.g. Alert light 0); scripts use "set" to change them
	Settings = FLeopardAlertSettings();
	Settings.MaxFps = 30;
	if (UWorld* World = GetWorld())
	{
		// safety net: quit even if the scene never loads
		FTimerHandle H;
		World->GetTimerManager().SetTimer(H, FTimerDelegate::CreateLambda([this]()
		{
			TestWrite(TEXT("{\"ev\":\"timeout\"}"));
			FPlatformMisc::RequestExit(false);
		}), TestMaxTime, false);
	}
}

void ULeopardToolsSubsystem::TestDumpScene()
{
	AActor* A = SignActor.Get();
	if (!A) return;
	TInlineComponentArray<USceneComponent*> Comps(A);
	for (USceneComponent* C : Comps)
	{
		FString Mats;
		if (UPrimitiveComponent* P = Cast<UPrimitiveComponent>(C))
		{
			for (int32 m = 0; m < P->GetNumMaterials(); ++m)
			{
				UMaterialInterface* M = P->GetMaterial(m);
				Mats += (m ? TEXT(",") : TEXT("")) + (M ? M->GetName() : FString(TEXT("-")));
			}
		}
		FString Extra;
		if (USkeletalMeshComponent* S = Cast<USkeletalMeshComponent>(C))
		{
			Extra = FString::Printf(TEXT(",\"bones\":%d,\"mesh\":\"%s\""), S->GetNumBones(), S->GetSkeletalMeshAsset() ? *S->GetSkeletalMeshAsset()->GetName() : TEXT(""));
		}
		else if (UStaticMeshComponent* M = Cast<UStaticMeshComponent>(C))
		{
			Extra = FString::Printf(TEXT(",\"mesh\":\"%s\""), M->GetStaticMesh() ? *M->GetStaticMesh()->GetName() : TEXT(""));
		}
		const FVector L = C->GetComponentLocation();
		TestWrite(FString::Printf(TEXT("{\"ev\":\"comp\",\"name\":\"%s\",\"class\":\"%s\",\"parent\":\"%s\",\"socket\":\"%s\",\"vis\":%d,\"render\":%d,\"loc\":[%.2f,%.2f,%.2f],\"mats\":\"%s\"%s}"),
			*JsonEsc(C->GetName()), *C->GetClass()->GetName(), C->GetAttachParent() ? *JsonEsc(C->GetAttachParent()->GetName()) : TEXT(""),
			*C->GetAttachSocketName().ToString(), C->IsVisible() ? 1 : 0, C->ShouldRender() ? 1 : 0, L.X, L.Y, L.Z, *JsonEsc(Mats), *Extra));
	}
	// level BP variables (names only + simple values) to see the queue / flags
	if (ALevelScriptActor* LSA = GetWorld()->GetLevelScriptActor())
	{
		FString Vars;
		for (TFieldIterator<FProperty> It(LSA->GetClass(), EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			Vars += It->GetName() + TEXT("(") + It->GetCPPType() + TEXT(") ");
		}
		TestWrite(FString::Printf(TEXT("{\"ev\":\"levelvars\",\"vars\":\"%s\"}"), *JsonEsc(Vars)));
	}
}

bool ULeopardToolsSubsystem::TestRunStep(const FString& Line, float Now)
{
	TArray<FString> W;
	Line.ParseIntoArrayWS(W);
	if (W.Num() == 0) return true;
	const FString Cmd = W[0].ToLower();
	auto I = [&](int32 Idx, int32 Def) { return W.IsValidIndex(Idx) ? FCString::Atoi(*W[Idx]) : Def; };
	auto F = [&](int32 Idx, float Def) { return W.IsValidIndex(Idx) ? FCString::Atof(*W[Idx]) : Def; };
	TestWrite(FString::Printf(TEXT("{\"ev\":\"step\",\"t\":%.3f,\"line\":\"%s\"}"), Now, *JsonEsc(Line)));

	if (Cmd == TEXT("wait")) { TestNext = Now + F(1, 1.f); return true; }
	if (Cmd == TEXT("idle"))
	{
		// wait until no alert has been running and the queue has been empty for 1.5 s (max N s)
		if (TestIdleUntil < 0.f) { TestIdleUntil = Now + F(1, 40.f); TestIdleSince = -1.f; }
		bool bBusy = bAlertRunning || IsSpeechBusy() || HeldGifts.Num() > 0 || VoiceCurN != 0;
		if (ALevelScriptActor* LSA = GetWorld()->GetLevelScriptActor())
		{
			if (RunningProp && RunningProp->GetPropertyValue_InContainer(LSA)) bBusy = true;
			if (QueueProp) { FScriptArrayHelper H(QueueProp, QueueProp->ContainerPtrToValuePtr<void>(LSA)); if (H.Num() > 0) bBusy = true; }
		}
		if (bBusy) TestIdleSince = -1.f; else if (TestIdleSince < 0.f) TestIdleSince = Now;
		const bool bDone = (TestIdleSince >= 0.f && Now - TestIdleSince > 1.5f) || Now > TestIdleUntil;
		if (bDone)
		{
			if (Now > TestIdleUntil) TestWrite(FString::Printf(TEXT("{\"ev\":\"idle_timeout\",\"t\":%.3f}"), Now));
			TestIdleUntil = -1.f;
		}
		return bDone;
	}
	if (Cmd == TEXT("mark")) { TestLabel = W.IsValidIndex(1) ? W[1] : FString(); return true; }
	if (Cmd == TEXT("name")) { Settings.TestName = W.IsValidIndex(1) ? Line.Mid(Line.Find(W[1])) : TEXT("TestViewer"); return true; }
	if (Cmd == TEXT("sub")) { QuickSub(I(1, 1)); return true; }
	if (Cmd == TEXT("resub")) { const int32 T = Settings.Tier, M = Settings.Months; Settings.Tier = I(1, 1); Settings.Months = I(2, 6); SendSub(true); Settings.Tier = T; Settings.Months = M; return true; }
	if (Cmd == TEXT("gift")) { const int32 T = Settings.Tier; Settings.Tier = I(1, 1); SendGift(false); Settings.Tier = T; return true; }
	if (Cmd == TEXT("bomb")) { QuickGift(I(1, 5)); return true; }
	// Dec 11: "bombt N TIER" = a gift bomb of tier 2/3 subs; "giftm RECIP MONTHS TIER" = one gift of N months
	if (Cmd == TEXT("bombt")) { const int32 T = Settings.Tier; Settings.Tier = I(2, 3); QuickGift(I(1, 5)); Settings.Tier = T; return true; }
	if (Cmd == TEXT("giftm"))
	{
		FTwitchSubscription Sub;
		Sub.Author.DisplayName = Settings.TestName; Sub.Author.Name = Settings.TestName.ToLower(); Sub.Author.UserId = TEXT("0");
		Sub.bWasGift = true; Sub.SubGiftSize = -1;
		Sub.GiftRecipientUsername = W.IsValidIndex(1) ? W[1] : TEXT("LuckyViewer");
		Sub.NumMonthsSubscribed = I(2, 6);
		{ const int32 Tr = I(3, 1); Sub.SubscriptionType = Tr == 3 ? ETwitchSubscriptionType::TST_Third : Tr == 2 ? ETwitchSubscriptionType::TST_Second : ETwitchSubscriptionType::TST_First; }
		NoteName(Settings.TestName);
		HandleTwitchSubTest(Sub);
		return true;
	}
	// Dec 11: "ads N" writes the ads file like Streamer.bot does (no N = text without a number)
	if (Cmd == TEXT("ads")) { FFileHelper::SaveStringToFile(W.IsValidIndex(1) ? W[1] : FString(TEXT("ads")), *AdsFile()); return true; }
	if (Cmd == TEXT("cheer")) { QuickCheer(I(1, 100)); return true; }
	if (Cmd == TEXT("queue")) { QueueTest(); return true; }
	if (Cmd == TEXT("menu")) { ToggleMenu(); return true; }   // F12 menu open/closed (for a picture of it)
	if (Cmd == TEXT("bombflag"))   // Artdeck's "skip the next single gift" flag, as it is when no bomb came lately
	{
		ALevelScriptActor* LSA = GetWorld()->GetLevelScriptActor();
		if (LSA && RecentBombProp) RecentBombProp->SetPropertyValue_InContainer(LSA, I(1, 0) != 0);
		return true;
	}
	if (Cmd == TEXT("replay"))
	{
		// "replay file" forgets the copy in memory and the names first = what a restart of the app does
		if (W.IsValidIndex(1) && W[1] == TEXT("file")) { LastItem.Reset(); LastFullName.Reset(); RecentNames.Reset(); LoadLastAlert(); }
		ReplayLast();
		TestWrite(FString::Printf(TEXT("{\"ev\":\"replay\",\"t\":%.3f,\"say\":\"%s\"}"), Now, *JsonEsc(LastAction)));
		return true;
	}
if (Cmd == TEXT("twsub") || Cmd == TEXT("twcheer"))
	{
		// fire through the Twitch connection's own delegate (tests the full-name pass-through end to end)
		UTwitchChatConnector* C = HookedConn.Get();
		FTwitchMessageAuthor Au;
		Au.DisplayName = Settings.TestName; Au.Name = Settings.TestName.ToLower(); Au.UserId = TEXT("0");
		bool bOk = false;
		if (C && Cmd == TEXT("twsub"))
		{
			FTwitchSubscription Sub;
			Sub.Author = Au; Sub.bWasNewSub = true; Sub.NumMonthsSubscribed = 1;
			const int32 T = I(1, 1);
			Sub.SubscriptionType = T == 0 ? ETwitchSubscriptionType::TST_PRIME : T == 2 ? ETwitchSubscriptionType::TST_Second : T == 3 ? ETwitchSubscriptionType::TST_Third : ETwitchSubscriptionType::TST_First;
			bOk = C->OnNewSubscription.ExecuteIfBound(Sub);
		}
		else if (C)
		{
			FTwitchCheer Ch;
			Ch.Message.Author = Au; Ch.Bits = FMath::Max(1, I(1, 100)); Ch.Message.MessageBody = FString::Printf(TEXT("Cheer%d"), Ch.Bits);
			bOk = C->OnCheer.ExecuteIfBound(Ch);
		}
		TestWrite(FString::Printf(TEXT("{\"ev\":\"twitch_fire\",\"ok\":%d,\"hooked\":%d}"), bOk ? 1 : 0, C ? 1 : 0));
		return true;
	}
	// keys through Slate, so they take the same path as his keyboard (F11 replay, Space speech, Esc cancel, F12 menu)
	if ((Cmd == TEXT("key") || Cmd == TEXT("keydown") || Cmd == TEXT("keyup")) && W.IsValidIndex(1) && FSlateApplication::IsInitialized())
	{
		const FKey K(*W[1]);
		const FKeyEvent Ev(K, FModifierKeysState(), 0, false, 0, 0);
		bool bDown = false, bUp = false;
		if (Cmd != TEXT("keyup")) bDown = FSlateApplication::Get().ProcessKeyDownEvent(Ev);
		if (Cmd != TEXT("keydown")) bUp = FSlateApplication::Get().ProcessKeyUpEvent(Ev);
		TestWrite(FString::Printf(TEXT("{\"ev\":\"key\",\"t\":%.3f,\"key\":\"%s\",\"how\":\"%s\",\"down\":%d,\"up\":%d,\"say\":\"%s\"}"), Now, *JsonEsc(W[1]), *Cmd, bDown ? 1 : 0, bUp ? 1 : 0, *JsonEsc(LastAction)));
		return true;
	}
	if (Cmd == TEXT("speechwav")) { SpeechTestWav = W.IsValidIndex(1) ? Line.Mid(Line.Find(W[1])) : FString(); return true; }
	if (Cmd == TEXT("say")) { SpeechSay(W.IsValidIndex(1) ? Line.Mid(Line.Find(W[1])) : FString()); return true; }
	// AFK mode (his ask Dec 6): afk 1|0 (as if by menu), cam AGE (a fake camera reading: seconds since his face was seen),
	// resubmsg MONTHS message... (a resub with its own message, as Twitch sends it), voicetest
	if (Cmd == TEXT("afk")) { AfkSet(F(1, 1.f) > 0.5f, TEXT("menu")); return true; }
	if (Cmd == TEXT("cam")) { bAfkCamFake = true; AfkCamReading(F(1, 0.f), TEXT("test")); return true; }
	if (Cmd == TEXT("voicetest")) { VoiceTest(); return true; }
	if (Cmd == TEXT("resubmsg"))
	{
		FTwitchSubscription Sub;
		Sub.Author.DisplayName = Settings.TestName; Sub.Author.Name = Settings.TestName.ToLower(); Sub.Author.UserId = TEXT("0");
		Sub.bWasResub = true; Sub.SubscriptionType = ETwitchSubscriptionType::TST_First;
		Sub.NumMonthsSubscribed = W.IsValidIndex(1) ? FCString::Atoi(*W[1]) : 14;
		Sub.MessageBody = W.IsValidIndex(2) ? Line.Mid(Line.Find(W[2], ESearchCase::CaseSensitive, ESearchDir::FromStart, Line.Find(W[1]) + W[1].Len())) : FString();
		HandleTwitchSubTest(Sub);
		return true;
	}
	if (Cmd == TEXT("speechready"))
	{
		// wait (max N s) until the helper has loaded its model
		if (TestIdleUntil < 0.f) TestIdleUntil = Now + F(1, 30.f);
		const bool bDone = SpeechStatus().Contains(TEXT("helper: ready")) || Now > TestIdleUntil;
		if (bDone) { TestWrite(FString::Printf(TEXT("{\"ev\":\"speech_ready\",\"t\":%.3f,\"status\":\"%s\"}"), Now, *JsonEsc(SpeechStatus()))); TestIdleUntil = -1.f; }
		return bDone;
	}
	// a real single gifted sub as Twitch sends it: a 1-sub community-gift note, then the gift with its recipient
	// a gifted resub as Twitch sends it (his report Dec 4): the RECIPIENT shares a gifted sub with their months, no recipient field
	if (Cmd == TEXT("giftresub"))
	{
		FTwitchSubscription Sub;
		Sub.Author.DisplayName = Settings.TestName; Sub.Author.Name = Settings.TestName.ToLower(); Sub.Author.UserId = TEXT("0");
		Sub.bWasGift = true; Sub.SubGiftSize = -1; Sub.SubscriptionType = ETwitchSubscriptionType::TST_First;
		Sub.NumMonthsSubscribed = W.IsValidIndex(1) ? FCString::Atoi(*W[1]) : 65;
		HandleTwitchSubTest(Sub);
		return true;
	}
	if (Cmd == TEXT("giftnote") || Cmd == TEXT("giftreal"))
	{
		FTwitchSubscription Sub;
		Sub.Author.DisplayName = Settings.TestName; Sub.Author.Name = Settings.TestName.ToLower(); Sub.Author.UserId = TEXT("0");
		Sub.bWasGift = true;
		Sub.SubscriptionType = ETwitchSubscriptionType::TST_First;
		if (Cmd == TEXT("giftnote")) { Sub.SubGiftSize = 1; Sub.NumMonthsSubscribed = 0; }
		else { Sub.SubGiftSize = -1; Sub.NumMonthsSubscribed = 1; Sub.GiftRecipientUsername = W.IsValidIndex(1) ? W[1] : TEXT("LuckyViewer"); }
		HandleTwitchSubTest(Sub);
		return true;
	}
	if (Cmd == TEXT("preview")) { PreviewFX(); return true; }
	if (Cmd == TEXT("hop")) { GhostHop(); return true; }
	if (Cmd == TEXT("dbg") && W.Num() >= 3) { LeoSetDebug(W[1].ToLower(), F(2, 0.f)); return true; }
	if (Cmd == TEXT("behave")) { LeoSetDebug(TEXT("behave"), F(1, -2.f)); return true; }
	if (Cmd == TEXT("fps")) { if (GEngine) GEngine->FixedFrameRate = FMath::Clamp(F(1, 30.f), 10.f, 120.f); return true; }
	if (Cmd == TEXT("idlespeed")) { Settings.IdleSpeed = FMath::Clamp(F(1, 0.6f), 0.3f, 1.f); return true; }
	if (Cmd == TEXT("every")) { TestEvery = FMath::Max(1, I(1, 3)); return true; }
	if (Cmd == TEXT("shot")) { TestCapture(Now, true, W.IsValidIndex(1) ? W[1] : TEXT("shot")); return true; }
	if (Cmd == TEXT("event")) { if (W.IsValidIndex(1)) CallNoArgEvent(*W[1]); return true; }
	if (Cmd == TEXT("set") && W.Num() >= 3)
	{
		FLeopardAlertSettings& S = Settings;
		const FString K = W[1].ToLower();
		const float V = F(2, 0.f);
		const bool B = V != 0.f;
		if (K == TEXT("transparent")) S.bTransparent = B;
		else if (K == TEXT("textfx")) S.bTextFX = B;
		else if (K == TEXT("neonglow")) S.NeonGlow = V;
		else if (K == TEXT("sparkles")) S.bSparkles = B;
		else if (K == TEXT("hat")) S.bSantaHat = B;
		else if (K == TEXT("xmas")) S.bXmasOutfit = B;
		else if (K == TEXT("neon")) S.bNeonFrame = B;
		else if (K == TEXT("signglow")) S.SignGlow = V;
		else if (K == TEXT("signglowsize")) S.SignGlowSize = V;
		else if (K == TEXT("signtube")) S.SignTube = V;
		else if (K == TEXT("handinset")) S.HandInset = V;
		else if (K == TEXT("confetti")) S.bConfetti = B;
		else if (K == TEXT("lightstrength")) S.LightStrength = V;
		else if (K == TEXT("smoothposes")) S.bSmoothPoses = B;
		else if (K == TEXT("idlevariety")) S.bIdleVariety = B;
		else if (K == TEXT("fitsign")) S.bFitSign = B;
		else if (K == TEXT("bloom")) S.Bloom = V;
		else if (K == TEXT("ghostfloat")) S.bGhostFloat = B;
		else if (K == TEXT("flipalpha")) S.bFlipAlpha = B;
		else if (K == TEXT("glowalpha")) S.bGlowAlpha = B;
		else if (K == TEXT("endwithsound")) S.bEndWithSound = B;
		ApplySettings();
		return true;
	}
	if (Cmd == TEXT("quit"))
	{
		if (GTestPending.load() > 0) return false;   // let the last frames finish saving
		FlushWrites(Now + 1.f);
		if (PendingWrites() > 0 && Now < TestMaxTime - 5.f) return false;   // and the log + latest alert
		TestWrite(FString::Printf(TEXT("{\"ev\":\"end\",\"t\":%.3f,\"frames\":%d}"), Now, TestFrames));
		if (TestFile) { TestFile->Close(); delete TestFile; TestFile = nullptr; }
		FPlatformMisc::RequestExit(false);
		return false;
	}
	TestWrite(FString::Printf(TEXT("{\"ev\":\"unknown_step\",\"line\":\"%s\"}"), *JsonEsc(Line)));
	return true;
}

void ULeopardToolsSubsystem::TestTick(float Now)
{
	if (!TestFile) return;
	if (TestFrameNo == 0)
	{
		// mute (alerts still run their sounds so any "sound finished" logic keeps working)
		// muted after the level meter (master submix output volume), so ending alerts with their sound still works
		if (USoundSubmix* Master = GetMasterSubmix()) Master->SetSubmixOutputVolume(GetWorld(), 0.f);
		TestDumpScene();
	}
	++TestFrameNo;
	if (TestFrameNo % TestEvery == 0) TestCapture(Now, false, FString());

	// run steps due now
	int32 Guard = 0;
	while (TestStep < TestSteps.Num() && Now >= TestNext && Guard++ < 50)
	{
		if (!TestRunStep(TestSteps[TestStep], Now)) break;
		++TestStep;
	}
	if (TestStep >= TestSteps.Num() && TestFile) TestRunStep(TEXT("quit"), Now);
}

// The back buffer right before it is presented = exactly what OBS captures (colour + alpha).
// Game thread queues a request; Slate's render-thread delegate reads it back and hands it to a worker to save.
struct FLeoCapReq { FString Path; int32 Scale = 2; };
static FCriticalSection GCapLock;
static TArray<FLeoCapReq> GCapQueue;
static FDelegateHandle GCapHandle;

static void SaveCapture(TArray<FColor>&& InPx, FIntPoint Size, int32 Scale, FString Path)
{
	Async(EAsyncExecution::ThreadPool, [Px = MoveTemp(InPx), Size, Scale, Path]() mutable
	{
		const int32 W = Size.X / Scale, H = Size.Y / Scale;
		TArray<FColor> Out;
		if (Scale == 1) Out = MoveTemp(Px);
		else
		{
			Out.SetNumUninitialized(W * H);
			for (int32 y = 0; y < H; ++y)
			{
				for (int32 x = 0; x < W; ++x)
				{
					uint32 R = 0, G = 0, B = 0, A = 0;
					for (int32 dy = 0; dy < Scale; ++dy)
					{
						const FColor* Row = &Px[(y * Scale + dy) * Size.X + x * Scale];
						for (int32 dx = 0; dx < Scale; ++dx) { R += Row[dx].R; G += Row[dx].G; B += Row[dx].B; A += Row[dx].A; }
					}
					const uint32 N = Scale * Scale;
					Out[y * W + x] = FColor(R / N, G / N, B / N, A / N);
				}
			}
		}
		FImageUtils::SaveImageByExtension(*Path, FImageView(Out.GetData(), W, H));
		--GTestPending;
	});
}

static void OnBackBuffer(SWindow&, const FTextureRHIRef& BackBuffer)
{
	TArray<FLeoCapReq> Reqs;
	{
		FScopeLock L(&GCapLock);
		if (GCapQueue.Num() == 0) return;
		Reqs = MoveTemp(GCapQueue);
		GCapQueue.Reset();
	}
	if (!BackBuffer.IsValid()) { GTestPending -= Reqs.Num(); return; }
	const FIntPoint Size(BackBuffer->GetSizeX(), BackBuffer->GetSizeY());
	FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
	TArray<FColor> Px;
	RHICmdList.ReadSurfaceData(BackBuffer, FIntRect(0, 0, Size.X, Size.Y), Px, FReadSurfaceDataFlags(RCM_UNorm));
	if (Px.Num() != Size.X * Size.Y) { GTestPending -= Reqs.Num(); return; }
	for (int32 i = 0; i < Reqs.Num(); ++i)
	{
		TArray<FColor> Copy = (i + 1 < Reqs.Num()) ? Px : MoveTemp(Px);
		SaveCapture(MoveTemp(Copy), Size, Reqs[i].Scale, Reqs[i].Path);
	}
}

void ULeopardToolsSubsystem::TestCapture(float Now, bool bFull, const FString& Label)
{
	if (!GCapHandle.IsValid() && FSlateApplication::IsInitialized() && FSlateApplication::Get().GetRenderer())
	{
		GCapHandle = FSlateApplication::Get().GetRenderer()->OnBackBufferReadyToPresent().AddStatic(&OnBackBuffer);
	}
	if (!GCapHandle.IsValid()) return;
	int32 Scale = 2;
	FParse::Value(FCommandLine::Get(), TEXT("LeoTestScale="), Scale);
	if (bFull) Scale = 1;
	Scale = FMath::Clamp(Scale, 1, 4);
	const FString File = bFull ? FString::Printf(TEXT("%s_%05d.png"), *Label, TestFrames) : FString::Printf(TEXT("f%05d.png"), TestFrames);
	TestReport(Now, File, Label);
	++TestFrames;
	++GTestPending;
	FScopeLock L(&GCapLock);
	GCapQueue.Add({ TestOut / File, Scale });
}

void ULeopardToolsSubsystem::TestReport(float Now, const FString& FrameFile, const FString& Label)
{
	UWorld* World = GetWorld();
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	auto Scr = [PC](const FVector& W) -> FString
	{
		FVector2D S(-1, -1);
		if (PC) PC->ProjectWorldLocationToScreen(W, S, false);
		return FString::Printf(TEXT("[%.0f,%.0f]"), S.X, S.Y);
	};
	FString J = FString::Printf(TEXT("{\"ev\":\"frame\",\"t\":%.3f,\"file\":\"%s\",\"mark\":\"%s\",\"alert\":%d,\"kind\":%d,\"tier\":%d,\"bits\":%d,\"count\":%d,\"name\":\"%s\",\"pending\":%d,\"particles\":%d,\"light\":%.3f,\"boardW\":%.2f,\"snd\":%.4f,\"envAge\":%.3f,\"chgAge\":%.3f,\"shown\":%d,\"ff\":%d"),
		Now, *FrameFile, *JsonEsc(Label.IsEmpty() ? TestLabel : Label), bAlertRunning ? 1 : 0, Current.Kind, Current.Tier, Current.Bits, Current.Count, *JsonEsc(Current.Name),
		Pending.Num(), Particles.Num(), LastLight, BoardInnerW, SoundLevel, (float)(FPlatformTime::Seconds() - LastEnvReal), (float)(FPlatformTime::Seconds() - LevelChangedReal), bAlertShown ? 1 : 0, bFastForward ? 1 : 0);

	// Dec 9: sign flight vs the case lid (glow only above the lid): emerge, board top/bottom z, lid top z, neon halo glow
	{
		float BTop = 0.f, BBot = 0.f, Lid = 0.f, HaloG = -1.f;
		UPrimitiveComponent* Bd = (NeonTube.IsValid() && NeonTube->IsVisible()) ? (UPrimitiveComponent*)NeonTube.Get() : (UPrimitiveComponent*)BoardInner.Get();
		if (Bd) { BTop = Bd->Bounds.GetBox().Max.Z; BBot = Bd->Bounds.GetBox().Min.Z; }
		if (CaseBody.IsValid()) Lid = CaseBody->Bounds.GetBox().Max.Z;
		if (NeonHaloMID) NeonHaloMID->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("Glow")), HaloG);
		// depth from the camera (bigger = further away): board centre vs the lid's text (on the lid's face)
		FVector Fw(0.f, -1.f, 0.f);
		if (CamComp.IsValid()) Fw = CamComp->GetForwardVector().GetSafeNormal2D();
		const float BDep = Bd ? FVector::DotProduct(Bd->Bounds.Origin, Fw) : 0.f;
		const float LDep = (Texts.Num() > 3 && Texts[3].Comp.IsValid()) ? FVector::DotProduct(Texts[3].Comp->GetComponentLocation(), Fw) : 0.f;
		J += FString::Printf(TEXT(",\"boardDepth\":%.2f,\"lidDepth\":%.2f"), BDep, LDep);
		J += FString::Printf(TEXT(",\"flight\":%d,\"glowK\":%.3f,\"boardTop\":%.2f,\"boardBot\":%.2f,\"lidTop\":%.2f,\"haloGlow\":%.3f,\"neonVis\":%d,\"menu\":%d,\"held\":%d"),
			SignFlight, SignGlowK, BTop, BBot, Lid, HaloG, (NeonHalo.IsValid() && NeonHalo->IsVisible()) ? 1 : 0, IsMenuOpen() ? 1 : 0, bSpeechHeld ? 1 : 0);
	}
	// texts
	J += TEXT(",\"texts\":[");
	FString AllTexts;
	if (AActor* A = SignActor.Get())
	{
		TInlineComponentArray<UTextRenderComponent*> Ts(A);
		Ts.Sort([](const UTextRenderComponent& X, const UTextRenderComponent& Y) { return X.GetName() < Y.GetName(); });
		bool bFirst = true;
		for (UTextRenderComponent* T : Ts)
		{
			const FString Txt = TestTextOf(T).ToString();
			const bool bVis = T->ShouldRender();
			const FColor C = T->TextRenderColor;
			const FVector L = T->GetComponentLocation();
			J += FString::Printf(TEXT("%s{\"n\":\"%s\",\"txt\":\"%s\",\"vis\":%d,\"col\":\"%02X%02X%02X\",\"ws\":%.3f,\"sc\":%.3f,\"scr\":%s,\"w\":%.2f}"), bFirst ? TEXT("") : TEXT(","),
				*JsonEsc(T->GetName()), *JsonEsc(Txt), bVis ? 1 : 0, C.R, C.G, C.B, T->WorldSize, T->GetRelativeScale3D().X, *Scr(L), T->GetTextLocalSize().Y);
			bFirst = false;
			if (bVis) AllTexts += T->GetName() + TEXT("=") + Txt + TEXT(" | ");
		}
	}
	J += TEXT("]");

	// neon frame colour (his rule Nov 30 (4): same as the sign text) - analyze.py compares it with text 0's colour
	{
		FLinearColor NC(-1.f, -1.f, -1.f);
		const bool bNeonVis = NeonTube.IsValid() && NeonTube->IsVisible();
		if (NeonTubeMID) NeonTubeMID->GetVectorParameterValue(FHashedMaterialParameterInfo(TEXT("Color")), NC);
		const FColor N8 = NC.R < 0.f ? FColor::Black : NC.ToFColor(false);
		J += FString::Printf(TEXT(",\"neonVis\":%d,\"neonCol\":\"%02X%02X%02X\",\"neonGap\":%.3f,\"neonCorner\":%.3f,\"hatBack\":%.3f,\"hatDist\":%.2f,\"xmasOn\":%d,\"xmasSlots\":%d,\"xmasCuffs\":%d,\"bombFlag\":%d,\"wpend\":%d,\"wretry\":%d,\"speech\":%d,\"speechText\":\"%s\",\"speechHeld\":%d,\"heldGifts\":%d,\"artRunning\":%d,\"queueN\":%d,\"afk\":%d,\"lidAfk\":%d,\"voiceHold\":%d,\"months\":%d,\"adPending\":%d,\"adSign\":%d,\"caseScale\":%.3f,\"confShots\":%d"), bNeonVis ? 1 : 0, N8.R, N8.G, N8.B, NeonPanelGap, NeonPanelCorner, HatBackW, HatSignDist, Settings.bXmasOutfit ? 1 : 0, XmasOnSlots, XmasCuffsVis, (RecentBombProp && World && World->GetLevelScriptActor() && RecentBombProp->GetPropertyValue_InContainer(World->GetLevelScriptActor())) ? 1 : 0, PendingWrites(), GLeoWriteRetried,
			SpeechStateNow(), *JsonEsc(SpeechNowText()), bSpeechHeld ? 1 : 0, HeldGifts.Num(),
			(RunningProp && World && World->GetLevelScriptActor() && RunningProp->GetPropertyValue_InContainer(World->GetLevelScriptActor())) ? 1 : 0,
			[&]() { ALevelScriptActor* L = World ? World->GetLevelScriptActor() : nullptr; if (!L || !QueueProp) return 0; FScriptArrayHelper H(QueueProp, QueueProp->ContainerPtrToValuePtr<void>(L)); return H.Num(); }(), bAfk ? 1 : 0, bLidAfk ? 1 : 0, VoiceHolds(Now) ? 1 : 0, Current.Months, AdPendingMin, bAdSign ? 1 : 0, CaseScale, ConfettiShots);
	}

	// meshes + key bones
	J += TEXT(",\"meshes\":[");
	FString VisComps;
	if (AActor* A = SignActor.Get())
	{
		TInlineComponentArray<UPrimitiveComponent*> Ps(A);
		bool bFirst = true;
		for (UPrimitiveComponent* P : Ps)
		{
			if (P->ShouldRender() && !P->IsA<UTextRenderComponent>()) VisComps += P->GetName() + TEXT(" ");
			USkeletalMeshComponent* S = Cast<USkeletalMeshComponent>(P);
			const bool bProp = P->GetName().Contains(TEXT("Instrument")) || P->GetName().Contains(TEXT("Sax"));
			if (!S && !bProp) continue;
			if (!P->ShouldRender() && !bProp) continue;
			J += FString::Printf(TEXT("%s{\"n\":\"%s\",\"vis\":%d,\"scr\":%s"), bFirst ? TEXT("") : TEXT(","), *JsonEsc(P->GetName()), P->ShouldRender() ? 1 : 0, *Scr(P->GetComponentLocation()));
			bFirst = false;
			if (S && S->ShouldRender() && S->GetComponentSpaceTransforms().Num() > 0)
			{
				J += TEXT(",\"bones\":{");
				bool bB = true;
				for (const TCHAR* BN : { TEXT("Head_M"), TEXT("Eye_L_white_jnt"), TEXT("Eye_L_black_jnt"), TEXT("Eye_R_white_jnt"), TEXT("Eye_R_black_jnt"), TEXT("Wrist_R") })
				{
					const int32 Bi = S->GetBoneIndex(FName(BN));
					if (Bi == INDEX_NONE || !S->GetComponentSpaceTransforms().IsValidIndex(Bi)) continue;
					const FTransform BT = S->GetComponentSpaceTransforms()[Bi] * S->GetComponentTransform();
					const FVector Sc = S->GetComponentSpaceTransforms()[Bi].GetScale3D();
					J += FString::Printf(TEXT("%s\"%s\":{\"scr\":%s,\"s\":[%.2f,%.2f,%.2f]}"), bB ? TEXT("") : TEXT(","), BN, *Scr(BT.GetLocation()), Sc.X, Sc.Y, Sc.Z);
					bB = false;
				}
				J += TEXT("}");
			}
			J += TEXT("}");
		}
	}
	J += TEXT("]}");
	TestWrite(J);

	// change events (easy to read in order)
	const FString Snap = VisComps + TEXT(" || ") + AllTexts;
	if (Snap != TestLastTexts)
	{
		TestLastTexts = Snap;
		TestWrite(FString::Printf(TEXT("{\"ev\":\"change\",\"t\":%.3f,\"file\":\"%s\",\"visible\":\"%s\",\"texts\":\"%s\"}"), Now, *FrameFile, *JsonEsc(VisComps), *JsonEsc(AllTexts)));
	}
}
