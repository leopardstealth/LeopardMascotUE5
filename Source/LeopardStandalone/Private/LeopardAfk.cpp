// AFK mode (his ask Dec 6):
// - F9 (this app in front) or the F12 menu turns it on/off. It also turns on by itself once the webcam hasn't seen his
//   face for AfkSeconds (his pick: 30 s), and off again when it sees him for a few seconds. No AI tokens: the spare PC
//   takes a small still of his facecam source from OBS every second and runs the same face finder Spots uses (YuNet).
// - While AFK, every alert also speaks in his cloned voice (SpotTTS on the spare PC). Resubs read the viewer's message
//   after the thanks, through the Spots word filter, cut at 80 characters on a whole word (his pick: cut, not skip).
//   The line is made in two parts (thanks, then the message) so the first part plays sooner. The alert stays up until
//   the voice is done.
// - The case lid says "AFK" between alerts (pulsing slowly so it reads as a status, not a stuck alert).
// The helper program (LeopardSpeech\leospeech.py) talks to the spare PC; we talk to the helper over the same UDP link
// as the speech sign.
#include "LeopardToolsSubsystem.h"

#include "Components/AudioComponent.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/FileHelper.h"
#include "Sound/SoundWaveProcedural.h"

FString ULeopardToolsSubsystem::VoiceKeyOf(const FLeoAlert& A)
{
	return FString::Printf(TEXT("%d|%d|%s|%d|%d|%d|%s"), A.Kind, A.Tier, *A.Name.ToLower(), A.Months, A.Count, A.Bits, *A.Recip.ToLower());
}

void ULeopardToolsSubsystem::AfkSet(bool bOn, const TCHAR* Why)
{
	UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	const bool bByHand = FCString::Strcmp(Why, TEXT("F9")) == 0 || FCString::Strcmp(Why, TEXT("menu")) == 0;
	if (bOn)
	{
		// turned on while the camera already can't see him: seeing him again ends it. Turned on while he's in view
		// (on his way out): it only ends by camera once it has seen him gone.
		bAfkSawGone = AfkCamAge >= 10.f;
	}
	else if (bByHand && AfkCamAge >= 2.5f)
	{
		bAfkArmed = false;   // he switched it off while the camera can't see him: don't switch it straight back on
	}
	if (bAfk == bOn) return;
	bAfk = bOn;
	AfkChangedAt = Now;
	AfkWhy = Why;
	LogLine(FString::Printf(TEXT("AFK mode %s (%s)"), bOn ? TEXT("ON") : TEXT("OFF"), Why));
	LastAction = FString::Printf(TEXT("AFK mode %s (%s)"), bOn ? TEXT("on") : TEXT("off"), Why);
	if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"afk\",\"t\":%.3f,\"on\":%d,\"why\":\"%s\"}"), Now, bOn ? 1 : 0, *FString(Why).ReplaceCharWithEscapedChar()));
}

void ULeopardToolsSubsystem::AfkCamReading(float FaceAge, const FString& Why)
{
	UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	const bool bWasOk = AfkCamAge >= 0.f;
	AfkCamAge = FaceAge;
	AfkCamWhy = Why;
	AfkCamAt = Now;
	if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"cam\",\"t\":%.3f,\"age\":%.1f}"), Now, FaceAge));
	if (FaceAge < 0.f)
	{
		AfkSeenRun = 0;
		if (bWasOk) LogLine(TEXT("AFK camera: can't read the facecam (") + Why + TEXT("): no automatic AFK changes"));
		return;   // no camera = no automatic changes either way
	}
	if (!bWasOk) LogLine(TEXT("AFK camera: reading the facecam"));
	const bool bSeen = FaceAge < 2.5f;
	AfkSeenRun = bSeen ? AfkSeenRun + 1 : 0;
	if (AfkSeenRun >= 2) bAfkArmed = true;
	if (!Settings.bAfkAuto) return;
	if (bAfk)
	{
		if (FaceAge >= 10.f) bAfkSawGone = true;
		if (bAfkSawGone && AfkSeenRun >= 2) AfkSet(false, TEXT("camera sees you again"));
	}
	else if (bAfkArmed && FaceAge >= Settings.AfkSeconds)
	{
		AfkSet(true, *FString::Printf(TEXT("camera: no face for %.0f s"), FaceAge));
	}
}

FString ULeopardToolsSubsystem::AfkStatus() const
{
	UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	FString S = bAfk ? FString::Printf(TEXT("AFK is ON (%s, %.0f s ago)"), *AfkWhy, Now - AfkChangedAt) : TEXT("AFK is off");
	if (!Settings.bAfkAuto) S += TEXT("\nCamera: not watching (automatic AFK is off)");
	else if (AfkCamAge < 0.f) S += TEXT("\nCamera: can't read it") + (AfkCamWhy.IsEmpty() ? FString() : TEXT(" (") + AfkCamWhy + TEXT(")"));
	else if (AfkCamAge < 2.5f) S += TEXT("\nCamera: sees you");
	else S += FString::Printf(TEXT("\nCamera: no face for %.0f s (AFK at %.0f s)"), AfkCamAge, Settings.AfkSeconds);
	if (!bAfkArmed && !bAfk) S += TEXT("  - waits until it sees you before it can switch on again");
	S += TEXT("\nVoice server: ") + VoiceServer;
	if (!VoiceSaid.IsEmpty()) S += TEXT("\nLast said: ") + VoiceSaid;
	return S;
}

// ---------------------------------------------------------------- voice lines
void ULeopardToolsSubsystem::VoiceAsk(const FLeoAlert& InA, float Now)
{
	FLeoAlert A = InA;
	A.Name = FullNameOf(A.Name);
	A.Recip = FullNameOf(A.Recip);
	// the name as Twitch spells it (Artdeck's queue has it in capitals; capitals get read out letter by letter)
	for (int32 n = RecentNames.Num() - 1; n >= 0; --n) { if (RecentNames[n].Equals(A.Name, ESearchCase::IgnoreCase)) { A.Name = RecentNames[n]; break; } }
	for (int32 n = RecentNames.Num() - 1; n >= 0; --n) { if (RecentNames[n].Equals(A.Recip, ESearchCase::IgnoreCase)) { A.Recip = RecentNames[n]; break; } }
	FString Msg;
	if (A.Kind == 2)
	{
		if (const TPair<FString, float>* M = SubMessages.Find(A.Name.ToLower())) { if (Now - M->Value < 600.f) Msg = M->Key; }
	}
	FVoiceJob J;
	J.N = ++VoiceN;
	J.Key = VoiceKeyOf(InA);
	J.AskedAt = Now;
	VoiceJobs.Add(J);
	auto Clean = [](FString S) { return S.Replace(TEXT("\t"), TEXT(" ")).Replace(TEXT("\n"), TEXT(" ")).Replace(TEXT("\r"), TEXT(" ")); };
	SpeechSend(FString::Printf(TEXT("voice %d\t%d\t%d\t%s\t%d\t%d\t%d\t%s\t%s"), J.N, A.Kind, A.Tier, *Clean(A.Name), A.Months, A.Count, A.Bits, *Clean(A.Recip), *Clean(Msg)));
	LogLine(FString::Printf(TEXT("Voice %d asked: kind %d %s%s"), J.N, A.Kind, *A.Name, Msg.IsEmpty() ? TEXT("") : *(TEXT(" + message: ") + Msg)));
	if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"voice_ask\",\"t\":%.3f,\"n\":%d,\"kind\":%d,\"msg\":\"%s\"}"), Now, J.N, A.Kind, *Msg.ReplaceCharWithEscapedChar()));
}

void ULeopardToolsSubsystem::VoiceAlertShown(float Now)
{
	VoiceCurN = 0;
	if (!bAfk || !Settings.bAfkVoice || Current.Kind < 1 || Current.Kind > 5) return;
	VoiceAsk(Current, Now);
	VoiceCurN = VoiceN;
}

void ULeopardToolsSubsystem::VoiceTest()
{
	UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	FLeoAlert A;
	A.Kind = 2; A.Tier = 1; A.Months = 14; A.Name = Settings.TestName;
	SubMessages.Add(A.Name.ToLower(), TPair<FString, float>(TEXT("This is a test message to check the AFK voice."), Now));
	VoiceAsk(A, Now);
	VoiceCurN = VoiceN;   // plays straight away (no alert to wait for)
	LastAction = TEXT("AFK voice test: asked the spare PC");
}

// "voice N PART TOTAL SECS\tPATH\tSAID" (SECS 0 = nothing to play for that part: failed or filtered)
void ULeopardToolsSubsystem::AfkReceive(const FString& Cmd, const FString& Rest, float Now)
{
	if (Cmd == TEXT("cam"))
	{
		FString Age, Why;
		if (!Rest.Split(TEXT(" "), &Age, &Why)) { Age = Rest; Why.Reset(); }
		if (!bAfkCamFake) AfkCamReading(FCString::Atof(*Age), Why);
		return;
	}
	if (Cmd == TEXT("vstat")) { VoiceServer = Rest; return; }
	if (Cmd != TEXT("voice")) return;
	TArray<FString> F;
	Rest.ParseIntoArray(F, TEXT("\t"), false);
	if (F.Num() < 3) return;
	TArray<FString> H;
	F[0].ParseIntoArrayWS(H);
	if (H.Num() < 4) return;
	const int32 N = FCString::Atoi(*H[0]), Part = FCString::Atoi(*H[1]), Total = FCString::Atoi(*H[2]);
	const float Secs = FCString::Atof(*H[3]);
	FVoiceJob* J = VoiceJobs.FindByPredicate([N](const FVoiceJob& X) { return X.N == N; });
	if (!J) return;
	LogLine(FString::Printf(TEXT("Voice %d part %d/%d: %.1f s %s"), N, Part, Total, Secs, *F[2]));
	if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"voice_part\",\"t\":%.3f,\"n\":%d,\"part\":%d,\"total\":%d,\"secs\":%.2f,\"said\":\"%s\"}"), Now, N, Part, Total, Secs, *F[2].ReplaceCharWithEscapedChar()));
	J->Paths.Add(Secs > 0.f ? F[1] : FString());
	J->Saids.Add(F[2]);
	J->PartSecs.Add(Secs);
	J->Expected = FMath::Max(1, Total);
	if (Part == 1 && Secs <= 0.f) { J->State = 2; VoiceServer = TEXT("didn't answer: ") + F[2]; return; }   // no thanks line: give up
	if (Secs > 0.f) VoiceServer = TEXT("ok");
	if (J->State == 0) J->State = 1;
}

bool ULeopardToolsSubsystem::VoiceHolds(float Now) const
{
	if (VoiceCurN == 0) return false;
	const FVoiceJob* J = VoiceJobs.FindByPredicate([this](const FVoiceJob& X) { return X.N == VoiceCurN; });
	if (!J) return false;
	switch (J->State)
	{
	case 0: return Now - J->AskedAt < 15.f;                      // first part not back yet (never hold the alert forever)
	case 1: return true;                                          // a part is waiting to play
	case 3: return Now < J->PlayAt + 0.4f || J->Played < J->Paths.Num() || (J->Paths.Num() < J->Expected && Now - J->AskedAt < 30.f);
	default: return false;
	}
}

bool ULeopardToolsSubsystem::VoicePlayFile(const FString& Path, float Secs)
{
	TArray<uint8> Data;
	if (!FFileHelper::LoadFileToArray(Data, *Path) || Data.Num() < 44) return false;
	// RIFF/WAVE: find "fmt " and "data"
	int32 Pos = 12, Rate = 0, Chans = 0, Bits = 0, DataAt = -1, DataLen = 0;
	while (Pos + 8 <= Data.Num())
	{
		const int32 Len = Data[Pos + 4] | (Data[Pos + 5] << 8) | (Data[Pos + 6] << 16) | (Data[Pos + 7] << 24);
		if (FMemory::Memcmp(&Data[Pos], "fmt ", 4) == 0 && Pos + 24 <= Data.Num())
		{
			Chans = Data[Pos + 10] | (Data[Pos + 11] << 8);
			Rate = Data[Pos + 12] | (Data[Pos + 13] << 8) | (Data[Pos + 14] << 16) | (Data[Pos + 15] << 24);
			Bits = Data[Pos + 22] | (Data[Pos + 23] << 8);
		}
		else if (FMemory::Memcmp(&Data[Pos], "data", 4) == 0) { DataAt = Pos + 8; DataLen = FMath::Min(Len, Data.Num() - DataAt); break; }
		Pos += 8 + Len + (Len & 1);
	}
	if (DataAt < 0 || Rate <= 0 || Chans <= 0 || Bits != 16) return false;
	USoundWaveProcedural* W = NewObject<USoundWaveProcedural>(this);
	W->SetSampleRate(Rate);
	W->NumChannels = Chans;
	W->Duration = (float)DataLen / (Rate * Chans * 2);
	W->bLooping = false;
	W->QueueAudio(&Data[DataAt], DataLen);
	if (VoiceComp) VoiceComp->Stop();
	VoiceComp = UGameplayStatics::SpawnSound2D(GetWorld(), W, FMath::Clamp(Settings.AfkVoiceVolume, 0.f, 2.f));
	return VoiceComp != nullptr;
}

void ULeopardToolsSubsystem::AfkTick(float Now)
{
	// camera readings (the helper asks the spare PC) and the voice server's health
	// test runs never read his real camera (c122: it switched AFK on mid-test); they use "cam AGE" readings
	if (Settings.bAfkAuto && !bAfkCamFake && !bTest && SpeechSock && Now >= AfkNextCamAsk)
	{
		AfkNextCamAsk = Now + 2.f;
		SpeechSend(TEXT("cam"));
		if (AfkCamAge >= 0.f && Now - AfkCamAt > 12.f) AfkCamReading(-1.f, TEXT("no answer"));
	}
	static float NextVping = 0.f;
	if (SpeechSock && Now >= NextVping) { NextVping = Now + 10.f; SpeechSend(TEXT("vping")); }

	// the alert's voice: as soon as it's ready, but not over the alert's first 2.5 s. Sub/resub alerts have a 10-18 s music
	// clip (test c120): waiting for it to end made every line start 8 s late, so he talks over the music like live.
	if (VoiceCurN != 0)
	{
		FVoiceJob* J = VoiceJobs.FindByPredicate([this](const FVoiceJob& X) { return X.N == VoiceCurN; });
		const bool bStandalone = !bAlertRunning;   // menu test: no alert to wait for
		const bool bSoundDone = bStandalone || (bAlertRunning && bAlertShown && Now - AlertStart > 2.5f);
		if (J && (J->State == 1 || J->State == 3) && bSoundDone && Now >= J->PlayAt)
		{
			if (J->Played < J->Paths.Num())
			{
				const int32 P = J->Played++;
				const float Secs = J->PartSecs[P];
				if (Secs > 0.f && VoicePlayFile(J->Paths[P], Secs))
				{
					J->PlayAt = Now + Secs + 0.25f;
					J->State = 3;
					VoiceSaid = J->Saids[P];
					++VoicePlays;
					LogLine(FString::Printf(TEXT("Voice %d part %d playing (%.1f s): %s"), J->N, P + 1, Secs, *VoiceSaid));
					if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"voice_play\",\"t\":%.3f,\"n\":%d,\"part\":%d,\"secs\":%.2f,\"said\":\"%s\"}"), Now, J->N, P + 1, Secs, *VoiceSaid.ReplaceCharWithEscapedChar()));
				}
			}
			else if (J->Paths.Num() >= J->Expected || Now - J->AskedAt > 30.f)
			{
				J->State = 4;   // all parts played (or the rest never came)
				LogLine(FString::Printf(TEXT("Voice %d done"), J->N));
				if (bTest) TestWrite(FString::Printf(TEXT("{\"ev\":\"voice_done\",\"t\":%.3f,\"n\":%d}"), Now, J->N));
			}
		}
		if (J && J->State == 0 && Now - J->AskedAt >= 15.f) { J->State = 2; LogLine(FString::Printf(TEXT("Voice %d: no answer in 15 s, alert goes on without it"), J->N)); }
		if (!J || J->State == 2 || J->State == 4) { if (bStandalone || !bAlertRunning) VoiceCurN = 0; }
	}
	if (!bAlertRunning && VoiceCurN != 0)
	{
		// the alert ended (or was a menu test that finished): stop following it once its voice is through
		const FVoiceJob* J = VoiceJobs.FindByPredicate([this](const FVoiceJob& X) { return X.N == VoiceCurN; });
		if (!J || J->State == 2 || J->State == 4) VoiceCurN = 0;
	}
	VoiceJobs.RemoveAll([Now, this](const FVoiceJob& X) { return X.N != VoiceCurN && Now - X.AskedAt > 120.f; });
	for (auto It = SubMessages.CreateIterator(); It; ++It) { if (Now - It.Value().Value > 900.f) It.RemoveCurrent(); }
}
