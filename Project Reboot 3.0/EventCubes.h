#pragma once

// Spawns and moves props for the events chosen in the server window.
// Each event is a text file with one prop per line:
//   <seconds> <player|world> <x> <y> <z> <size> <vx> <vy> <vz> <gravity> <stopz|none> <life> [mesh path|-]
// Call EventCubes::Tick() from the game thread.

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "reboot.h"
#include "Actor.h"
#include "Class.h"
#include "World.h"
#include "NetDriver.h"
#include "NetConnection.h"
#include "PlayerController.h"
#include "Pawn.h"
#include "EventQueue.h"
#include "Transform.h"

namespace EventCubes
{
	struct FCube
	{
		AActor* Actor;
		float X, Y, Z, VX, VY, VZ, Gravity, StopZ, Life;
		bool bHasStop, bResting;
		ULONGLONG Born, LastMove;
	};

	inline std::vector<FCube> Cubes;

	struct FPending
	{
		ULONGLONG Due;
		std::string Line;
	};

	inline std::vector<FPending> Pending;

	inline APawn* HostPawn()
	{
		auto NetDriver = GetWorld()->GetNetDriver();
		if (!NetDriver) return nullptr;

		auto& Connections = NetDriver->GetClientConnections();

		for (int i = 0; i < Connections.Num(); ++i)
		{
			auto Controller = Connections.at(i)->GetPlayerController();
			if (Controller && Controller->GetPawn()) return (APawn*)Controller->GetPawn();
		}

		return nullptr;
	}

	inline void CallBool(UObject* Target, const wchar_t* FunctionPath, bool Value)
	{
		auto Function = FindObject<UFunction>(FunctionPath);
		if (Function) Target->ProcessEvent(Function, &Value);
	}

	// Loads the mesh and returns its full width, so 'size' means the same for any model.
	inline UObject* LoadMesh(const std::string& Path, float& OutWidth)
	{
		static auto MeshClass = FindObject<UClass>(L"/Script/Engine.StaticMesh");

		std::vector<std::string> Candidates;
		if (Path != "-") Candidates.push_back(Path);
		else Candidates = { "/Engine/BasicShapes/Cube.Cube", "/Engine/EngineMeshes/Cube.Cube" };

		for (auto& Candidate : Candidates)
		{
			std::wstring Wide(Candidate.begin(), Candidate.end());
			auto Mesh = LoadObject<UObject>(Wide.c_str(), MeshClass);
			if (!Mesh) continue;

			// FBoxSphereBounds: Origin, BoxExtent, SphereRadius.
			struct { float Origin[3]; float Extent[3]; float Radius; char Slack[36]; } Bounds{};
			static auto GetBounds = FindObject<UFunction>(L"/Script/Engine.StaticMesh.GetBounds");
			if (GetBounds) Mesh->ProcessEvent(GetBounds, &Bounds);

			OutWidth = Bounds.Extent[0] > 1.f ? Bounds.Extent[0] * 2.f : 100.f;
			return Mesh;
		}

		LOG_WARN(LogDev, "EventCubes: no mesh could be loaded for '{}'", Path);
		return nullptr;
	}

	inline AActor* SpawnProp(const FVector& Location, float Size, const std::string& MeshPath)
	{
		float Width = 100.f;
		auto Mesh = LoadMesh(MeshPath, Width);
		if (!Mesh) return nullptr;

		static auto ActorClass = FindObject<UClass>(L"/Script/Engine.StaticMeshActor");
		const float Scale = Size / Width;
		auto Actor = GetWorld()->SpawnActor<AActor>(ActorClass, Location, FQuat(), FVector(Scale, Scale, Scale));

		if (!Actor)
		{
			LOG_WARN(LogDev, "EventCubes: spawn failed");
			return nullptr;
		}

		static auto ComponentOffset = Actor->GetOffset("StaticMeshComponent");
		auto Component = Actor->Get<UObject*>(ComponentOffset);
		if (!Component) return Actor;

		// No collision: cubes pass through players and buildings instead of trapping them.
		CallBool(Actor, L"/Script/Engine.Actor.SetActorEnableCollision", false);

		static auto SetMobility = FindObject<UFunction>(L"/Script/Engine.SceneComponent.SetMobility");
		uint8_t Movable = 2;
		Component->ProcessEvent(SetMobility, &Movable);

		static auto SetStaticMesh = FindObject<UFunction>(L"/Script/Engine.StaticMeshComponent.SetStaticMesh");
		struct { UObject* NewMesh; bool ReturnValue; } Params{ Mesh, false };
		Component->ProcessEvent(SetStaticMesh, &Params);

		// Visible to every player at any distance.
		static auto RelevantOffset = Actor->GetOffset("bAlwaysRelevant");
		static auto RelevantMask = GetFieldMask(Actor->GetProperty("bAlwaysRelevant"));
		Actor->SetBitfieldValue(RelevantOffset, RelevantMask, true);

		CallBool(Component, L"/Script/Engine.ActorComponent.SetIsReplicated", true);
		CallBool(Actor, L"/Script/Engine.Actor.SetReplicates", true);
		CallBool(Actor, L"/Script/Engine.Actor.SetReplicateMovement", true);
		Actor->GetNetUpdateFrequency() = 30.f;
		Actor->ForceNetUpdate();

		return Actor;
	}

	inline void Clear()
	{
		Pending.clear();
		for (auto& Cube : Cubes) Cube.Actor->K2_DestroyActor();
		Cubes.clear();
	}

	// Spawns one prop from one line of an event file.
	inline void Spawn(const std::string& Line)
	{
		std::istringstream In(Line);
		float Size;
		std::string Space, StopZ, Mesh = "-";
		FCube Cube{};

		if (!(In >> Space >> Cube.X >> Cube.Y >> Cube.Z >> Size >> Cube.VX >> Cube.VY >> Cube.VZ >> Cube.Gravity >> StopZ >> Cube.Life)) return;
		In >> Mesh;

		Cube.bHasStop = StopZ != "none";
		if (Cube.bHasStop) Cube.StopZ = (float)std::atof(StopZ.c_str());

		if (Space == "player")
		{
			auto Pawn = HostPawn();
			if (!Pawn) return;

			auto Origin = ((AActor*)Pawn)->GetActorLocation();
			Cube.X += Origin.X;
			Cube.Y += Origin.Y;
			Cube.Z += Origin.Z;
			Cube.StopZ += Origin.Z;
		}

		Cube.Actor = SpawnProp(FVector(Cube.X, Cube.Y, Cube.Z), Size, Mesh);
		if (!Cube.Actor) return;

		Cube.Born = Cube.LastMove = GetTickCount64();
		Cubes.push_back(Cube);
	}

	// Schedules every line of an event file.
	inline void Play(const std::string& Path)
	{
		std::ifstream File(Path);
		std::string Line;
		const ULONGLONG Now = GetTickCount64();
		int Count = 0;

		while (std::getline(File, Line))
		{
			std::istringstream In(Line);
			float At;
			std::string Rest;
			if (!(In >> At) || !std::getline(In, Rest)) continue;
			Pending.push_back({ Now + (ULONGLONG)(At * 1000), Rest });
			++Count;
		}

		LOG_INFO(LogDev, "EventCubes: {} props queued from {}", Count, Path);
	}

	inline void SpawnDue()
	{
		const ULONGLONG Now = GetTickCount64();

		// A few per tick so a large event does not freeze the server.
		int Budget = 8;

		for (size_t i = 0; i < Pending.size() && Budget > 0;)
		{
			if (Pending[i].Due > Now) { ++i; continue; }

			const std::string Line = Pending[i].Line;
			Pending.erase(Pending.begin() + i);
			Spawn(Line);
			--Budget;
		}
	}
	inline void Move()
	{
		const ULONGLONG Now = GetTickCount64();

		for (size_t i = 0; i < Cubes.size();)
		{
			auto& Cube = Cubes[i];
			const float Age = (Now - Cube.Born) / 1000.f;

			if (Age >= Cube.Life)
			{
				Cube.Actor->K2_DestroyActor();
				Cubes.erase(Cubes.begin() + i);
				continue;
			}

			++i;

			if (Cube.bResting || Now - Cube.LastMove < 33) continue;
			if (Cube.VX == 0 && Cube.VY == 0 && Cube.VZ == 0 && Cube.Gravity == 0) continue;

			Cube.LastMove = Now;
			float Z = Cube.Z + Cube.VZ * Age - 0.5f * Cube.Gravity * Age * Age;

			if (Cube.bHasStop && (Cube.Z > Cube.StopZ ? Z <= Cube.StopZ : Z >= Cube.StopZ))
			{
				Z = Cube.StopZ;
				Cube.bResting = Cube.VX == 0 && Cube.VY == 0;
			}

			Cube.Actor->TeleportTo(FVector(Cube.X + Cube.VX * Age, Cube.Y + Cube.VY * Age, Z), FRotator{});
			Cube.Actor->ForceNetUpdate();
		}
	}

	inline void Tick()
	{
		for (auto& Request : EventQueue::Take())
		{
			if (Request.empty()) Clear();
			else Play(Request);
		}

		SpawnDue();
		Move();
	}
}
