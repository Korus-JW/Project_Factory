#pragma once

#include "CoreMinimal.h"

struct FFactoryShipment;
class UTerrainWorldSubsystem;

// 정차 가능한 직선 중심 사이의 차체 이동 영역을 통째로 확보한다.
// 화물과 예약의 수명은 운송 서브시스템이 소유한다.
class FFactoryRoadTraffic
{
public:
	bool Enter(const FFactoryShipment& Cargo, const UTerrainWorldSubsystem& Terrain, const FVector2D& Size);
	void Leave(FGuid Id);
	void ForgetDeparture(FGuid Route);
	bool Fits(const FVector2D& Size) const;
	void Simulate(TMap<FGuid, FFactoryShipment>& Cargoes, double Seconds, TArray<FGuid>& Arrivals);

private:
	struct FClaim
	{
		TMap<FIntPoint, TArray<FBox2D>> Bins;
	};
	struct FVehicle
	{
		TArray<double> Stops;
		TSet<int32> Junctions;
		int32 Next = 0;
		bool bMoving = false;
		uint64 Ticket = 0;
		FClaim Held;
		FClaim Requested;
	};
	struct FDeparture
	{
		FGuid Route;
		uint64 Ticket = 0;
		double Expiry;
		FClaim Area;
	};
	TArray<FDeparture> Departures;
	double Clock = 0.;
	uint64 NextTicket = 1;
	bool bReportedStall = false;
	TMap<FGuid, FVehicle> Vehicles;
	TMap<FIntPoint, TArray<FGuid>> Grid;
	TArray<FGuid> Queue;
	FVector2D Extent = FVector2D(155,72);

	void Plan(const FFactoryShipment& Cargo, double End, FClaim& Claim) const;
	bool CanHold(FGuid Id, const FClaim& Claim) const;
	bool EarlierDeparture(uint64 Ticket, const FClaim& Claim) const;
	void Replace(FGuid Id, FClaim Next);
	void Grant(TMap<FGuid, FFactoryShipment>& Cargoes);
};
