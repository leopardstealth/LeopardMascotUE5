// Speech sign (his ask Dec 3): hold Space while this app is in front and talk into "Microphone (Voicemod)"; he then
// holds up a white sign with the words for 5 s (longer speech = more signs, 2 lines each) and goes back to idle.
// Speech to text runs in a helper program the app starts itself: C:\assets\LeopardStandalone\LeopardSpeech\leospeech.py
// (Whisper large-v3-turbo on the graphics card, ~0.1 s; nothing goes online). OBS keeps hearing the mic as usual.
// Real alerts are never interrupted: the sign waits for them, and alerts that arrive while the sign is up wait for it.
// Our sign uses Artdeck's own "Show Sign Guy" / "Hide Sign Guy" and holds his queue with its running flag meanwhile.
#include "LeopardToolsSubsystem.h"

#include "Engine/GameViewportClient.h"
#include "Engine/LevelScriptActor.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformApplicationMisc.h"
#include "IPAddress.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "UObject/UnrealType.h"
#include "Components/AudioComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/FileHelper.h"
#include "Sound/SoundWaveProcedural.h"

static const int32 GSpeechLineMax = 20;   // characters per sign line (2 lines per sign); longer words get a line of their own

bool ULeopardToolsSubsystem::CallSignEvent(const TCHAR* Name)
{
	AActor* A = SignActor.Get();
	UFunction* Fn = A ? A->FindFunction(FName(Name)) : nullptr;
	if (!Fn) return false;
	uint8* Buffer = (uint8*)FMemory_Alloca(FMath::Max<int32>(Fn->ParmsSize, 1));
	FMemory::Memzero(Buffer, FMath::Max<int32>(Fn->ParmsSize, 1));
	Fn->InitializeStruct(Buffer);
	A->ProcessEvent(Fn, Buffer);
	Fn->DestroyStruct(Buffer);
	return true;
}

bool ULeopardToolsSubsystem::ArtdeckBusy() const
{
	if (bAlertRunning || HeldGifts.Num() > 0) return true;
	ALevelScriptActor* LSA = GetWorld() ? GetWorld()->GetLevelScriptActor() : nullptr;
	if (!LSA) return true;
	if (RunningProp && RunningProp->GetPropertyValue_InContainer(LSA)) return true;
	if (QueueProp)
	{
		FScriptArrayHelper H(QueueProp, QueueProp->ContainerPtrToValuePtr<void>(LSA));
		if (H.Num() > 0) return true;
	}
	return false;
}

void ULeopardToolsSubsystem::SetArtdeckRunning(bool bOn)
{
	ALevelScriptActor* LSA = GetWorld() ? GetWorld()->GetLevelScriptActor() : nullptr;
	if (LSA && RunningProp) RunningProp->SetPropertyValue_InContainer(LSA, bOn);
}

// ---------------------------------------------------------------- helper program + UDP link
void ULeopardToolsSubsystem::SpeechSend(const FString& Msg)
{
	if (!SpeechSock || !SpeechAddr.IsValid()) return;
	FTCHARToUTF8 U(*Msg);
	int32 Sent = 0;
	SpeechSock->SendTo((const uint8*)U.Get(), U.Length(), Sent, *SpeechAddr);
}

void ULeopardToolsSubsystem::SpeechStartHelper(float Now)
{
	ISocketSubsystem* SS = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	if (!SpeechSock && SS)
	{
		SpeechPort = bTest ? 47821 : 47811;   // test runs never talk to his helper
		SpeechSock = SS->CreateSocket(NAME_DGram, TEXT("LeopardSpeech"), false);
		if (SpeechSock)
		{
			TSharedRef<FInternetAddr> Local = SS->CreateInternetAddr();
			bool bOk = false;
			Local->SetIp(TEXT("127.0.0.1"), bOk);
			Local->SetPort(0);
			SpeechSock->Bind(*Local);
			SpeechSock->SetNonBlocking(true);
			SpeechAddr = SS->CreateInternetAddr();
			SpeechAddr->SetIp(TEXT("127.0.0.1"), bOk);
			SpeechAddr->SetPort(SpeechPort);
		}
	}
	if (SpeechProc.IsValid())
	{
		if (FPlatformProcess::IsProcRunning(SpeechProc)) return;
		FPlatformProcess::CloseProc(SpeechProc);
		SpeechProc = FProcHandle();
		SpeechHelperState = TEXT("helper stopped, restarting in 10 s");
		LogLine(TEXT("Speech helper stopped: restarting in 10 s"));
		SpeechNextLaunch = Now + 10.f;
	}
	if (Now < SpeechNextLaunch) return;
	SpeechNextLaunch = Now + 30.f;
	FString Dir = TEXT("C:/assets/LeopardStandalone/LeopardSpeech");
	GConfig->GetString(TEXT("LeopardAlert"), TEXT("SpeechDir"), Dir, GGameUserSettingsIni);
	const FString Py = Dir / TEXT("cpython-3.13.16-windows-x86_64-none/python.exe");
	const FString Script = Dir / TEXT("leospeech.py");
	if (!FPaths::FileExists(Py) || !FPaths::FileExists(Script))
	{
		if (SpeechHelperState != TEXT("not installed")) LogLine(FString::Printf(TEXT("Speech helper not found in %s"), *Dir));
		SpeechHelperState = TEXT("not installed");
		return;
	}
	const FString Log = bTest ? TestOut / TEXT("leospeech.log") : FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("LeopardSpeech.log"));
	const FString Args = FString::Printf(TEXT("-I \"%s\" --port %d --parent %u --log \"%s\""), *Script, SpeechPort, FPlatformProcess::GetCurrentProcessId(), *Log);
	uint32 Pid = 0;
	// hidden, Below Normal; it quits by itself when this app closes
	SpeechProc = FPlatformProcess::CreateProc(*Py, *Args, true, true, true, &Pid, -1, *Dir, nullptr);
	SpeechHelperState = SpeechProc.IsValid() ? TEXT("loading") : TEXT("couldn't start the helper");
	LogLine(FString::Printf(TEXT("Speech helper %s (pid %u, port %d)"), SpeechProc.IsValid() ? TEXT("started") : TEXT("FAILED to start"), Pid, SpeechPort));
}

void ULeopardToolsSubsystem::SpeechStopHelper()
{
	SpeechSend(TEXT("quit"));
	if (SpeechProc.IsValid())
	{
		if (FPlatformProcess::IsProcRunning(SpeechProc)) FPlatformProcess::TerminateProc(SpeechProc, true);
		FPlatformProcess::CloseProc(SpeechProc);
		SpeechProc = FProcHandle();
		LogLine(TEXT("Speech helper stopped"));
	}
	if (SpeechSock)
	{
		SpeechSock->Close();
		if (ISocketSubsystem* SS = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)) SS->DestroySocket(SpeechSock);
		SpeechSock = nullptr;
	}
	SpeechHelperState = TEXT("off");
}

void ULeopardToolsSubsystem::SpeechReceive(float Now)
{
	if (!SpeechSock) return;
	ISocketSubsystem* SS = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	uint32 Pend = 0;
	int32 Guard = 0;
	while (SS && SpeechSock->HasPendingData(Pend) && Guard++ < 32)
	{
		uint8 Buf[8192];
		int32 Read = 0;
		TSharedRef<FInternetAddr> From = SS->CreateInternetAddr();
		if (!SpeechSock->RecvFrom(Buf, sizeof(Buf), Read, *From) || Read <= 0) continue;   // Windows reports "helper not there yet" as a failed read
		FUTF8ToTCHAR Conv((const ANSICHAR*)Buf, Read);
		const FString Msg(Conv.Length(), Conv.Get());
		SpeechSeenAt = Now;
		FString Cmd, Rest;
		if (!Msg.Split(TEXT(" "), &Cmd, &Rest)) { Cmd = Msg; Rest.Reset(); }
		if (Cmd == TEXT("ready")) SpeechHelperState = TEXT("ready, mic: ") + Rest;
		else if (Cmd == TEXT("nomic")) SpeechHelperState = TEXT("can't hear the mic: ") + Rest;
		else if (Cmd == TEXT("loading")) SpeechHelperState = TEXT("loading the speech model");
		else if (Cmd == TEXT("heard")) LogLine(TEXT("Speech heard (seconds of audio): ") + Rest);
		else if (Cmd == TEXT("voice") || Cmd == TEXT("cam") || Cmd == TEXT("vstat")) AfkReceive(Cmd, Rest, Now);   // AFK mode (LeopardAfk.cpp)
		else if (Cmd == TEXT("text"))
		{
			FString N, Words;
			if (!Rest.Split(TEXT(" "), &N, &Words)) { N = Rest; Words.Reset(); }
			Words.TrimStartAndEndInline();
			if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"speech_text\",\"t\":%.3f,\"n\":%s,\"words\":\"%s\"}"), Now, *FString::FromInt(FCString::Atoi(*N)), *Words.ReplaceCharWithEscapedChar()));
			if (Words.IsEmpty()) { LogLine(TEXT("Speech: nothing heard")); SpeechLastHeard = TEXT("(nothing heard)"); continue; }
			SpeechSay(Words);
		}
	}
}

// ---------------------------------------------------------------- key + words
void ULeopardToolsSubsystem::SpeechKey(bool bDown)
{
	UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	if (bDown)
	{
		if (bSpeechHeld || !Settings.bSpeechSign) return;
		bSpeechHeld = true;
		SpeechHeldAt = Now;
		++SpeechN;
		if (!SpeechTestWav.IsEmpty()) SpeechSend(TEXT("wav ") + SpeechTestWav);
		SpeechSend(FString::Printf(TEXT("start %d"), SpeechN));
		LogLine(FString::Printf(TEXT("Speech %d: listening (Space down; helper %s)"), SpeechN, *SpeechHelperState));
		if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"speech_key\",\"t\":%.3f,\"down\":1,\"n\":%d}"), Now, SpeechN));
	}
	else
	{
		if (!bSpeechHeld) return;
		bSpeechHeld = false;
		SpeechSend(FString::Printf(TEXT("stop %d"), SpeechN));
		LogLine(FString::Printf(TEXT("Speech %d: Space up after %.1f s"), SpeechN, Now - SpeechHeldAt));
		if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"speech_key\",\"t\":%.3f,\"down\":0,\"n\":%d}"), Now, SpeechN));
	}
}

void ULeopardToolsSubsystem::SpeechSay(const FString& InWords)
{
	FString Words = InWords.TrimStartAndEnd();
	if (Words.IsEmpty()) return;
	SpeechLastHeard = Words;
	// signs of up to two lines of ~GSpeechLineMax characters (whole words). The words are spread evenly over the signs
	// (test c110: the last of 4 signs said only "IT."), and each sign's two lines are balanced.
	TArray<FString> W;
	Words.ParseIntoArrayWS(W);
	auto Join = [&](int32 From, int32 To) { FString S; for (int32 i = From; i < To; ++i) { if (i > From) S += TEXT(" "); S += W[i]; } return S; };
	auto TwoLines = [&](int32 From, int32 To) -> FString
	{
		const FString All = Join(From, To);
		if (All.Len() <= 14 || To - From < 2) return All;   // short: one line
		int32 Best = From + 1, BestMax = INT_MAX;
		for (int32 s = From + 1; s < To; ++s) { const int32 M = FMath::Max(Join(From, s).Len(), Join(s, To).Len()); if (M < BestMax) { BestMax = M; Best = s; } }
		return Join(From, Best) + TEXT("\n") + Join(Best, To);
	};
	auto Fits = [&](int32 From, int32 To)   // two lines of GSpeechLineMax hold these words
	{
		int32 Lines = 1, Len = 0;
		for (int32 i = From; i < To; ++i)
		{
			const int32 Add = (Len ? 1 : 0) + W[i].Len();
			if (Len && Len + Add > GSpeechLineMax) { ++Lines; Len = W[i].Len(); } else Len += Add;
		}
		return Lines <= 2;
	};
	TArray<int32> Cuts;   // group starts
	const int32 Total = Join(0, W.Num()).Len();
	for (int32 N = FMath::Max(1, FMath::DivideAndRoundUp(Total, 2 * GSpeechLineMax)); N <= W.Num(); ++N)
	{
		Cuts.Reset();
		Cuts.Add(0);
		const float Target = (float)Total / N;
		int32 Len = 0;
		for (int32 i = 0; i < W.Num(); ++i)
		{
			const int32 Add = (Len ? 1 : 0) + W[i].Len();
			// start the next sign once this one reached its share (taking the word if that lands nearer the share)
			if (Len > 0 && Cuts.Num() < N && Len + Add > Target && (Len + Add - Target) > (Target - Len)) { Cuts.Add(i); Len = W[i].Len(); }
			else Len += Add;
		}
		bool bOk = true;
		for (int32 c = 0; c < Cuts.Num() && bOk; ++c) bOk = Fits(Cuts[c], c + 1 < Cuts.Num() ? Cuts[c + 1] : W.Num());
		if (bOk) break;
	}
	int32 Added = 0;
	for (int32 c = 0; c < Cuts.Num(); ++c)
	{
		SpeechChunks.Add(TwoLines(Cuts[c], c + 1 < Cuts.Num() ? Cuts[c + 1] : W.Num()));
		++Added;
	}
	LogLine(FString::Printf(TEXT("Speech words (%d sign%s): %s"), Added, Added == 1 ? TEXT("") : TEXT("s"), *Words));
	LastAction = TEXT("Speech sign: ") + Words;
}

bool ULeopardToolsSubsystem::SpeechCancel()
{
	const bool bAny = IsSpeechBusy();
	UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	if (bSpeechHeld) { bSpeechHeld = false; SpeechSend(TEXT("cancel")); }
	SpeechChunks.Reset();
	AdPendingMin = 0;
	if (SpeechState == 1 || SpeechState == 2)
	{
		CallSignEvent(TEXT("Hide Sign Guy"));
		SpeechState = 3;
		SpeechT0 = Now;
	}
	if (bAny)
	{
		LogLine(TEXT("Speech sign cancelled"));
		LastAction = TEXT("Speech sign put down");
		if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"speech_cancel\",\"t\":%.3f}"), Now));
	}
	return bAny;
}

FString ULeopardToolsSubsystem::SpeechStatus() const
{
	if (!Settings.bSpeechSign) return TEXT("Speech sign is off.");
	FString S = TEXT("Speech helper: ") + SpeechHelperState;
	if (bSpeechHeld) S += TEXT("   LISTENING...");
	if (SpeechState != 0) S += TEXT("   Sign up: ") + SpeechNow.Replace(TEXT("\n"), TEXT(" / "));
	if (SpeechChunks.Num() > 0) S += FString::Printf(TEXT("   (%d more waiting)"), SpeechChunks.Num());
	if (!SpeechLastHeard.IsEmpty()) S += TEXT("\nLast heard: ") + SpeechLastHeard;
	return S;
}

// ---------------------------------------------------------------- ads warning (his ask Dec 11)
// Streamer.bot's "AdsWarning" action (Twitch Upcoming Ad, 2 and 1 min before) writes Saved\LeopardAds.txt; any change to
// that file = one warning. The file's last number is the minutes; without one: 1 if a warning came in the last 2.5 min,
// else 2. He holds up a yellow "ADS IN N MIN" sign with "SUB TO SKIP ADS" on the lid and a chime, through the speech-sign
// slot. His rule Dec 11 (2): it never waits - if an alert or speech sign is up or queued when it comes, it is skipped
// (a late warning has the wrong timing). 1.5 s grace only for the frame it takes to start.
static const float GAdSeconds = 6.f;   // the old OBS image showed 5 s

FString ULeopardToolsSubsystem::AdsFile() const
{
	return (bTest ? TestOut : FPaths::ProjectSavedDir()) / TEXT("LeopardAds.txt");   // test runs never touch his
}

void ULeopardToolsSubsystem::AdsWarn(int32 Minutes, const TCHAR* From)
{
	UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	if (Minutes < 1 || Minutes > 10) Minutes = Now - AdLastAskAt < 150.f ? 1 : 2;
	AdPendingMin = Minutes;
	AdAskedAt = Now;
	AdLastAskAt = Now;
	LogLine(FString::Printf(TEXT("Ads warning asked (%s): %d min"), From, Minutes));
	LastAction = FString::Printf(TEXT("Ads warning: %d min"), Minutes);
	if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"ads\",\"t\":%.3f,\"what\":\"asked\",\"min\":%d}"), Now, Minutes));
}

void ULeopardToolsSubsystem::AdsPoll(float Now)
{
	if (Now < AdNextPoll) return;
	AdNextPoll = Now + 0.5f;
	const FString File = AdsFile();
	const FDateTime Stamp = IFileManager::Get().GetTimeStamp(*File);
	if (!bAdFileSeen) { bAdFileSeen = true; AdFileStamp = Stamp; return; }   // what was there before the app started is old news
	if (Stamp == AdFileStamp || Stamp == FDateTime::MinValue()) { if (Stamp == FDateTime::MinValue()) AdFileStamp = Stamp; return; }
	AdFileStamp = Stamp;
	FString Text;
	FFileHelper::LoadFileToString(Text, *File);
	int32 Min = 0;
	for (int32 i = Text.Len() - 1; i >= 0; --i)   // the last number in the file (Streamer.bot may append)
	{
		if (!FChar::IsDigit(Text[i])) continue;
		int32 j = i;
		while (j > 0 && FChar::IsDigit(Text[j - 1])) --j;
		Min = FCString::Atoi(*Text.Mid(j, i - j + 1));
		break;
	}
	AdsWarn(Min, TEXT("Streamer.bot file"));
}

void ULeopardToolsSubsystem::AdsChime()
{
	// two soft bell notes (E6 then B5), made here so there is no sound file to lose
	const int32 Rate = 44100;
	const float Notes[2] = { 1318.5f, 987.8f };
	const float NoteLen = 0.55f, Gap = 0.28f;
	const int32 N = (int32)(Rate * (Gap + NoteLen + 0.05f));
	TArray<int16> Pcm; Pcm.SetNumZeroed(N);
	for (int32 k = 0; k < 2; ++k)
	{
		const int32 At = (int32)(Rate * Gap * k);
		for (int32 i = 0; i < (int32)(Rate * NoteLen) && At + i < N; ++i)
		{
			const float t = (float)i / Rate;
			const float Env = FMath::Min(1.f, t / 0.005f) * FMath::Exp(-t * 6.f);
			const float V = Env * (FMath::Sin(2.f * PI * Notes[k] * t) + 0.3f * FMath::Sin(4.f * PI * Notes[k] * t)) * 0.33f;
			Pcm[At + i] = (int16)FMath::Clamp((int32)Pcm[At + i] + (int32)(V * 32767.f), -32767, 32767);
		}
	}
	USoundWaveProcedural* W = NewObject<USoundWaveProcedural>(this);
	W->SetSampleRate(Rate);
	W->NumChannels = 1;
	W->Duration = (float)N / Rate;
	W->bLooping = false;
	W->QueueAudio((const uint8*)Pcm.GetData(), Pcm.Num() * sizeof(int16));
	if (AdChimeComp) AdChimeComp->Stop();
	AdChimeComp = UGameplayStatics::SpawnSound2D(GetWorld(), W, 0.8f);
}

bool ULeopardToolsSubsystem::AdsTick(float Now)
{
	if (AdPendingMin <= 0) return false;
	const bool bBusy = ArtdeckBusy() || !SignActor.IsValid() || !RunningProp;
	if (Now - AdAskedAt > 1.5f)
	{
		LogLine(TEXT("Ads warning skipped: an alert or sign was up, a late warning would have the wrong time"));
		if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"ads\",\"t\":%.3f,\"what\":\"skipped\",\"min\":0}"), Now));
		AdPendingMin = 0;
		return false;
	}
	if (bBusy) return true;   // only the 1.5 s grace
	AdShowMin = AdPendingMin;
	AdPendingMin = 0;
	bAdSign = true;
	bSpeechAlert = true;
	SpeechNow = FString::Printf(TEXT("ADS IN %d MIN"), AdShowMin);
	SetArtdeckRunning(true);   // Artdeck's queue waits while the sign is up
	OnAlertStart(Now);
	if (!CallSignEvent(TEXT("Show Sign Guy")))
	{
		LogLine(TEXT("Ads sign: Artdeck's \"Show Sign Guy\" not found"));
		bAdSign = false; bSpeechAlert = false; SpeechNow.Reset();
		SetArtdeckRunning(false);
		OnAlertEnd(Now);
		return false;
	}
	SpeechState = 1;
	SpeechT0 = Now;
	LogLine(FString::Printf(TEXT("Ads sign asked up: %d min"), AdShowMin));
	if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"ads\",\"t\":%.3f,\"what\":\"up\",\"min\":%d}"), Now, AdShowMin));
	return true;
}

// ---------------------------------------------------------------- every frame
void ULeopardToolsSubsystem::SpeechTick(float Now)
{
	// his ask Dec 3: keep the mouse free (re-applied if anything locks it again)
	if (Now >= NextMouseCheck)
	{
		NextMouseCheck = Now + 1.f;
		UGameViewportClient* VP = GetWorld()->GetGameViewport();
		if (!IsMenuOpen() && VP && (VP->GetMouseCaptureMode() != EMouseCaptureMode::NoCapture || VP->GetMouseLockMode() != EMouseLockMode::DoNotLock)) FreeMouse();
	}

	// the helper also does the AFK voice + camera (his ask Dec 6): it runs while any of those is on
	if (NeedHelper()) SpeechStartHelper(Now);
	else if (SpeechProc.IsValid()) SpeechStopHelper();
	SpeechReceive(Now);
	AdsPoll(Now);
	if (SpeechState != 0 && AdPendingMin > 0) AdsTick(Now);   // a speech sign is up: the warning is skipped, never kept for later
	if (SpeechSock && Now >= SpeechNextPing) { SpeechNextPing = Now + 2.f; SpeechSend(TEXT("ping")); }
	AfkTick(Now);

	// Space can't come up while another window is in front: stop listening when he switches away
	if (bSpeechHeld && !bTest && !FPlatformApplicationMisc::IsThisApplicationForeground())
	{
		LogLine(TEXT("Speech: app left the front while Space was held"));
		SpeechKey(false);
	}
	if (bSpeechHeld && Now - SpeechHeldAt > 30.f) SpeechKey(false);

	auto Event = [&](const TCHAR* What)
	{
		LogLine(FString::Printf(TEXT("Speech sign %s: %s"), What, *SpeechNow.Replace(TEXT("\n"), TEXT(" / "))));
		if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"speech_sign\",\"t\":%.3f,\"what\":\"%s\",\"text\":\"%s\"}"), Now, What, *SpeechNow.ReplaceCharWithEscapedChar()));
	};
	switch (SpeechState)
	{
	case 0:
		if (AdsTick(Now)) break;   // the ads warning goes ahead of speech signs
		if (SpeechChunks.Num() == 0) { SpeechWaitSince = -1.f; break; }
		if (SpeechWaitSince < 0.f) SpeechWaitSince = Now;
		if (ArtdeckBusy() || !SignActor.IsValid() || !RunningProp)
		{
			// a real alert is on (or queued): the sign waits for it; give up after 2 minutes
			if (Now - SpeechWaitSince > 120.f) { LogLine(TEXT("Speech sign dropped: alerts kept it waiting 2 minutes")); SpeechChunks.Reset(); }
			break;
		}
		SpeechNow = SpeechChunks[0];
		SpeechChunks.RemoveAt(0);
		bSpeechAlert = true;
		SetArtdeckRunning(true);   // Artdeck's queue waits while the sign is up
		OnAlertStart(Now);
		if (!CallSignEvent(TEXT("Show Sign Guy")))
		{
			LogLine(TEXT("Speech sign: Artdeck's \"Show Sign Guy\" not found"));
			bSpeechAlert = false;
			SetArtdeckRunning(false);
			OnAlertEnd(Now);
			SpeechChunks.Reset();
			break;
		}
		SpeechState = 1;
		SpeechT0 = Now;
		++SpeechShown;
		Event(TEXT("up"));
		break;
	case 1:
		if (bAlertShown && (Current.Kind == 6 || Current.Kind == 7)) { SpeechState = 2; SpeechT0 = Now; }
		else if (Now - SpeechT0 > 3.f) { LogLine(TEXT("Speech sign never appeared")); CallSignEvent(TEXT("Hide Sign Guy")); SpeechState = 3; SpeechT0 = Now; }
		break;
	case 2:
		if (Now - SpeechT0 >= (bAdSign ? GAdSeconds : Settings.SpeechSeconds))
		{
			if (SpeechChunks.Num() > 0 && !bAdSign)
			{
				SpeechNow = SpeechChunks[0];
				SpeechChunks.RemoveAt(0);
				SpeechT0 = Now;
				AlertStart = Now;   // the new words pop in like a new alert
				++SpeechShown;
				Event(TEXT("next"));
			}
			else
			{
				CallSignEvent(TEXT("Hide Sign Guy"));
				SpeechState = 3;
				SpeechT0 = Now;
				Event(TEXT("down"));
			}
		}
		break;
	case 3:
		// Artdeck's "Hide Sign Guy" sits him down over 1.5 s: alerts that waited start after that
		if (Now - SpeechT0 >= 1.6f)
		{
			SpeechState = 0;
			bSpeechAlert = false;
			bAdSign = false;
			SpeechNow.Reset();
			SetArtdeckRunning(false);
			OnAlertEnd(Now);   // so an alert that waited starts as a fresh alert (c110: it was picked up as "next queued")
			LogLine(TEXT("Speech sign done"));
			if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"speech_sign\",\"t\":%.3f,\"what\":\"done\",\"text\":\"\"}"), Now));
		}
		break;
	}
}
