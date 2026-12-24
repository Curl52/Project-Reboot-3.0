#pragma once

// Runs the buttons and timed events of the server window's Toolbox tab.
// A request is one or more commands separated by ';'. Besides the normal chat commands:
//   play <event file>                    lines of "<seconds> <command>"
//   clear                                remove everything spawned here and stop events
//   at <x> <y> <z> <class> [seconds]     spawn near you (100 units = about 1 metre)
//   loot <x> <y> <z> <item> [amount]     drop items near you
//   respawn | redeploy | infammo | infmats | godmode  [on|off]   (no word = switch over)
//   gather <radius>                      move bots into a circle around you
//   chase <speed> <damage>               bots run at you and hit you; "chase 0" stops them
//   outfit <random|CID name>             change your outfit during the match
//   console <command>                    run an engine console command
// Call EventToolbox::Tick() from the game thread.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "reboot.h"
#include "Actor.h"
#include "BuildingActor.h"
#include "EventQueue.h"
#include "FortGameStateAthena.h"
#include "FortPickup.h"
#include "FortPlayerControllerAthena.h"
#include "FortPlaylistAthena.h"
#include "GameplayStatics.h"
#include "KismetSystemLibrary.h"
#include "NetConnection.h"
#include "NetDriver.h"

void ServerCheatHook(AFortPlayerControllerAthena* PlayerController, FString Msg);

namespace EventToolbox
{
	struct FPending
	{
		ULONGLONG Due;
		std::string Command;
		FVector Origin;
		bool bHasOrigin;
	};

	inline std::vector<FPending> Pending;
	inline std::vector<AActor*> Spawned;

	inline AFortPlayerControllerAthena* Host()
	{
		auto NetDriver = GetWorld()->GetNetDriver();
		if (!NetDriver) return nullptr;

		auto& Connections = NetDriver->GetClientConnections();

		for (int i = 0; i < Connections.Num(); ++i)
		{
			auto Controller = Connections.at(i)->GetPlayerController();
			if (Controller) return (AFortPlayerControllerAthena*)Controller;
		}

		return nullptr;
	}

	inline bool HostLocation(FVector& Out)
	{
		auto Controller = Host();
		auto Pawn = Controller ? Controller->GetPawn() : nullptr;
		if (!Pawn) return false;

		Out = ((AActor*)Pawn)->GetActorLocation();
		return true;
	}

	inline bool Wanted(const std::string& Word, bool bCurrent)
	{
		return Word == "on" || (Word != "off" && !bCurrent);
	}

	inline void SetRespawn(AFortGameStateAthena* GameState, const std::string& Word)
	{
		GET_PLAYLIST(GameState);
		if (!CurrentPlaylist) return;

		auto& Type = CurrentPlaylist->GetRespawnType();
		const bool bOn = Wanted(Word, (int)Type != 0);
		Type = (EAthenaRespawnType)(bOn ? 1 : 0);
		LOG_INFO(LogDev, "Toolbox: respawn {}", bOn);
	}

	inline void SetRedeploy(AFortGameStateAthena* GameState, const std::string& Word)
	{
		static auto Offset = GameState->GetOffset("DefaultGliderRedeployCanRedeploy", false);
		if (Offset == -1) return;

		auto& Value = GameState->Get<float>(Offset);
		Value = Wanted(Word, Value != 0.f) ? 1.f : 0.f;
		LOG_INFO(LogDev, "Toolbox: glider redeploy {}", Value != 0.f);
	}

	inline void SpawnClass(const FVector& Location, const std::string& Path, float Seconds)
	{
		static auto BlueprintClass = FindObject<UClass>(L"/Script/Engine.BlueprintGeneratedClass");
		std::wstring Wide(Path.begin(), Path.end());
		auto Class = LoadObject<UClass>(Wide.c_str(), BlueprintClass);

		if (!Class)
		{
			LOG_WARN(LogDev, "Toolbox: no class '{}'", Path);
			return;
		}

		FRotator Level{};
		auto Actor = GetWorld()->SpawnActor<AActor>(Class, Location, Level.Quaternion(), FVector(1, 1, 1));
		if (!Actor) return;

		auto Controller = Host();

		if (Path.find("/Building/") != std::string::npos && Controller)
		{
			// Arguments are (who built it, the building itself), as for a player's own build.
			auto Building = (ABuildingActor*)Actor;
			Building->InitializeBuildingActor(Controller, Building, false);
		}

		if (Seconds > 0)
		{
			static auto SetLifeSpan = FindObject<UFunction>(L"/Script/Engine.Actor.SetLifeSpan");
			Actor->ProcessEvent(SetLifeSpan, &Seconds);
		}

		Spawned.push_back(Actor);
	}

	inline void DropLoot(const FVector& Location, const std::string& Item, int Amount)
	{
		auto Definition = Cast<UFortWorldItemDefinition>(FindObject(Item, nullptr, ANY_PACKAGE));
		auto GameState = Cast<AFortGameStateAthena>(GetWorld()->GetGameState());

		if (!Definition || !GameState)
		{
			LOG_WARN(LogDev, "Toolbox: no item '{}'", Item);
			return;
		}

		PickupCreateData CreateData;
		CreateData.ItemEntry = FFortItemEntry::MakeItemEntry(Definition, Amount, -1, MAX_DURABILITY, Definition->GetFinalLevel(GameState->GetWorldLevel()));
		CreateData.SpawnLocation = Location;
		CreateData.bToss = true;
		CreateData.bShouldFreeItemEntryWhenDeconstructed = true;
		AFortPickup::SpawnPickup(CreateData);
	}

	inline void Clear()
	{
		Pending.clear();

		// Only destroy what is still alive; players may have broken some pieces already.
		auto All = UGameplayStatics::GetAllActorsOfClass(GetWorld(), AActor::StaticClass());

		for (int i = 0; i < All.Num(); ++i)
		{
			if (std::find(Spawned.begin(), Spawned.end(), All.at(i)) != Spawned.end())
				All.at(i)->K2_DestroyActor();
		}

		All.Free();
		Spawned.clear();
	}

	// Schedules every line of an event file around where you are standing now.
	inline void Play(const std::string& Path)
	{
		FVector Origin;
		const bool bHasOrigin = HostLocation(Origin);

		std::ifstream File(Path);
		std::string Line;
		const ULONGLONG Now = GetTickCount64();
		int Count = 0;

		while (std::getline(File, Line))
		{
			std::istringstream In(Line);
			float At;
			std::string Rest;
			if (!(In >> At) || !std::getline(In >> std::ws, Rest)) continue;
			Pending.push_back({ Now + (ULONGLONG)(At * 1000), Rest, Origin, bHasOrigin });
			++Count;
		}

		LOG_INFO(LogDev, "Toolbox: {} steps from {}", Count, Path);
	}

	inline float ChaseSpeed = 0;
	inline float ChaseDamage = 0;

	// Every pawn in the match except yours.
	inline std::vector<AFortPawn*> OtherPawns()
	{
		std::vector<AFortPawn*> Result;
		static auto PawnClass = FindObject<UClass>(L"/Script/FortniteGame.FortPlayerPawn");
		auto Controller = Host();
		if (!Controller) return Result;

		auto All = UGameplayStatics::GetAllActorsOfClass(GetWorld(), PawnClass);

		for (int i = 0; i < All.Num(); ++i)
		{
			if (All.at(i) != (AActor*)Controller->GetPawn())
				Result.push_back((AFortPawn*)All.at(i));
		}

		All.Free();
		return Result;
	}

	inline void Gather(float Radius)
	{
		FVector Center;
		if (!HostLocation(Center)) return;

		auto Pawns = OtherPawns();

		for (size_t i = 0; i < Pawns.size(); ++i)
		{
			const float Angle = 6.2831853f * i / Pawns.size();
			Pawns[i]->TeleportTo(FVector(Center.X + cosf(Angle) * Radius, Center.Y + sinf(Angle) * Radius, Center.Z + 200), FRotator{});
		}
	}

	// A simple chase: push each bot towards you, and hurt you when one is close.
	inline void Chase()
	{
		static ULONGLONG LastMove = 0, LastHit = 0;
		const ULONGLONG Now = GetTickCount64();
		if (ChaseSpeed <= 0 || Now - LastMove < 250) return;
		LastMove = Now;

		FVector Target;
		if (!HostLocation(Target)) return;

		static auto LaunchFn = FindObject<UFunction>(L"/Script/Engine.Character.LaunchCharacter");
		auto Me = (AFortPawn*)Host()->GetPawn();
		bool bInReach = false;

		for (auto Pawn : OtherPawns())
		{
			const FVector From = Pawn->GetActorLocation();
			const float DX = Target.X - From.X, DY = Target.Y - From.Y;
			const float Distance = sqrtf(DX * DX + DY * DY);

			if (Distance < 250)
			{
				bInReach = true;
				continue;
			}

			struct { FVector Velocity; bool bXY; bool bZ; } Params{ FVector(DX / Distance * ChaseSpeed, DY / Distance * ChaseSpeed, 0), true, false };
			Pawn->ProcessEvent(LaunchFn, &Params);
		}

		if (!bInReach || ChaseDamage <= 0 || Now - LastHit < 1000 || !Me->CanBeDamaged()) return;
		LastHit = Now;

		if (Me->GetShield() > 0) Me->SetShield(Me->GetShield() > ChaseDamage ? Me->GetShield() - ChaseDamage : 0);
		else if (Me->GetHealth() > ChaseDamage) Me->SetHealth(Me->GetHealth() - ChaseDamage);
		else EventQueue::Push("suicide");
	}

	inline void Run(const std::string& Command, const FVector* EventOrigin)
	{
		std::istringstream In(Command);
		std::string Name;
		if (!(In >> Name)) return;

		std::string Rest;
		std::getline(In >> std::ws, Rest);
		std::istringstream Args(Rest);
		auto GameState = Cast<AFortGameStateAthena>(GetWorld()->GetGameState());

		if (Name == "play") Play(Rest);
		else if (Name == "clear") Clear();
		else if (Name == "respawn") { if (GameState) SetRespawn(GameState, Rest); }
		else if (Name == "redeploy") { if (GameState) SetRedeploy(GameState, Rest); }
		else if (Name == "infammo") Globals::bInfiniteAmmo = Wanted(Rest, Globals::bInfiniteAmmo);
		else if (Name == "infmats") Globals::bInfiniteMaterials = Wanted(Rest, Globals::bInfiniteMaterials);
		else if (Name == "godmode")
		{
			auto Controller = Host();
			auto Pawn = Controller ? (AActor*)Controller->GetPawn() : nullptr;
			if (Pawn) Pawn->SetCanBeDamaged(!Wanted(Rest, !Pawn->CanBeDamaged()));
		}
		else if (Name == "gather") Gather((float)std::atof(Rest.c_str()));
		else if (Name == "chase")
		{
			ChaseSpeed = ChaseDamage = 0;
			Args >> ChaseSpeed >> ChaseDamage;
		}
		else if (Name == "outfit")
		{
			std::string CID = Rest;

			if (CID == "random")
			{
				static auto OutfitClass = FindObject<UClass>(L"/Script/FortniteGame.AthenaCharacterItemDefinition");
				auto Outfit = GetRandomObjectOfClass<UObject>(OutfitClass);
				if (!Outfit) return;
				CID = Outfit->GetName();
			}

			Run("applycid " + CID, EventOrigin);
		}
		else if (Name == "console")
		{
			std::wstring Wide(Rest.begin(), Rest.end());
			UKismetSystemLibrary::ExecuteConsoleCommand(GetWorld(), Wide.c_str(), nullptr);
		}
		else if (Name == "at" || Name == "loot")
		{
			float X, Y, Z;
			std::string What;
			if (!(Args >> X >> Y >> Z >> What)) return;

			FVector Origin;
			if (EventOrigin) Origin = *EventOrigin;
			else if (!HostLocation(Origin)) return;

			const FVector Location(Origin.X + X, Origin.Y + Y, Origin.Z + Z);

			if (Name == "at")
			{
				float Seconds = 0;
				Args >> Seconds;
				SpawnClass(Location, What, Seconds);
			}
			else
			{
				int Amount = 1;
				Args >> Amount;
				DropLoot(Location, What, Amount);
			}
		}
		else if (auto Controller = Host())
		{
			std::wstring Wide(Command.begin(), Command.end());
			FString Message;
			Message.Set(Wide.c_str());
			ServerCheatHook(Controller, Message);
		}
	}

	// Logs where things stand, so a test can be checked from the server log.
	inline void Report()
	{
		auto Controller = Host();
		auto Pawn = Controller ? (AFortPawn*)Controller->GetPawn() : nullptr;

		if (!Pawn)
		{
			LOG_INFO(LogDev, "Toolbox report: no player pawn");
			return;
		}

		const FVector At = Pawn->GetActorLocation();
		LOG_INFO(LogDev, "Toolbox report: x={} y={} z={} health={} shield={} others={} spawned={}",
			(int)At.X, (int)At.Y, (int)At.Z, (int)Pawn->GetHealth(), (int)Pawn->GetShield(), (int)OtherPawns().size(), (int)Spawned.size());
	}

	inline void Check(const std::string& Name)
	{
		const bool bFound = FindObject(Name, nullptr, ANY_PACKAGE) != nullptr;
		LOG_INFO(LogDev, "Toolbox check: {} {}", Name, bFound ? "found" : "MISSING");
	}

	// A crash inside one command is caught here instead of ending the server.
	inline bool Guarded(void (*Action)(const std::string*, const FVector*), const std::string* Command, const FVector* Origin)
	{
		__try
		{
			Action(Command, Origin);
			return true;
		}
		__except (1)
		{
			return false;
		}
	}

	inline void Execute(const std::string& Command, const FVector* Origin)
	{
		LOG_INFO(LogDev, "Toolbox run: {}", Command);

		const bool bOk = Guarded([](const std::string* Text, const FVector* At)
			{
				if (*Text == "report") Report();
				else if (Text->rfind("check ", 0) == 0) Check(Text->substr(6));
				else Run(*Text, At);
			}, &Command, Origin);

		if (!bOk) LOG_ERROR(LogDev, "Toolbox FAILED: {}", Command);
	}

	// Lines added to test.txt run like button presses.
	inline void ReadTests()
	{
		static std::streamoff Offset = -1;
		static ULONGLONG LastRead = 0;
		if (GetTickCount64() - LastRead < 250) return;
		LastRead = GetTickCount64();

		std::ifstream File("E:\\retrac\\event-menu\\test.txt", std::ios::binary | std::ios::ate);
		if (!File) return;

		const std::streamoff Size = File.tellg();
		if (Offset < 0 || Size < Offset) Offset = Size;
		if (Size == Offset) return;

		File.seekg(Offset);
		std::string Line;

		while (std::getline(File, Line))
		{
			if (File.eof()) break;
			Offset = File.tellg();
			if (!Line.empty() && Line.back() == '\r') Line.pop_back();
			EventQueue::Push(Line);
		}
	}

	// Once you are in a match, turn on respawning and glider redeploy.
	inline void ApplyDefaults()
	{
		static UWorld* AppliedTo = nullptr;
		if (AppliedTo == GetWorld()) return;

		FVector Unused;
		auto GameState = Cast<AFortGameStateAthena>(GetWorld()->GetGameState());
		if (!GameState || !HostLocation(Unused)) return;

		AppliedTo = GetWorld();

		// The "On join" line of menu.txt decides what is switched on for you.
		std::ifstream Menu(EventQueue::Menu);
		std::string Line;
		const std::string Prefix = "On join = ";

		while (std::getline(Menu, Line))
		{
			if (!Line.empty() && Line.back() == '\r') Line.pop_back();
			if (Line.rfind(Prefix, 0) == 0) EventQueue::Push(Line.substr(Prefix.size()));
		}
	}

	inline void Tick()
	{
		ApplyDefaults();
		ReadTests();

		for (auto& Request : EventQueue::Take())
		{
			std::istringstream Commands(Request);
			std::string Command;
			while (std::getline(Commands, Command, ';'))
			{
				const auto Start = Command.find_first_not_of(' ');
				if (Start != std::string::npos) Execute(Command.substr(Start), nullptr);
			}
		}

		Chase();

		const ULONGLONG Now = GetTickCount64();

		// A few per tick so a large event does not freeze the server.
		int Budget = 6;

		for (size_t i = 0; i < Pending.size() && Budget > 0;)
		{
			if (Pending[i].Due > Now) { ++i; continue; }

			const FPending Step = Pending[i];
			Pending.erase(Pending.begin() + i);
			Execute(Step.Command, Step.bHasOrigin ? &Step.Origin : nullptr);
			--Budget;
		}
	}
}
