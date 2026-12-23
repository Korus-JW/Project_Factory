#include "Transport/FactoryRoadTraffic.h"
#include "Transport/FactoryTransportSubsystem.h"
#include "Terrain/TerrainDataLibrary.h"
#include "Terrain/TerrainWorldSubsystem.h"
#include "Roads/RoadNetworkActor.h"
#include "Algo/BinarySearch.h"
#include "FactoryGameLog.h"

namespace
{
	constexpr double CellWidth = UTerrainDataLibrary::CellSize;
	constexpr double HalfCell = CellWidth * .5;

	// 셀 경계를 포함하는 박스도 양쪽 버킷에 등록한다.
	int32 TrafficBin(double Coordinate)
	{
		return int32(FMath::Clamp(FMath::FloorToDouble(Coordinate / CellWidth), double(MIN_int32), double(MAX_int32)));
	}
}

void FFactoryRoadTraffic::Plan(const FFactoryShipment& Cargo, double End, FClaim& Claim) const
{
	const FVehicle& Vehicle = Vehicles.FindChecked(Cargo.ShipmentId);
	auto Add = [&Claim](const FVector& Center, const FVector& Axis, double Along, double Across)
	{
		const FVector2D P(Center.X, Center.Y);
		const FVector2D H(FMath::Abs(Axis.X)*Along + FMath::Abs(Axis.Y)*Across,
			FMath::Abs(Axis.Y)*Along + FMath::Abs(Axis.X)*Across);
		const FBox2D Box(P-H,P+H);
		for (int64 X=TrafficBin(Box.Min.X); X<=TrafficBin(Box.Max.X); ++X)
			for (int64 Y=TrafficBin(Box.Min.Y); Y<=TrafficBin(Box.Max.Y); ++Y)
				Claim.Bins.FindOrAdd(FIntPoint(int32(X),int32(Y))).Add(Box);
	};
	const auto& Segments = Cargo.LaneSegments;
	const double Start = Cargo.TraveledDistance;
	const int32 First = Algo::LowerBoundBy(Segments,Start,&FFactoryLaneSegment::EndDistance);
	for (int32 I=First; I<Segments.Num(); ++I)
	{
		const auto& S = Segments[I];
		const double Begin = I ? Segments[I-1].EndDistance : 0.;
		const FVector F = S.Forward;
		const FVector Right(-F.Y,F.X,0);
		const FVector Center((Cargo.Path[I].X+.5)*CellWidth,(Cargo.Path[I].Y+.5)*CellWidth,0);
		if (Vehicle.Junctions.Contains(I))
			Add(Center,FVector::ForwardVector,HalfCell-.01,HalfCell-.01);
		if (S.Angle == 0.)
		{
			const FVector A = Cargo.GetLaneTransformAt(FMath::Max(Begin,Start)).GetLocation();
			const FVector B = Cargo.GetLaneTransformAt(FMath::Min(S.EndDistance,End)).GetLocation();
			// 직선에서는 범퍼 앞뒤로 25cm씩, 양옆으로 2cm씩 여유를 둔다.
			Add((A+B)*.5,F,FVector::Dist2D(A,B)*.5+Extent.X+25.,Extent.Y+2.);
		}
		else
		{
			// 회전 셀 내부는 단독 점유한다. 경계 밖으로 나가는 앞뒤 모서리는
			// 피벗을 기준으로 회전하는 차체의 최대 반경까지 두 연결 도로에 포함한다.
			const double R = FMath::Abs(S.Radius);
			const double L = Extent.X+2., W = Extent.Y+2.;
			if (R <= W || FMath::Abs(S.Angle) > UE_DOUBLE_HALF_PI+.001)
			{
				const double H = HalfCell + FMath::Sqrt(L*L+W*W);
				Add(Center,FVector::ForwardVector,H,H);
			}
			else
			{
				const double Sign = FMath::Sign(S.Radius);
				const FVector Out = Right*Sign;
				const FVector Pivot = S.Start + Right*S.Radius;
				const double Inner = R-W;
				const double Outer = FMath::Sqrt((R+W)*(R+W)+L*L);
				const double Mid = (Inner+Outer)*.5;
				Add(Pivot-Out*Mid-F*(L*.5),F,L*.5,(Outer-Inner)*.5);
				Add(Pivot+F*Mid+Out*(L*.5),Out,L*.5,(Outer-Inner)*.5);
			}
		}
		if (End <= S.EndDistance) break;
	}
}

bool FFactoryRoadTraffic::CanHold(FGuid Id, const FClaim& Claim) const
{
	for (const auto& Bin : Claim.Bins)
	{
		const auto* Owners = Grid.Find(Bin.Key);
		if (!Owners) continue;
		for (FGuid Other : *Owners)
		{
			if (Other == Id) continue;
			const auto& Occupied = Vehicles.FindChecked(Other).Held.Bins.FindChecked(Bin.Key);
			for (const auto& A : Bin.Value)
				for (const auto& B : Occupied)
					if (A.Intersect(B)) return false;
		}
	}
	return true;
}

void FFactoryRoadTraffic::Replace(FGuid Id, FClaim Next)
{
	auto& Held = Vehicles.FindChecked(Id).Held;
	for (const auto& Bin : Held.Bins)
	{
		auto& Owners = Grid.FindChecked(Bin.Key);
		Owners.RemoveSingleSwap(Id);
		if (Owners.IsEmpty()) Grid.Remove(Bin.Key);
	}
	Held = MoveTemp(Next);
	for (const auto& Bin : Held.Bins) Grid.FindOrAdd(Bin.Key).Add(Id);
}

void FFactoryRoadTraffic::Leave(FGuid Id)
{
	if (!Vehicles.Contains(Id)) return;
	Replace(Id,{});
	Queue.RemoveSingle(Id);
	Vehicles.Remove(Id);
}

void FFactoryRoadTraffic::ForgetDeparture(FGuid Route)
{
	Departures.RemoveAll([Route](const FDeparture& D){ return D.Route == Route; });
}

bool FFactoryRoadTraffic::Fits(const FVector2D& Size) const
{
	return Vehicles.IsEmpty() || (Size.X <= Extent.X && Size.Y <= Extent.Y);
}

bool FFactoryRoadTraffic::EarlierDeparture(uint64 Ticket, const FClaim& Claim) const
{
	// 건물 재시도와 도로 진입을 한 순번으로 비교한다. 기존 차량이 먼저 빠져야
	// 출발할 수 있는 요청은 우선권을 행사하지 않아 서로 기다리지 않는다.
	for (const auto& Earlier : Departures)
	{
		if (Earlier.Ticket >= Ticket) break;
		for (const auto& Bin : Claim.Bins)
		{
			const auto* Other = Earlier.Area.Bins.Find(Bin.Key);
			if (!Other) continue;
			const bool bOverlap = Bin.Value.ContainsByPredicate([Other](const FBox2D& A)
			{
				return Other->ContainsByPredicate([&A](const FBox2D& B){ return A.Intersect(B); });
			});
			if (bOverlap)
			{
				if (CanHold(FGuid(),Earlier.Area)) return true;
				break;
			}
		}
	}
	return false;
}

bool FFactoryRoadTraffic::Enter(const FFactoryShipment& Cargo, const UTerrainWorldSubsystem& Terrain, const FVector2D& Size)
{
	if (Vehicles.IsEmpty()) Extent = Size;
	const FGuid Id = Cargo.ShipmentId;
	auto& Vehicle = Vehicles.Add(Id);
	bool bReserveThrough = Cargo.Path.Num() == 1;
	for (int32 I=0; I<Cargo.Path.Num(); ++I)
	{
		const auto& S = Cargo.LaneSegments[I];
		const auto* Owner = Terrain.GetRoadNetworkAtCell(Cargo.Path[I]);
		FRoadCellData Road;
		const bool bJunction = S.Angle != 0. || !Owner || !Owner->GetRoad(Cargo.Path[I],Road)
			|| FMath::CountBits(uint32(Road.ConnectionMask | Road.BuildingConnectionMask)) >= 3;
		if (bJunction)
		{
			Vehicle.Junctions.Add(I);
			if (I==0) bReserveThrough = true;
		}
		else if (I>0 && I+1<Cargo.Path.Num())
		{
			Vehicle.Stops.Add((S.EndDistance+Cargo.LaneSegments[I-1].EndDistance)*.5);
		}
	}
	Vehicle.Stops.Add(Cargo.GetLaneLength());
	// 교차로에서 출발하면 첫 정차 지점까지 확보되지 않는 한 출고 자체를 보류한다.
	FClaim Claim;
	Plan(Cargo,bReserveThrough ? Vehicle.Stops[0] : 0.,Claim);
	// 건물의 1초 재시도 사이에도 발차 순서를 유지한다. 재고 예약이나 물리 점유는 하지 않는다.
	auto* Request = Departures.FindByPredicate([&](const FDeparture& D){ return D.Route == Cargo.RouteId; });
	Vehicle.Ticket = Request ? Request->Ticket : NextTicket++;
	if (!CanHold(Id,Claim) || EarlierDeparture(Vehicle.Ticket,Claim))
	{
		if (!Request) Request = &Departures.AddDefaulted_GetRef();
		Request->Route = Cargo.RouteId;
		Request->Ticket = Vehicle.Ticket;
		Request->Expiry = Clock+1.5;
		Request->Area = MoveTemp(Claim);
		Vehicles.Remove(Id);
		return false;
	}
	ForgetDeparture(Cargo.RouteId);
	Replace(Id,MoveTemp(Claim));
	Vehicle.bMoving = bReserveThrough;
	if (!bReserveThrough) Queue.Add(Id);
	return true;
}

void FFactoryRoadTraffic::Grant(TMap<FGuid, FFactoryShipment>& Cargoes)
{
	// 먼저 대기한 순서를 보존하고, 출구가 막힌 요청은 다른 방향을 가로막지 않는다.
	Queue.RemoveAll([&](FGuid Id)
	{
		auto& Cargo = Cargoes.FindChecked(Id);
		if (Cargo.bPaused) return false;
		auto& V = Vehicles.FindChecked(Id);
		if (V.Requested.Bins.IsEmpty()) Plan(Cargo,V.Stops[V.Next],V.Requested);
		const bool bBlocked = !CanHold(Id,V.Requested) || EarlierDeparture(V.Ticket,V.Requested);
		if (bBlocked != Cargo.bWaitingForTraffic)
			UE_LOG(LogFactoryGame,Verbose,TEXT("Traffic state changed [Shipment=%s Waiting=%d]"),*Id.ToString(),bBlocked);
		Cargo.bWaitingForTraffic = bBlocked;
		if (bBlocked) return false;
		Replace(Id,MoveTemp(V.Requested));
		V.bMoving = true;
		return true;
	});
}

void FFactoryRoadTraffic::Simulate(TMap<FGuid, FFactoryShipment>& Cargoes, double Seconds, TArray<FGuid>& Arrivals)
{
	Clock += Seconds;
	Departures.RemoveAll([this](const FDeparture& D){ return Clock >= D.Expiry; });
	// 다음 점유 해제 시각까지만 함께 전진한다. 큰 프레임에서도 중간 구간을 건너뛰지 않는다.
	while (Seconds > 0 && !Vehicles.IsEmpty())
	{
		Grant(Cargoes);
		double Step = Seconds;
		bool bMoving = false;
		for (const auto& Pair : Vehicles)
		{
			const auto& V = Pair.Value;
			const auto& C = Cargoes.FindChecked(Pair.Key);
			if (!V.bMoving || C.bPaused || C.MoveSpeed <= 0) continue;
			bMoving = true;
			Step = FMath::Min(Step,(V.Stops[V.Next]-C.TraveledDistance)/C.MoveSpeed);
		}
		if (!bMoving)
		{
			if (!bReportedStall && !Queue.IsEmpty() && Departures.IsEmpty() &&
				!Queue.ContainsByPredicate([&](FGuid Id){ return Cargoes.FindChecked(Id).bPaused; })
				&& Queue.Num() == Vehicles.Num())
			{
				UE_LOG(LogFactoryGame,Warning,TEXT("Traffic stalled: no reachable exit [Waiting=%d Oldest=%s]"),
					Queue.Num(),*Queue[0].ToString());
				bReportedStall = true;
			}
			break;
		}
		bReportedStall = false;
		TArray<FGuid> Done;
		for (auto& Pair : Vehicles)
		{
			auto& V = Pair.Value;
			auto& C = Cargoes.FindChecked(Pair.Key);
			if (!V.bMoving || C.bPaused || C.MoveSpeed <= 0) continue;
			const double Limit = V.Stops[V.Next];
			const double Remaining = Limit-C.TraveledDistance;
			C.Advance(Step,C.GetLaneLength(),Remaining);
			if (Step < Remaining/C.MoveSpeed && C.TraveledDistance < Limit) continue;
			C.TraveledDistance = Limit;
			C.Progress = float(Limit/C.GetLaneLength());
			if (++V.Next == V.Stops.Num())
			{
				Done.Add(Pair.Key);
				continue;
			}
			FClaim Stationary;
			Plan(C,Limit,Stationary);
			Replace(Pair.Key,MoveTemp(Stationary));
			V.bMoving = false;
			V.Ticket = NextTicket++;
			Queue.Add(Pair.Key);
		}
		for (FGuid Id : Done) Leave(Id);
		Arrivals.Append(Done);
		Seconds -= Step;
	}
	// 프레임 끝에서 해제된 구간도 다음 발송보다 기존 대기 차량에 먼저 양보한다.
	if (Seconds <= 0 && !Queue.IsEmpty()) Grant(Cargoes);
}

