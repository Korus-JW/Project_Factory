#include "Transport/FactoryTransportSubsystem.h"
#include "Transport/FactoryTruckRenderer.h"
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

bool UFactoryTransportSubsystem::TryDispatchShipment(FGuid RouteId, FFactoryShipment& OutShipment,
	FText& OutFailureReason)
{
	OutShipment = FFactoryShipment();
	OutFailureReason = FText::GetEmpty();
	auto Fail = [&](const FText& Reason)
	{
		OutFailureReason = Reason;
		UE_LOG(LogFactoryGame, Verbose, TEXT("TryDispatchShipment skipped [Route=%s Capacity=%d Speed=%g]: %s"),
			*RouteId.ToString(), TruckCapacity, TruckSpeed, *Reason.ToString());
		return false;
	};
	if (bProcessingShipment) return Fail(INVTEXT("Shipment processing already in progress."));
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
	if (!Destination->ReserveIncomingInternal(Route.ItemId, FMath::Min(Stock, TruckCapacity), Cargo.ReservationId, Cargo.Quantity))
	{
		OutFailureReason = INVTEXT("No available input space.");
		return false;
	}
	// 예약부터 출고 및 등록까지 외부 이벤트 없이 처리해 중간에 재고가 바뀌지 않도록 한다.
	int32& Remaining = Source->OutputItems.FindChecked(Route.ItemId);
	Remaining -= Cargo.Quantity;
	if (!Remaining) Source->OutputItems.Remove(Route.ItemId);
	Cargo.ShipmentId = FGuid::NewGuid();
	Cargo.RouteId = RouteId;
	Cargo.SourceBuilding = Route.SourceBuilding;
	Cargo.DestinationBuilding = Route.DestinationBuilding;
	Cargo.ItemId = Route.ItemId;
	Cargo.Path.Append(Path);
	Cargo.MoveSpeed = TruckSpeed;
	PrepareTravelPoints(Cargo);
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
	TruckMesh = Mesh;
	UE_LOG(LogFactoryGame, Log, TEXT("Truck mesh set [Mesh=%s]"), *GetNameSafe(Mesh));
}

void UFactoryTransportSubsystem::PrepareTravelPoints(FFactoryShipment& Cargo)
{
	const auto* Terrain = GetWorld()->GetSubsystem<UTerrainWorldSubsystem>();
	for (const auto& Cell : Cargo.Path)
	{
		const auto* Road = Terrain->GetRoadNetworkAtCell(Cell);
		Cargo.TravelPoints.Add(Terrain->GridToWorld(Cell, true, IsValid(Road) ? Road->SurfaceZ : 0.f));
	}
	// 같은 도로 셀을 공유하면 셀 양쪽의 실제 건물 경계 사이로 이동한다.
	if (Cargo.Path.Num() == 1)
	{
		const FVector Center = Cargo.TravelPoints[0];
		FVector Start = Center, End = Center;
		for (const FIntPoint Offset : { FIntPoint(1,0), FIntPoint(-1,0), FIntPoint(0,1), FIntPoint(0,-1) })
		{
			const auto* Building = Terrain->GetBuildingAtCell(Cargo.Path[0] + Offset);
			const FVector Edge = Center + FVector(Offset.X, Offset.Y, 0) * (UTerrainDataLibrary::CellSize * .5);
			if (Building == Cargo.SourceBuilding) Start = Edge;
			if (Building == Cargo.DestinationBuilding) End = Edge;
		}
		Cargo.TravelPoints = { Start, End };
	}
}

bool UFactoryTransportSubsystem::GetShipmentTransform(FGuid ShipmentId, FTransform& OutTransform) const
{
	OutTransform = FTransform::Identity;
	const auto* Cargo = Shipments.Find(ShipmentId);
	if (!Cargo || Cargo->TravelPoints.Num() < 2)
	{
		UE_LOG(LogFactoryGame, Verbose, TEXT("GetShipmentTransform unavailable [Id=%s]"), *ShipmentId.ToString());
		return false;
	}
	const auto& Points = Cargo->TravelPoints;
	const int32 Last = Points.Num() - 1;
	const double Position = double(Cargo->Progress) * Last;
	const int32 Index = FMath::Clamp(int32(Position), 0, FMath::Max(0, Last - 1));
	// 코너 앞뒤 1/4 셀 범위에서 이차 곡선의 접선으로 회전한다.
	const int32 Corner = FMath::RoundToInt(Position);
	if (Corner > 0 && Corner < Last && FMath::Abs(Position - Corner) < .25)
	{
		const FVector Center = Points[Corner];
		const double T = (Position - Corner + .25) * 2;
		const FVector P = FMath::Lerp(FMath::Lerp(Center, Points[Corner-1], .25), Center, T);
		const FVector Q = FMath::Lerp(Center, FMath::Lerp(Center, Points[Corner+1], .25), T);
		OutTransform = FTransform((Q - P).Rotation(), FMath::Lerp(P, Q, T));
		return true;
	}
	const FVector A = Points[Index];
	const FVector B = Points[Index + 1];
	OutTransform = FTransform((B - A).Rotation(), FMath::Lerp(A, B, Position - Index));
	return true;
}

void UFactoryTransportSubsystem::Tick(float DeltaTime)
{
	if (Shipments.IsEmpty() || bProcessingShipment || DeltaTime <= 0 || !FMath::IsFinite(DeltaTime)) return;
	TGuardValue<bool> Guard(bProcessingShipment, true);
	TArray<FGuid> Arrivals;
	TruckPoses.Reset(Shipments.Num());
	for (auto& Pair : Shipments)
	{
		auto& Cargo = Pair.Value;
		if (Cargo.bAwaitingReturn)
		{
			const auto* Terrain = GetWorld()->GetSubsystem<UTerrainWorldSubsystem>();
			if (Terrain && Terrain->IsRegisteredBuilding(Cargo.SourceBuilding) && IsValid(Cargo.SourceBuilding->Inventory)
				&& Cargo.SourceBuilding->Inventory->OutputItems.FindRef(Cargo.ItemId) <= MAX_int32 - Cargo.Quantity)
				Arrivals.Add(Pair.Key);
			continue;
		}
		// 입구와 출구가 같은 도로 셀을 공유해도 한 셀의 운송 시간을 적용한다.
		const double Distance = double(FMath::Max(1, Cargo.Path.Num() - 1)) * UTerrainDataLibrary::CellSize;
		Cargo.Elapsed += DeltaTime;
		Cargo.Progress = float(FMath::Min(1.0, Cargo.Elapsed * Cargo.MoveSpeed / Distance));
		if (Cargo.Progress >= 1) Arrivals.Add(Pair.Key);
		else
		{
			FTransform Pose;
			if (GetShipmentTransform(Pair.Key, Pose)) TruckPoses.Add(Pose);
		}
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
	for (FGuid Id : Arrivals)
	{
		FFactoryShipment Cargo;
		if (Shipments.RemoveAndCopyValue(Id, Cargo)) FinishShipment(MoveTemp(Cargo));
	}
}

void UFactoryTransportSubsystem::FinishShipment(FFactoryShipment Cargo)
{
	const auto* Terrain = GetWorld()->GetSubsystem<UTerrainWorldSubsystem>();
	auto* Destination = IsValid(Cargo.DestinationBuilding) ? Cargo.DestinationBuilding->Inventory.Get() : nullptr;
	bool bDelivered = false;
	if (!Cargo.bAwaitingReturn && IsValid(Destination))
	{
		if (Terrain && Terrain->IsRegisteredBuilding(Cargo.DestinationBuilding))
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
