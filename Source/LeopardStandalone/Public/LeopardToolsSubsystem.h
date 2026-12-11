// Leopard alert tools: F12 menu (test alerts + settings), transparent background, saved settings,
// Ghost, fitted sign, text effects, alert light, smooth pose changes and idle variety.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "HAL/PlatformProcess.h"
#include "TwitchChatConnector.h"   // TwiWorks: FTwitchSubscription, FTwitchCheer, delegates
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
	bool bGlowAlpha = true;      // glow over the transparent background counts as coverage (his report Nov 30)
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
	bool bIdleVariety = true;    // now and then: a look, a few nods, a brow raise; mostly still
	bool bEndWithSound = true;   // finish the alert when its sound ends (Artdeck holds every alert ~10-16 s)
	float IdleSpeed = 0.6f;      // his ask Nov 29: idle too jerky -> Artdeck's idle animation + our looks/nods slowed
	bool bSantaHat = true;       // his ask Nov 30: our own Santa hat on his head (he may swap in a Fab one later)
	bool bXmasOutfit = true;     // his ask Dec 1: red jacket with white snowflakes + brown Santa boots with white fur
	bool bNeonFrame = true;      // his ask Nov 30 (2): sign frame = glowing white neon tube with round corners
	// his ask Nov 30 (3): sliders for the sign's neon glow and for where his hands hold the sign
	float SignGlow = 0.35f;      // soft glow around the tube (strength)
	float SignGlowSize = 0.55f;  // how far that glow reaches (board units; the tube is 0.17 thick)
	float SignTube = 3.f;        // brightness of the tube itself
	float HandInset = 0.f;       // 0 = hands on the bottom corners, higher = further in toward the middle
	// his ask Dec 3: hold Space (app focused) and talk into "Microphone (Voicemod)" -> he holds up a sign with the words
	bool bSpeechSign = true;
	float SpeechSeconds = 5.f;   // each sign shows this long (his ask: 5 s), longer speech = more signs
	// his ask Dec 6: AFK mode (LeopardAfk.cpp). F9 toggles it; it also turns on by itself after AfkSeconds without his
	// face on the webcam. While AFK every alert also speaks in his cloned voice (resubs read their message, cut at 80
	// characters on a whole word) and the case lid says "AFK" between alerts.
	bool bAfkAuto = true;
	float AfkSeconds = 30.f;     // his pick: 30 s of not seeing him
	bool bAfkVoice = true;
	float AfkVoiceVolume = 1.f;
	bool bAfkLid = true;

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
	int32 Kind = 0;       // 0 unknown, 1 sub, 2 resub, 3 gift, 4 gift bomb, 5 cheer, 6 speech sign (his words, not an alert), 7 ads warning
	int32 Tier = 1;       // 0 prime, 1..3
	int32 Bits = 0;
	int32 Count = 0;
	int32 Months = 0;
	FString Name;
	FString Recip;        // single gift: who got it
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
	void NoteMenuGift() { ++MenuGiftsPending; }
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
	void ReplayLast();               // his ask Dec 3: play the latest alert again (exact copy of its queue item)
	FString ReplayLabel() const;
	FString LastAction;
	// his ask Dec 3: the mouse can leave the app's window any time (it used to be locked in unless F12 was open)
	void FreeMouse();
	// his ask Dec 3: speech sign (LeopardSpeech.cpp). Space held = listening; words go on the sign for 5 s, then idle.
	void SpeechKey(bool bDown);
	bool SpeechCancel();             // Esc / menu button: drop what's waiting and put the sign down now
	void SpeechSay(const FString& Words);   // show these words (the helper's result; also the menu's test sign)
	FString SpeechStatus() const;
	bool IsSpeechBusy() const { return bSpeechHeld || SpeechState != 0 || SpeechChunks.Num() > 0 || AdPendingMin > 0; }
	bool IsSpeechHeld() const { return bSpeechHeld; }
	// his ask Dec 3: a single gifted sub showed "NEW SUB" first. Twitch sends a 1-sub "community gift" note, then the
	// real gift with the recipient: we hold the note back and drop it once the real gift comes (LeopardAlertFX.cpp)
	void PassSub(const FTwitchSubscription& Sub);   // on to Artdeck's OnSub (the Twitch delegate, else the level event)
	void HandleTwitchSubTest(const FTwitchSubscription& Sub) { HandleTwitchSub(Sub); }
	// his ask Dec 6: AFK mode (LeopardAfk.cpp)
	void AfkSet(bool bOn, const TCHAR* Why);
	void AfkToggleKey() { AfkSet(!bAfk, TEXT("F9")); }
	bool IsAfk() const { return bAfk; }
	FString AfkStatus() const;
	void AfkCamReading(float FaceAge, const FString& Why);   // seconds since his face was last seen (< 0 = camera not readable)
	void VoiceTest();                                          // menu: say a test resub line in his voice
	FString VoiceLastSaid() const { return VoiceSaid; }
	int32 VoicePlays = 0;                                      // test report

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
	TArray<FString> LastQueueKeys;   // queue as seen last tick; new items = what was appended since

	// ---------------- sign + texts
	struct FTextInfo
	{
		TWeakObjectPtr<UTextRenderComponent> Comp;
		FColor OrigColor;
		float OrigSize = 1.f;
		FVector OrigScale = FVector::OneVector;
		UMaterialInstanceDynamic* Neon = nullptr;   // kept alive by KeepAlive
		float LimitLocal = 0.f;                     // max text width (local units) before shrinking; 0 = board decides
		FTransform OrigRel;
		TWeakObjectPtr<UTextRenderComponent> Halo;   // copy behind the text drawing the neon glow
		UMaterialInstanceDynamic* HaloMID = nullptr;
		TArray<TWeakObjectPtr<UTextRenderComponent>> HaloRing;   // faint copies around it: a wider, softer glow, no boxes
		TWeakObjectPtr<UStaticMeshComponent> Card;   // wide soft glow behind the line (reaches past the word ends)
		UMaterialInstanceDynamic* CardMID = nullptr;
	};
	void CardTick(FTextInfo& Info, bool bShow, const FLinearColor& Col, float Strength, float MaxHW);
	// Artdeck's alert timing = Delay nodes in the sign Blueprint (10-15 s) and the level Blueprint (16 s per queue item).
	// We run those two actors' clocks slower/faster (their meshes' animation speed is compensated, so he moves normally):
	// hold while the sound plays, skip ahead once it has ended, skip the dead wait before the next queued alert.
	void SetAlertClock(float Rate);
	float ClockRate = -1.f;
	// UE 5.5 runs Delay nodes on the world's frame time whatever an actor's dilation is, so we advance those two
	// actors' Delays ourselves early each frame (before the engine does), by frame time x ClockRate
	struct FLeoClockTick* ClockTickFn = nullptr;
	void ShutdownClock();
public:
	void ClockTick(float DeltaTime);
private:
	double HoldStartReal = -1.0;
	int32 QueueDropped = 0;
	FLeoAlert QueueFront;            // front of Artdeck's queue = the alert playing now
	bool bHaveFront = false;
	// latest alert that really showed, as text of Artdeck's queue item; also kept in Saved\LeopardLastAlert.txt
	void RememberShown();
	void LoadLastAlert();
	void SaveLastAlert();
public:
	void FlushWrites(float Now);   // retries log lines / the latest-alert file that couldn't be written yet
	int32 PendingWrites() const;
private:
	bool bLastDirty = false;
	float NextFlush = 0.f;
	FString LastAlertFile() const;
	FString FullNameOf(const FString& Name) const;   // Artdeck cuts long names: the full one if we've seen it
	FString LastItem, LastFullName, LastDesc;
	int32 LastKind = 0;
	bool bReplayBombReset = false;   // a replayed gift bomb must not make Artdeck skip the next real single gift
	int32 MenuGiftsPending = 0;     // menu "Gift 1 sub" after a test bomb: don't let Artdeck swallow it
	class FBoolProperty* RecentBombProp = nullptr;
	// sign: everything on it hangs off a pivot so it can fly from behind the case to his hands and back
	TWeakObjectPtr<USceneComponent> SignPivot;
	FName SignSocket;
	int32 SignFlight = 0;            // 0 none, 1 case -> hands, 2 hands -> case
	float SignFlightStart = -100.f;
	FVector SignBoardLocal = FVector::ZeroVector;   // board centre in the sign pivot's space
	float SignBoardHalfH = 3.f;                      // board half height in the pivot's space
	float SignGlowK = 0.f, SignGlowK0 = 0.f, SignGlowT0 = -100.f;   // Dec 9 (3) sign glow 0..1: up 0.5 s once in his hands, down 0.5 s as it leaves
	int32 SignGlowDir = 0;
	FTransform SignFlightFrom;
	// his ask Nov 29: hands grip the bottom corners -> arms bent (two-bone IK) to targets set from the board width
	FVector SignPreGrip[2];          // world grip points from Artdeck's pose, before our bend (L, R)
	bool bHavePreGrip = false;
	FVector SignIKTarget[2];         // world grip targets: the board's bottom corners
	float SignIKWeight = 0.f;
	float SignIKMiss[2] = { 0.f, 0.f };   // how far each hand fell short (out of reach), for the log
	// his ask Nov 29 (2): sign no wider than his arms reach; longer names shrink instead
	FVector SignReachC[2];           // world: shoulder + (grip - wrist) from Artdeck's pose = centre of the grip's reach sphere
	float SignReachL[2] = { 0.f, 0.f };   // world: upper + lower arm length
	bool bHaveReach = false;
	float SignIKDbg[4] = { 0.f, 0.f, 0.f, 0.f };   // log: IK target distance / arm length per side (world)
	float SignWidthLatched = -1.f;   // narrowest arm-reach width seen this alert (the sign never goes wider)
	TSet<FName> AnimInterpLogged;      // animations already switched to smooth (logged once each)
	bool bLidWords = false;            // we showed the case-lid texts for a sign alert (hide them again after)
	FString WordsLogged;               // last wording logged (once per alert)
	FTransform SignHideXf() const;
	void SignFlightTick(float Now);
	// case lid takes the alert colour and is where the alert light comes from
	TWeakObjectPtr<UStaticMeshComponent> CaseBody;
	UMaterialInstanceDynamic* LidMID = nullptr;
	FLinearColor LidOrig = FLinearColor(0.f, 0.06f, 0.148f);
	// alert actually showed something (Artdeck swallows the single gifts that follow a gift bomb)
	bool bAlertShown = false;
	bool bNextFromQueue = false;
	// end the alert with its sound: level of the app's own audio output (master submix)
	UFUNCTION() void OnEnvelope(const TArray<float>& Envelope);
	void SoundTick(float Now);
	class USoundSubmix* GetMasterSubmix();
	float SoundLevel = 0.f;
	bool bEnvelopeOn = false, bHeardSound = false, bFastForward = false;
	float QuietSince = -1.f, SoundStart = -1.f;
	double FastStartReal = 0.0;
	double LastEnvReal = 0.0, LevelChangedReal = 0.0;   // a frozen level (no change) also means silence
	float PrevLevel = -1.f;    // the mixer stops sending levels when nothing plays: no update = silence
	float HeardTotal = 0.f, LastSoundNow = 0.f;
	UMaterialInterface* BoardMatIn = nullptr;   // kept alive by KeepAlive
	UMaterialInterface* BoardMatDark = nullptr;

	// sax flies between the case and his hands instead of teleporting
	void SaxTick(float Now);
	TWeakObjectPtr<UStaticMeshComponent> CaseSax;   // SM_Instrument1 (outline SM_Instrument2 is its child)
	FTransform CaseSaxRel;
	bool bSaxWasShown = false;
	int32 SaxFlight = 0;        // 0 none, 1 case -> hands, 2 hands -> case
	float SaxFlightStart = -100.f;
	FTransform SaxFrom;
	FVector LastHands = FVector::ZeroVector;
	TArray<UMaterialInterface*> SaxMats, SaxOutlineMats;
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
	FLinearColor SignWordsColor() const;   // the sign's words = the neon frame (his rule Nov 30)
	TWeakObjectPtr<UInstancedStaticMeshComponent> FxISM;
	TArray<FLeoParticle> Particles;
	float NextSparkle = 0.f;
	int32 LastInstanceCount = -1;
	float ConfettiAt = -1.f;
	// his ask Nov 30: confetti only shoots out of the case; 1 shot per 5 gifted subs / per 500 bits (at least 1), spread
	// evenly over the alert; on sax alerts the case grows 10% with every shot
	int32 ConfettiShots = 0, ConfettiDone = 0;
	float ConfettiStep = 1.f;
	bool bConfettiSax = false;
	float CaseScale = 1.f, CaseScaleTarget = 1.f;
	bool bCaseOrig = false;
	FTransform CaseOrigXf;
	FVector CaseOrigMin = FVector::ZeroVector, CaseOrigMax = FVector::ZeroVector;
	FVector CaseMouth() const;
	float PreviewUntil = -100.f;
	float SignShownAt = -100.f;
	bool bSignWasShown = false;
	float LastLight = -1.f;

	// ---------------- poses (changes 1 + 2)
	void SetupPoses();
	void PoseTick(float Now, float Dt);
	void OnBonesFinalized(TWeakObjectPtr<USkeletalMeshComponent> Comp);
	TSharedPtr<FLeoPoseData> Pose;

	// ---------------- Santa hat (his ask Nov 30): built in code, pinned to Head_M of the sitting, sign and sax meshes
	void HatTick();
	void HatBuild();
	TArray<TWeakObjectPtr<class UProceduralMeshComponent>> Hats;
	TArray<TWeakObjectPtr<USkeletalMeshComponent>> HatOwners;
	int32 HatGen = -1;

	// ---------------- Christmas outfit (his ask Dec 1): jacket/shirt/skin slots -> MI_Xmas_* (snow jacket, boots painted
	// below the ankle line) + white fur cuffs built in code on Knee_L/R of each mesh
	void XmasTick();
	void XmasBuild();
	struct FXmasSwap { TWeakObjectPtr<USkeletalMeshComponent> M; int32 Slot; UMaterialInterface* Orig; UMaterialInterface* Xmas; };
	TArray<FXmasSwap> XmasSwaps;
	TArray<TWeakObjectPtr<class UProceduralMeshComponent>> Cuffs;
	TArray<TWeakObjectPtr<USkeletalMeshComponent>> CuffOwners;
	bool bXmasBuilt = false;
	int32 XmasGen = -1;
	int32 XmasOnSlots = 0;    // test log: slots wearing the Christmas materials right now
	int32 XmasCuffsVis = 0;   // test log: fur cuffs showing

	// ---------------- neon tube sign frame (his ask Nov 30 (2))
	void NeonSetup(AActor* A, USkeletalMeshComponent* SM, FName Socket);
	void NeonPlace(const FTransform& Rel, float W, float H);
	void NeonShow(bool bOn);
	TWeakObjectPtr<class UProceduralMeshComponent> NeonTube, NeonHalo;
	TWeakObjectPtr<class UProceduralMeshComponent> NeonMask;   // hidden: glow shape into custom stencil 77 (alpha mask)
	int32 SignHatIdx = INDEX_NONE;   // which Hats[] entry rides the sign mesh
	FTransform SignHatBack;          // that hat pushed back (Head_M space); blended in by how near the sign is
	float HatBackW = 0.f;            // 0 = normal spot, 1 = fully back
	float HatSignDist = -1.f;        // board centre to head, mesh units (-1 = no sign)
	float NeonPanelGap = 0.f;     // test log: panel edge vs tube inner edge (< 0 = panel under the tube, no gap)
	float NeonPanelCorner = 0.f;   // test log: room left at the panel's corners inside the tube (> 0 = corner hidden)
	UMaterialInstanceDynamic* NeonTubeMID = nullptr;
	UMaterialInstanceDynamic* NeonHaloMID = nullptr;
	float NeonW = 0.f, NeonH = 0.f;          // centreline size built
	FVector4 NeonBuiltKey = FVector4(-1, -1, -1, -1);
	float NeonLightLevel = 0.f, LastNeonLight = 0.f;

	// ---------------- full names: Artdeck shortens names before they reach its queue ("THISISAVERYLO-"), so we
	// pass TwiWorks' sub/cheer events through ourselves, note the full name, and hand them on unchanged.
	UFUNCTION() void HandleTwitchSub(FTwitchSubscription Sub);
	UFUNCTION() void HandleTwitchCheer(FTwitchCheer Cheer);
	void HookTwitch(float Now);
	void UnhookTwitch();
	void NoteName(const FString& N);
	TArray<FString> RecentNames;
	struct FHeldGift { FTwitchSubscription Sub; float At = 0.f; };
	TArray<FHeldGift> HeldGifts;              // 1-sub community-gift notes waiting for their real gift (max 4 s)
	TMap<FString, float> RecentRealGifts;     // gifter -> when a gift with a recipient came (note arriving after it = drop)
	void GiftHoldTick(float Now);
	float NextHookCheck = 0.f;
	TWeakObjectPtr<UTwitchChatConnector> HookedConn;
	FTwitchNewSubscriptionDelegate OrigSubDelegate;
	FTwitchCheerDelegate OrigCheerDelegate;

	// ---------------- speech sign (LeopardSpeech.cpp): helper program LeopardSpeech\leospeech.py (Whisper on the GPU)
	void SpeechTick(float Now);
	void SpeechSend(const FString& Msg);
	void SpeechStartHelper(float Now);
	void SpeechStopHelper();
	void SpeechReceive(float Now);
	bool CallSignEvent(const TCHAR* Name);
	bool ArtdeckBusy() const;
	void SetArtdeckRunning(bool bOn);
	FProcHandle SpeechProc;
	class FSocket* SpeechSock = nullptr;
	TSharedPtr<class FInternetAddr> SpeechAddr;
	int32 SpeechPort = 47811;
	float SpeechNextLaunch = 0.f, SpeechNextPing = 0.f, SpeechSeenAt = -100.f;
	FString SpeechHelperState = TEXT("starting");
	bool bSpeechHeld = false;
	int32 SpeechN = 0;
	float SpeechHeldAt = 0.f;
	TArray<FString> SpeechChunks;     // signs waiting: "LINE 1\nLINE 2"
	FString SpeechNow;                // sign showing
	int32 SpeechState = 0;            // 0 none, 1 standing up, 2 showing, 3 sitting down (Artdeck still held)
	float SpeechT0 = 0.f, SpeechWaitSince = -1.f;
	bool bSpeechAlert = false;        // the alert running is our speech sign
	// ---------------- ads warning (his ask Dec 11): Streamer.bot's Upcoming Ad writes LeopardAds.txt, he holds up "ADS IN N MIN"
	bool bAdSign = false;             // the speech-sign slot is showing the ads warning
	int32 AdPendingMin = 0;           // minutes until the ad, as asked (0 = none waiting)
	float AdAskedAt = -1000.f, AdLastAskAt = -1000.f, AdNextPoll = 0.f;
	int32 AdShowMin = 0;              // minutes on the sign
	FDateTime AdFileStamp = FDateTime::MinValue();
	bool bAdFileSeen = false;
	int32 AdShown = 0;                // test report
	UPROPERTY() TObjectPtr<class UAudioComponent> AdChimeComp;
	FString AdsFile() const;
	void AdsPoll(float Now);
	void AdsChime();
	bool AdsTick(float Now);          // true while the ads warning owns the sign
	public: void AdsWarn(int32 Minutes, const TCHAR* From); private:
	FString SpeechLastHeard;
	float NextMouseCheck = 0.f;

	// ---------------- AFK mode (LeopardAfk.cpp)
	void AfkTick(float Now);
	void AfkReceive(const FString& Cmd, const FString& Rest, float Now);   // "voice" / "cam" / "vstat" from the helper
	void VoiceAsk(const FLeoAlert& A, float Now);
	void VoiceAlertShown(float Now);       // an alert just appeared: ask for (or pick up) its voice line
	bool VoiceHolds(float Now) const;      // keep the alert up: its voice line is coming or playing
	bool VoicePlayFile(const FString& Path, float Secs);
	static FString VoiceKeyOf(const FLeoAlert& A);
	bool NeedHelper() const { return Settings.bSpeechSign || Settings.bAfkVoice || Settings.bAfkAuto; }
	bool bAfk = false;
	bool bAfkArmed = true;                 // auto-AFK may turn on (off after he turns AFK off by hand while away)
	bool bAfkSawGone = false;              // the camera saw him gone while AFK (then seeing him again ends AFK)
	float AfkCamAge = -1.f;                // last reading: seconds since his face was seen (-1 = no camera)
	FString AfkCamWhy;
	float AfkCamAt = -100.f, AfkNextCamAsk = 0.f;
	int32 AfkSeenRun = 0;                  // readings in a row with his face
	float AfkChangedAt = 0.f;
	FString AfkWhy;
	bool bAfkCamFake = false;              // test runs feed readings themselves
	FString VoiceServer = TEXT("down?");
	// one alert's voice: parts arrive one by one (thanks line, then the message); Paths/Saids hold them in order
	struct FVoiceJob { int32 N = 0; FString Key; float AskedAt = 0.f; int32 State = 0; /*0 asked 1 has unplayed parts 2 failed 3 playing 4 done*/
		TArray<FString> Paths; TArray<FString> Saids; TArray<float> PartSecs; int32 Expected = 1; int32 Played = 0; float PlayAt = 0.f; };
	TArray<FVoiceJob> VoiceJobs;
	int32 VoiceN = 0;
	int32 VoiceCurN = 0;                   // job of the alert showing (0 = none)
	FString VoiceSaid;
	TMap<FString, TPair<FString, float>> SubMessages;   // lower-case name -> (resub message, when)
	bool bLidAfk = false;
	UPROPERTY() TObjectPtr<class UAudioComponent> VoiceComp;
public:
	FString SpeechTestWav;            // test runs: the helper uses this file instead of the mic
	int32 SpeechShown = 0;            // test report: signs shown
	FString SpeechNowText() const { return SpeechNow; }
	int32 SpeechStateNow() const { return SpeechState; }
private:

	// ---------------- test mode (-LeoTest): scripted alerts, frame capture, report, then quit (LeopardTest.cpp)
public:
	bool IsTestMode() const { return bTest; }
private:
	void TestBegin();
	void TestTick(float Now);
	bool TestRunStep(const FString& Line, float Now);
	void TestCapture(float Now, bool bFull, const FString& Label);
	void TestReport(float Now, const FString& FrameFile, const FString& Label);
	void TestDumpScene();
	void TestWrite(const FString& Line);
	bool bTest = false;
	FString TestOut;
	TArray<FString> TestSteps;
	int32 TestStep = 0;
	float TestNext = 4.f;
	float TestIdleSince = -1.f;
	float TestIdleUntil = -1.f;
	float TestMaxTime = 400.f;
	int32 TestFrames = 0;
	int32 TestEvery = 3;        // capture every Nth frame (30 fps fixed -> 10 fps)
	uint64 TestFrameNo = 0;
	FString TestLabel;
	FString TestLastTexts;
	class FArchive* TestFile = nullptr;

	UPROPERTY()
	TArray<TObjectPtr<UObject>> KeepAlive;
	UPROPERTY()
	TObjectPtr<UMaterialParameterCollection> MPC;
};
