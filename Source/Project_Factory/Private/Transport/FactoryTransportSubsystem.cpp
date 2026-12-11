#include "Transport/FactoryTransportSubsystem.h"
#include "Buildings/FactoryBuildingBase.h"
#include "Inventory/FactoryInventoryComponent.h"
#include "Production/FactoryProductionComponent.h"
#include "Terrain/TerrainWorldSubsystem.h"
#include "FactoryGameLog.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "TimerManager.h"
#include "Algo/Reverse.h"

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
	if (GetWorld()) GetWorld()->GetTimerManager().ClearTimer(RefreshTimer);
	for (const auto& Pair : Routes)
	{
		if (IsValid(Pair.Value.SourceBuilding)) Pair.Value.SourceBuilding->TransportSourceRouteIds.Remove(Pair.Key);
		if (IsValid(Pair.Value.DestinationBuilding)) Pair.Value.DestinationBuilding->TransportDestinationRouteIds.Remove(Pair.Key);
	}
	Routes.Reset(); Paths.Reset();
	Super::Deinitialize();
}

bool UFactoryTransportSubsystem::Reject(const TCHAR* Operation, const FFactoryTransportRoute& Route, const FText& Reason) const
{
	UE_LOG(LogFactoryGame, Log, TEXT("%s rejected [Id=%s Source=%s Item=%s Destination=%s]: %s"), Operation,
		*Route.RouteId.ToString(), *GetPathNameSafe(Route.SourceBuilding), *Route.ItemId.ToString(),
		*GetPathNameSafe(Route.DestinationBuilding), *Reason.ToString());
	return false;
}

EFactoryTransportRouteStatus UFactoryTransportSubsystem::Evaluate(const FFactoryTransportRoute& Route, TArray<FIntPoint>& OutPath, FText& OutReason) const
{
	OutPath.Reset(); OutReason = FText::GetEmpty();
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
	TMap<FIntPoint, FIntPoint> Parents;
	Terrain->BuildTransportRoadTree(Route.SourceBuilding, Parents);
	// 여러 입구 중 셀 개수가 가장 적은 경로를 선택한다.
	for (const auto& Entrance : Terrain->GetRegisteredBuildingRoadPorts(Route.DestinationBuilding, true))
	{
		if (!Parents.Contains(Entrance)) continue;
		TArray<FIntPoint> Path;
		FIntPoint Cell = Entrance;
		while (true)
		{
			Path.Add(Cell);
			const FIntPoint Parent = Parents.FindChecked(Cell);
			if (Parent == Cell) break;
			Cell = Parent;
		}
		Algo::Reverse(Path);
		if (OutPath.IsEmpty() || Path.Num() < OutPath.Num()) OutPath = MoveTemp(Path);
	}
	if (OutPath.IsEmpty())
	{
		OutReason = NSLOCTEXT("FactoryTransport", "NoPath", "No road path connects the source exit to the destination entrance.");
		return EFactoryTransportRouteStatus::NoPath;
	}
	return EFactoryTransportRouteStatus::Ready;
}

bool UFactoryTransportSubsystem::ValidateRequest(const FFactoryTransportRoute& Route, FGuid IgnoredId, TArray<FIntPoint>& OutPath, FText& OutReason) const
{
	if (Evaluate(Route, OutPath, OutReason) != EFactoryTransportRouteStatus::Ready) return false;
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
		TArray<FIntPoint> Path; FText Reason;
		const auto Status = Evaluate(Pair.Value, Path, Reason);
		if (Status != Pair.Value.Status || Path != Paths.FindRef(Pair.Key))
		{
			Pair.Value.Status = Status; Paths.Add(Pair.Key, MoveTemp(Path));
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
