#include "Transport/FactoryTransportSubsystem.h"
#include "Transport/FactoryTruckRenderer.h"
#include "Transport/FactoryRoadTraffic.h"
#include "Algo/BinarySearch.h"
#include "Engine/StaticMesh.h"
#include "Buildings/FactoryBuildingBase.h"
#include "Inventory/FactoryInventoryComponent.h"
#include "Production/FactoryProductionComponent.h"
#include "Terrain/TerrainWorldSubsystem.h"
#include "FactoryGameLog.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "TimerManager.h"
#include "Terrain/TerrainDataLibrary.h"
#include "Roads/RoadNetworkActor.h"

UFactoryTransportSubsystem* UFactoryTransportSubsystem::GetFactoryTransportSubsystem(const UObject* Context)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(Context, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (!World) { UE_LOG(LogFactoryGame, Warning, TEXT("GetFactoryTransportSubsystem failed: invalid world context.")); return nullptr; }
	return World->GetSubsystem<UFactoryTransportSubsystem>();
}

void UFactoryTransportSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Collection.InitializeDependency<UTerrainWorldSubsystem>();
	Traffic = MakeShared<FFactoryRoadTraffic>();
}

void UFactoryTransportSubsystem::Deinitialize()
{
	TGuardValue<bool> Guard(bProcessingShipment, true);
	for (const auto& Pair : Shipments)
	{
		const auto& Cargo = Pair.Value;
		if (!Cargo.bAwaitingReturn && IsValid(Cargo.DestinationBuilding) && IsValid(Cargo.DestinationBuilding->Inventory))
			Cargo.DestinationBuilding->Inventory->CancelReservation(Cargo.ReservationId);
	}
	Shipments.Reset();
	Traffic.Reset();
	// 월드 종료 단계에서는 월드가 소유한 표시 액터도 함께 정리된다.
	TruckRenderer = nullptr;
	if (GetWorld()) GetWorld()->GetTimerManager().ClearTimer(RefreshTimer);
	for (const auto& Pair : Routes)
	{
		if (IsValid(Pair.Value.SourceBuilding)) Pair.Value.SourceBuilding->TransportSourceRouteIds.Remove(Pair.Key);
		if (IsValid(Pair.Value.DestinationBuilding)) Pair.Value.DestinationBuilding->TransportDestinationRouteIds.Remove(Pair.Key);
	}
	Routes.Reset(); Paths.Reset();
	Super::Deinitialize();
}

TStatId UFactoryTransportSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UFactoryTransportSubsystem, STATGROUP_Tickables);
}

bool UFactoryTransportSubsystem::SetTruckStats(int32 NewCapacity, float NewSpeed)
{
	if (NewCapacity <= 0 || !FMath::IsFinite(NewSpeed) || NewSpeed <= 0)
	{
		UE_LOG(LogFactoryGame, Warning, TEXT("SetTruckStats rejected: capacity and speed must be positive and finite [Capacity=%d Speed=%g]"), NewCapacity, NewSpeed);
		return false;
	}
	TruckCapacity = NewCapacity;
	TruckSpeed = NewSpeed;
	UE_LOG(LogFactoryGame, Log, TEXT("Truck stats set [Capacity=%d Speed=%g]"), TruckCapacity, TruckSpeed);
	return true;
}

namespace
{
	// 기본 차체는 범퍼까지 155cm, 바퀴까지 71.5cm이다. 메시 원점의 편차도 포함한다.
	FVector2D TruckExtent(const UStaticMesh* Mesh)
	{
		FVector2D Size(155.,72.);
		if (Mesh)
		{
			const FBox Bounds = Mesh->GetBoundingBox();
			Size.X = FMath::Max(Size.X,FMath::Max(FMath::Abs(Bounds.Min.X),FMath::Abs(Bounds.Max.X)));
			Size.Y = FMath::Max(Size.Y,FMath::Max(FMath::Abs(Bounds.Min.Y),FMath::Abs(Bounds.Max.Y)));
		}
		return Size;
	}
}

bool UFactoryTransportSubsystem::TryDispatchShipment(FGuid RouteId, FFactoryShipment& OutShipment,
	FText& OutFailureReason)
{
	OutShipment = FFactoryShipment();
	OutFailureReason = FText::GetEmpty();
	auto Fail = [&](const FText& Reason, bool bKeepPriority = false)
	{
		if (!bKeepPriority && Traffic) Traffic->ForgetDeparture(RouteId);
		OutFailureReason = Reason;
		UE_LOG(LogFactoryGame, Verbose, TEXT("TryDispatchShipment skipped [Route=%s Capacity=%d Speed=%g]: %s"),
			*RouteId.ToString(), TruckCapacity, TruckSpeed, *Reason.ToString());
		return false;
	};
	if (bProcessingShipment) return Fail(INVTEXT("Shipment processing already in progress."),true);
	const auto* Found = Routes.Find(RouteId);
	if (!Found) return Fail(INVTEXT("Unknown route ID."));
	TGuardValue<bool> Guard(bProcessingShipment, true);
	const FFactoryTransportRoute Route = *Found;
	FFactoryShipment Cargo;
	FText Reason;
	TConstArrayView<FIntPoint> Path;
	if (Evaluate(Route, Path, Reason) != EFactoryTransportRouteStatus::Ready) return Fail(Reason);
	auto* Source = Route.SourceBuilding->Inventory.Get();
	auto* Destination = Route.DestinationBuilding->Inventory.Get();
	if (!IsValid(Source) || !IsValid(Destination))
	{
		UE_LOG(LogFactoryGame, Error, TEXT("TryDispatchShipment missing inventory [Route=%s]"), *RouteId.ToString());
		OutFailureReason = INVTEXT("Missing building inventory.");
		return false;
	}
	const int32 Stock = Source->GetQuantity(EFactoryInventorySlot::Output, Route.ItemId);
	if (Stock <= 0) return Fail(INVTEXT("No output stock."));
	if (Destination->GetReservableSpace(Route.ItemId) <= 0) return Fail(INVTEXT("No available input space."));
	Cargo.ShipmentId = FGuid::NewGuid();
	Cargo.RouteId = RouteId;
	Cargo.SourceBuilding = Route.SourceBuilding;
	Cargo.DestinationBuilding = Route.DestinationBuilding;
	Cargo.ItemId = Route.ItemId;
	Cargo.Path.Append(Path);
	Cargo.MoveSpeed = TruckSpeed;
	PrepareTravelPoints(Cargo);
	if (Cargo.LaneSegments.Num() != Cargo.Path.Num() || Cargo.GetLaneLength() <= 0)
		return Fail(INVTEXT("Invalid lane path."));
	if (!Traffic->Enter(Cargo,*GetWorld()->GetSubsystem<UTerrainWorldSubsystem>(),TruckExtent(TruckMesh)))
		return Fail(INVTEXT("Truck departure blocked by traffic."),true);
	if (!Destination->ReserveIncomingInternal(Route.ItemId, FMath::Min(Stock, TruckCapacity), Cargo.ReservationId, Cargo.Quantity))
	{
		Traffic->Leave(Cargo.ShipmentId);
		OutFailureReason = INVTEXT("No available input space.");
		return false;
	}
	// 예약부터 출고 및 등록까지 외부 이벤트 없이 처리해 중간에 재고가 바뀌지 않도록 한다.
	int32& Remaining = Source->OutputItems.FindChecked(Route.ItemId);
	Remaining -= Cargo.Quantity;
	if (!Remaining) Source->OutputItems.Remove(Route.ItemId);
	Shipments.Add(Cargo.ShipmentId, Cargo);
	OutShipment = Cargo;
	UE_LOG(LogFactoryGame, Verbose, TEXT("Shipment dispatched [Id=%s Route=%s Item=%s Quantity=%d]"),
		*Cargo.ShipmentId.ToString(), *RouteId.ToString(), *Cargo.ItemId.ToString(), Cargo.Quantity);
	Source->OnInventoryChanged.Broadcast({ { EFactoryInventorySlot::Output, Cargo.ItemId } });
	if (IsValid(Destination)) Destination->OnInventoryChanged.Broadcast({ { EFactoryInventorySlot::Input, Cargo.ItemId } });
	OnShipmentStarted.Broadcast(Cargo);
	return true;
}

TArray<FFactoryShipment> UFactoryTransportSubsystem::GetActiveShipments() const
{
	TArray<FFactoryShipment> Result;
	Shipments.GenerateValueArray(Result);
	return Result;
}

void UFactoryTransportSubsystem::SetTruckMesh(UStaticMesh* Mesh)
{
	if (Traffic && !Traffic->Fits(TruckExtent(Mesh)))
	{
		UE_LOG(LogFactoryGame,Warning,TEXT("SetTruckMesh rejected: larger than active traffic clearance [Mesh=%s]"),*GetNameSafe(Mesh));
		return;
	}
	TruckMesh = Mesh;
	UE_LOG(LogFactoryGame, Log, TEXT("Truck mesh set [Mesh=%s]"), *GetNameSafe(Mesh));
}

void UFactoryTransportSubsystem::PrepareTravelPoints(FFactoryShipment& Cargo)
{
	const auto* Terrain = GetWorld()->GetSubsystem<UTerrainWorldSubsystem>();
	TArray<FVector> Points;
	Points.Reserve(Cargo.Path.Num());
	for (const auto& Cell : Cargo.Path)
	{
		const auto* Road = Terrain->GetRoadNetworkAtCell(Cell);
		// 도로 액터는 메시 바닥을 SurfaceZ에 맞춘다. 08 세트의 노면은 그 위에 있다.
		float Z = IsValid(Road) ? Road->SurfaceZ : 0.f;
		if (IsValid(Road) && IsValid(Road->StraightMesh))
		{
			const FVector Size = Road->StraightMesh->GetBoundingBox().GetSize();
			if (FMath::IsNearlyEqual(Size.Y, double(UTerrainDataLibrary::CellSize), .1))
				Z += float(Size.Z);
		}
		Points.Add(Terrain->GridToWorld(Cell, true, Z));
	}
	Cargo.BuildLanePath(Points, -Terrain->GetPortFacingBuilding(Cargo.SourceBuilding, Cargo.Path[0], false),
		Terrain->GetPortFacingBuilding(Cargo.DestinationBuilding, Cargo.Path.Last(), true));
}

bool UFactoryTransportSubsystem::SetShipmentPaused(FGuid ShipmentId, bool bPaused)
{
	auto* Cargo = Shipments.Find(ShipmentId);
	if (!Cargo || Cargo->bAwaitingReturn)
	{
		UE_LOG(LogFactoryGame, Log, TEXT("SetShipmentPaused rejected [Id=%s Paused=%d]: %s"),
			*ShipmentId.ToString(), bPaused, Cargo ? TEXT("Awaiting return") : TEXT("Unknown shipment"));
		return false;
	}
	if (Cargo->bPaused != bPaused)
	{
		Cargo->bPaused = bPaused;
		UE_LOG(LogFactoryGame, Log, TEXT("Shipment pause changed [Id=%s Paused=%d]"), *ShipmentId.ToString(), bPaused);
	}
	return true;
}

bool FFactoryShipment::Advance(double DeltaSeconds, double TotalDistance, double AvailableDistance)
{
	// 길이가 줄면 종점에서 멈추고, 늘면 실제 주행 거리를 그대로 사용한다.
	const double Length = FMath::Max(0.0, TotalDistance);
	TraveledDistance = FMath::Min(TraveledDistance, Length);
	if (!bPaused && MoveSpeed > 0 && DeltaSeconds > 0 && AvailableDistance > 0)
	{
		const double Step = FMath::Min(double(MoveSpeed) * DeltaSeconds, AvailableDistance);
		TraveledDistance = FMath::Min(Length, TraveledDistance + Step);
	}
	// 짧은 구간이나 종점 직전의 실수 반올림 때문에 조기 입고되지 않도록 거리로 판정한다.
	const bool bArrived = TraveledDistance >= Length;
	Progress = bArrived ? 1.f : float(TraveledDistance / Length);
	return bArrived;
}

bool UFactoryTransportSubsystem::GetShipmentTransform(FGuid ShipmentId, FTransform& OutTransform) const
{
	OutTransform = FTransform::Identity;
	const auto* Cargo = Shipments.Find(ShipmentId);
	if (!Cargo || Cargo->LaneSegments.IsEmpty())
	{
		UE_LOG(LogFactoryGame, Verbose, TEXT("GetShipmentTransform unavailable [Id=%s]"), *ShipmentId.ToString());
		return false;
	}
	OutTransform = Cargo->GetLaneTransform();
	return true;
}

void FFactoryShipment::BuildLanePath(TConstArrayView<FVector> Points, FVector EntryDirection, FVector ExitDirection)
{
	// SM_Road_Straight_08의 포장 폭은 400cm이고 코너 중심선 반경은 250cm다.
	constexpr double Half = UTerrainDataLibrary::CellSize * .5;
	constexpr double Lane = 100.0;
	LaneSegments.Reset(Points.Num());
	double Distance = 0;
	int32 Previous = INDEX_NONE;
	for (int32 I = 0; I < Points.Num();)
	{
		const FVector Center = Points[I];
		int32 Next = I + 1;
		while (Next < Points.Num() && Points[Next].Equals(Center, UE_DOUBLE_SMALL_NUMBER)) ++Next;
		const bool bFirst = Previous == INDEX_NONE;
		const bool bLast = Next == Points.Num();
		FVector In = bFirst ? EntryDirection : (Center - Points[Previous]).GetSafeNormal2D();
		FVector Out = bLast ? ExitDirection : (Points[Next] - Center).GetSafeNormal2D();
		if (In.IsNearlyZero()) In = Out.IsNearlyZero() ? FVector::ForwardVector : Out;
		if (Out.IsNearlyZero()) Out = In;
		const FVector Right(-In.Y, In.X, 0);
		const double Turn = FVector::DotProduct(Right, Out);
		const bool bReverse = FVector::DotProduct(In, Out) < -.5;
		const bool bStraight = !bReverse && FMath::Abs(Turn) < .5;
		// 직선 양끝은 기존 셀 중앙을 유지한다. 한 셀 및 건물 앞 회전은 연결점부터 전 구간을 쓴다.
		const double Before = bFirst ? (bStraight && !bLast ? 0. : Half) : .5 * FVector::Dist2D(Center, Points[Previous]);
		const double After = bLast ? (bStraight && !bFirst ? 0. : Half) : .5 * FVector::Dist2D(Center, Points[Next]);
		FFactoryLaneSegment S;
		S.Forward = In;
		S.Start = Center - In * Before + Right * Lane;
		S.Start.Z = bFirst ? Center.Z : (Points[Previous].Z + Center.Z) * .5;
		S.Rise = (bLast ? Center.Z : (Center.Z + Points[Next].Z) * .5) - S.Start.Z;
		if (!bStraight)
		{
			// 부호가 있는 반경을 사용해 양방향 모두 원호의 접선과 진행 방향을 일치시킨다.
			S.Angle = bReverse ? -UE_DOUBLE_PI : FMath::Sign(Turn) * UE_DOUBLE_HALF_PI;
			S.Radius = bReverse ? -Lane : FMath::Sign(Turn) * Half - Lane;
		}
		const double Run = bStraight ? Before + After : S.Radius * S.Angle;
		Distance += FMath::Sqrt(Run * Run + S.Rise * S.Rise);
		S.EndDistance = Distance;
		LaneSegments.Add(S);
		Previous = I;
		I = Next;
	}
}

FTransform FFactoryShipment::GetLaneTransform() const
{
	return GetLaneTransformAt(TraveledDistance);
}

FTransform FFactoryShipment::GetLaneTransformAt(double Distance) const
{
	if (LaneSegments.IsEmpty()) return FTransform::Identity;
	const double D = FMath::Clamp(Distance, 0., GetLaneLength());
	const int32 Index = Algo::LowerBoundBy(LaneSegments, D, &FFactoryLaneSegment::EndDistance);
	const auto& S = LaneSegments[Index];
	const double Begin = Index ? LaneSegments[Index - 1].EndDistance : 0.;
	const double Length = S.EndDistance - Begin;
	const double T = Length > 0 ? (D - Begin) / Length : 0.;
	FVector Location = S.Start;
	FVector Forward = S.Forward;
	if (S.Angle != 0.)
	{
		const FQuat Rotation(FVector::UpVector, S.Angle * T);
		const FVector ToPivot = FVector::CrossProduct(FVector::UpVector, Forward) * S.Radius;
		Location += ToPivot - Rotation.RotateVector(ToPivot);
		Forward = Rotation.RotateVector(Forward);
	}
	else
	{
		Location += Forward * (T * FMath::Sqrt(FMath::Max(0., Length * Length - S.Rise * S.Rise)));
	}
	Location.Z += S.Rise * T;
	return FTransform(Forward.Rotation(), Location);
}

void UFactoryTransportSubsystem::Tick(float DeltaTime)
{
	if (bProcessingShipment || DeltaTime <= 0 || !FMath::IsFinite(DeltaTime)) return;
	TGuardValue<bool> Guard(bProcessingShipment, true);
	TArray<FGuid> Arrivals;
	Traffic->Simulate(Shipments,DeltaTime,Arrivals);
	if (Shipments.IsEmpty()) return;
	RefreshTruckPoses();
	for (auto& Pair : Shipments)
	{
		const auto& Cargo = Pair.Value;
		if (!Cargo.bAwaitingReturn) continue;
		const auto* Terrain = GetWorld()->GetSubsystem<UTerrainWorldSubsystem>();
		if (Terrain && Terrain->IsRegisteredBuilding(Cargo.SourceBuilding) && IsValid(Cargo.SourceBuilding->Inventory)
			&& Cargo.SourceBuilding->Inventory->OutputItems.FindRef(Cargo.ItemId) <= MAX_int32 - Cargo.Quantity)
			Arrivals.Add(Pair.Key);
	}
	for (FGuid Id : Arrivals)
	{
		FFactoryShipment Cargo;
		if (Shipments.RemoveAndCopyValue(Id, Cargo)) FinishShipment(MoveTemp(Cargo));
	}
}

void UFactoryTransportSubsystem::RefreshTruckPoses()
{
	TruckPoses.Reset(Shipments.Num());
	for (const auto& Pair : Shipments)
	{
		const auto& Cargo = Pair.Value;
		if (!Cargo.bAwaitingReturn && Cargo.TraveledDistance < Cargo.GetLaneLength())
			TruckPoses.Add(Cargo.GetLaneTransform());
	}
	if (!TruckPoses.IsEmpty() && !IsValid(TruckRenderer))
	{
		FActorSpawnParameters Params;
		Params.ObjectFlags |= RF_Transient;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		TruckRenderer = GetWorld()->SpawnActor<AFactoryTruckRenderer>(Params);
		if (!TruckRenderer && !bRendererSpawnFailed)
			UE_LOG(LogFactoryGame, Warning, TEXT("Truck renderer spawn failed; shipments continue [World=%s]"), *GetNameSafe(GetWorld()));
		bRendererSpawnFailed = !TruckRenderer;
	}
	if (IsValid(TruckRenderer)) TruckRenderer->UpdateTrucks(TruckMesh, TruckPoses);
}

bool UFactoryTransportSubsystem::CancelShipment(FGuid ShipmentId)
{
	auto* Found = Shipments.Find(ShipmentId);
	if (bProcessingShipment || !Found || Found->bAwaitingReturn)
	{
		UE_LOG(LogFactoryGame,Log,TEXT("CancelShipment rejected [Id=%s]: %s"),*ShipmentId.ToString(),
			bProcessingShipment ? TEXT("Busy") : Found ? TEXT("Already returning") : TEXT("Unknown shipment"));
		return false;
	}
	TGuardValue<bool> Guard(bProcessingShipment,true);
	Traffic->Leave(ShipmentId);
	FFactoryShipment Cargo = Shipments.FindAndRemoveChecked(ShipmentId);
	RefreshTruckPoses();
	UE_LOG(LogFactoryGame,Log,TEXT("Shipment cancelled [Id=%s]"),*ShipmentId.ToString());
	FinishShipment(MoveTemp(Cargo),true);
	return true;
}

void UFactoryTransportSubsystem::FinishShipment(FFactoryShipment Cargo, bool bCancelled)
{
	const auto* Terrain = GetWorld()->GetSubsystem<UTerrainWorldSubsystem>();
	auto* Destination = IsValid(Cargo.DestinationBuilding) ? Cargo.DestinationBuilding->Inventory.Get() : nullptr;
	bool bDelivered = false;
	if (!Cargo.bAwaitingReturn && IsValid(Destination))
	{
		if (!bCancelled && Terrain && Terrain->IsRegisteredBuilding(Cargo.DestinationBuilding))
			bDelivered = Destination->CompleteReservation(Cargo.ReservationId);
		else Destination->CancelReservation(Cargo.ReservationId);
	}
	if (!bDelivered)
	{
		// 목적지가 사라져도 이미 출고된 물품은 보존한다. 반환할 수 없으면 화물을 유지한다.
		auto* Source = IsValid(Cargo.SourceBuilding) ? Cargo.SourceBuilding->Inventory.Get() : nullptr;
		if (!IsValid(Source) || !Terrain || !Terrain->IsRegisteredBuilding(Cargo.SourceBuilding)
			|| Source->OutputItems.FindRef(Cargo.ItemId) > MAX_int32 - Cargo.Quantity)
		{
			Cargo.bAwaitingReturn = true;
			Shipments.Add(Cargo.ShipmentId, Cargo);
			UE_LOG(LogFactoryGame, Warning, TEXT("Shipment retained: delivery and return unavailable [Id=%s]"), *Cargo.ShipmentId.ToString());
			return;
		}
		Cargo.bAwaitingReturn = false;
		Source->OutputItems.FindOrAdd(Cargo.ItemId) += Cargo.Quantity;
		if (!bCancelled)
			UE_LOG(LogFactoryGame, Warning, TEXT("Shipment returned: destination or reservation unavailable [Id=%s]"), *Cargo.ShipmentId.ToString());
		Source->OnInventoryChanged.Broadcast({ { EFactoryInventorySlot::Output, Cargo.ItemId } });
	}
	UE_LOG(LogFactoryGame, Verbose, TEXT("Shipment finished [Id=%s Delivered=%d]"), *Cargo.ShipmentId.ToString(), bDelivered);
	OnShipmentFinished.Broadcast(Cargo, bDelivered);
}

bool UFactoryTransportSubsystem::Reject(const TCHAR* Operation, const FFactoryTransportRoute& Route, const FText& Reason) const
{
	UE_LOG(LogFactoryGame, Log, TEXT("%s rejected [Id=%s Source=%s Item=%s Destination=%s]: %s"), Operation,
		*Route.RouteId.ToString(), *GetPathNameSafe(Route.SourceBuilding), *Route.ItemId.ToString(),
		*GetPathNameSafe(Route.DestinationBuilding), *Reason.ToString());
	return false;
}

EFactoryTransportRouteStatus UFactoryTransportSubsystem::Evaluate(const FFactoryTransportRoute& Route, TConstArrayView<FIntPoint>& OutPath, FText& OutReason) const
{
	OutPath = {}; OutReason = FText::GetEmpty();
	const auto* Terrain = GetWorld()->GetSubsystem<UTerrainWorldSubsystem>();
	if (!Terrain || !Terrain->IsRegisteredBuilding(Route.SourceBuilding) || !Terrain->IsRegisteredBuilding(Route.DestinationBuilding)
		|| Route.SourceBuilding == Route.DestinationBuilding || Route.ItemId.IsNone())
	{
		OutReason = NSLOCTEXT("FactoryTransport", "InvalidEndpoint", "Invalid or unregistered building, identical endpoints, or empty item ID.");
		return EFactoryTransportRouteStatus::InvalidEndpoint;
	}
	const auto* Production = Route.DestinationBuilding->FindComponentByClass<UFactoryProductionComponent>();
	if (!Production || !Production->UsesInputItem(Route.ItemId))
	{
		OutReason = NSLOCTEXT("FactoryTransport", "NotAccepted", "Destination recipe does not consume this item.");
		return EFactoryTransportRouteStatus::InvalidEndpoint;
	}
	OutPath = Terrain->GetTransportRoadPath(Route.SourceBuilding, Route.DestinationBuilding);
	if (OutPath.IsEmpty())
	{
		OutReason = NSLOCTEXT("FactoryTransport", "NoPath", "No road path connects the source exit to the destination entrance.");
		return EFactoryTransportRouteStatus::NoPath;
	}
	return EFactoryTransportRouteStatus::Ready;
}

bool UFactoryTransportSubsystem::ValidateRequest(const FFactoryTransportRoute& Route, FGuid IgnoredId, TArray<FIntPoint>& OutPath, FText& OutReason) const
{
	TConstArrayView<FIntPoint> Path;
	if (Evaluate(Route, Path, OutReason) != EFactoryTransportRouteStatus::Ready) return false;
	OutPath.Reset();
	OutPath.Append(Path);
	const auto* Inventory = Route.SourceBuilding->FindComponentByClass<UFactoryInventoryComponent>();
	if (!Inventory || Inventory->GetQuantity(EFactoryInventorySlot::Output, Route.ItemId) <= 0)
	{
		OutReason = NSLOCTEXT("FactoryTransport", "NoStock", "Source output no longer contains this item."); return false;
	}
	for (const auto& Pair : Routes)
	{
		const auto& Other = Pair.Value;
		if (Pair.Key != IgnoredId && Other.SourceBuilding == Route.SourceBuilding && Other.ItemId == Route.ItemId
			&& Other.DestinationBuilding == Route.DestinationBuilding)
		{
			OutReason = NSLOCTEXT("FactoryTransport", "Duplicate", "This source, item and destination are already registered."); return false;
		}
	}
	return true;
}

bool UFactoryTransportSubsystem::TryRegisterRoute(AFactoryBuildingBase* SourceBuilding, FName ItemId, AFactoryBuildingBase* DestinationBuilding,
	FFactoryTransportRoute& OutRoute, FText& OutFailureReason)
{
	OutRoute = FFactoryTransportRoute(); OutFailureReason = FText::GetEmpty();
	FFactoryTransportRoute Route;
	Route.SourceBuilding = SourceBuilding; Route.ItemId = ItemId; Route.DestinationBuilding = DestinationBuilding;
	TArray<FIntPoint> Path;
	if (!ValidateRequest(Route, FGuid(), Path, OutFailureReason)) return Reject(TEXT("TryRegisterRoute"), Route, OutFailureReason);
	Route.RouteId = FGuid::NewGuid(); Route.Status = EFactoryTransportRouteStatus::Ready;
	Routes.Add(Route.RouteId, Route); Paths.Add(Route.RouteId, MoveTemp(Path)); OutRoute = Route;
	SourceBuilding->TransportSourceRouteIds.AddUnique(Route.RouteId);
	DestinationBuilding->TransportDestinationRouteIds.AddUnique(Route.RouteId);
	if (!GetWorld()->GetTimerManager().IsTimerActive(RefreshTimer))
		GetWorld()->GetTimerManager().SetTimer(RefreshTimer, this, &UFactoryTransportSubsystem::RefreshRoutes, 0.5f, true);
	UE_LOG(LogFactoryGame, Log, TEXT("Transport route registered [Id=%s]"), *Route.RouteId.ToString());
	OnRoutesChanged.Broadcast(SourceBuilding);
	return true;
}

bool UFactoryTransportSubsystem::TryUpdateRoute(FGuid RouteId, FName ItemId, AFactoryBuildingBase* DestinationBuilding,
	FFactoryTransportRoute& OutRoute, FText& OutFailureReason)
{
	OutRoute = FFactoryTransportRoute(); OutFailureReason = FText::GetEmpty();
	const auto* Existing = Routes.Find(RouteId);
	if (!Existing)
	{
		OutFailureReason = NSLOCTEXT("FactoryTransport", "MissingRoute", "Route ID was not found.");
		FFactoryTransportRoute Missing; Missing.RouteId = RouteId; return Reject(TEXT("TryUpdateRoute"), Missing, OutFailureReason);
	}
	FFactoryTransportRoute Route = *Existing; Route.ItemId = ItemId; Route.DestinationBuilding = DestinationBuilding;
	TArray<FIntPoint> Path;
	if (!ValidateRequest(Route, RouteId, Path, OutFailureReason)) return Reject(TEXT("TryUpdateRoute"), Route, OutFailureReason);
	// 검증이 끝난 뒤 이전 목적지에서 제거하여 실패한 수정은 양쪽 목록을 그대로 유지한다.
	AFactoryBuildingBase* PreviousDestination = Existing->DestinationBuilding;
	if (IsValid(PreviousDestination)) PreviousDestination->TransportDestinationRouteIds.Remove(RouteId);
	DestinationBuilding->TransportDestinationRouteIds.AddUnique(RouteId);
	Route.Status = EFactoryTransportRouteStatus::Ready;
	Traffic->ForgetDeparture(RouteId);
	Routes.Add(RouteId, Route); Paths.Add(RouteId, MoveTemp(Path)); OutRoute = Route;
	UE_LOG(LogFactoryGame, Log, TEXT("Transport route updated [Id=%s]"), *RouteId.ToString());
	OnRoutesChanged.Broadcast(Route.SourceBuilding);
	return true;
}

bool UFactoryTransportSubsystem::RemoveRoute(FGuid RouteId, FText& OutFailureReason)
{
	OutFailureReason = FText::GetEmpty();
	const auto* Existing = Routes.Find(RouteId);
	if (!Existing)
	{
		OutFailureReason = NSLOCTEXT("FactoryTransport", "MissingRoute", "Route ID was not found.");
		FFactoryTransportRoute Missing; Missing.RouteId = RouteId; return Reject(TEXT("RemoveRoute"), Missing, OutFailureReason);
	}
	AFactoryBuildingBase* Source = Existing->SourceBuilding;
	AFactoryBuildingBase* Destination = Existing->DestinationBuilding;
	Traffic->ForgetDeparture(RouteId);
	Routes.Remove(RouteId); Paths.Remove(RouteId);
	if (IsValid(Source)) Source->TransportSourceRouteIds.Remove(RouteId);
	if (IsValid(Destination)) Destination->TransportDestinationRouteIds.Remove(RouteId);
	if (Routes.IsEmpty()) GetWorld()->GetTimerManager().ClearTimer(RefreshTimer);
	UE_LOG(LogFactoryGame, Log, TEXT("Transport route removed [Id=%s]"), *RouteId.ToString());
	OnRoutesChanged.Broadcast(IsValid(Source) ? Source : nullptr);
	return true;
}

void UFactoryTransportSubsystem::RefreshRoutes()
{
	if (bRefreshing) return;
	TGuardValue<bool> Guard(bRefreshing, true);
	TSet<AFactoryBuildingBase*> ChangedSources;
	for (auto& Pair : Routes)
	{
		TConstArrayView<FIntPoint> Path; FText Reason;
		const auto Status = Evaluate(Pair.Value, Path, Reason);
		if (Status != Pair.Value.Status || Path != Paths.FindChecked(Pair.Key))
		{
			Traffic->ForgetDeparture(Pair.Key);
			Pair.Value.Status = Status;
			auto& SavedPath = Paths.FindChecked(Pair.Key);
			SavedPath.Reset();
			SavedPath.Append(Path);
			ChangedSources.Add(IsValid(Pair.Value.SourceBuilding) ? Pair.Value.SourceBuilding.Get() : nullptr);
			UE_LOG(LogFactoryGame, Log, TEXT("Transport route refreshed [Id=%s Status=%d]: %s"), *Pair.Key.ToString(), int32(Status), *Reason.ToString());
		}
	}
	// 원본 순회를 끝낸 뒤 알리므로 UI 콜백에서 조회·삭제해도 안전하다.
	for (auto* Source : ChangedSources) OnRoutesChanged.Broadcast(Source);
}

TArray<FFactoryTransportRoute> UFactoryTransportSubsystem::GetRoutesForSource(AFactoryBuildingBase* SourceBuilding)
{
	RefreshRoutes();
	TArray<FFactoryTransportRoute> Result;
	if (!IsValid(SourceBuilding))
	{
		UE_LOG(LogFactoryGame, Log, TEXT("GetRoutesForSource rejected: invalid source.")); return Result;
	}
	for (const auto& Pair : Routes) if (Pair.Value.SourceBuilding == SourceBuilding) Result.Add(Pair.Value);
	Result.Sort([](const FFactoryTransportRoute& A, const FFactoryTransportRoute& B) { return A.RouteId.ToString() < B.RouteId.ToString(); });
	return Result;
}

bool UFactoryTransportSubsystem::GetRoute(FGuid RouteId, FFactoryTransportRoute& OutRoute)
{
	RefreshRoutes(); OutRoute = FFactoryTransportRoute();
	if (const auto* Route = Routes.Find(RouteId)) { OutRoute = *Route; return true; }
	UE_LOG(LogFactoryGame, Log, TEXT("GetRoute rejected: unknown route [Id=%s]"), *RouteId.ToString()); return false;
}

bool UFactoryTransportSubsystem::GetRoutePath(FGuid RouteId, TArray<FIntPoint>& OutRoadCells)
{
	OutRoadCells.Reset(); FFactoryTransportRoute Route;
	if (!GetRoute(RouteId, Route)) return false;
	if (Route.Status != EFactoryTransportRouteStatus::Ready)
	{
		UE_LOG(LogFactoryGame, Verbose, TEXT("GetRoutePath unavailable [Id=%s Status=%d]"), *RouteId.ToString(), int32(Route.Status)); return false;
	}
	OutRoadCells = Paths.FindRef(RouteId); return true;
}
