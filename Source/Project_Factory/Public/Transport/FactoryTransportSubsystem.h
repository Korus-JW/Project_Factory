#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Transport/FactoryTransportRoute.h"
#include "FactoryTransportSubsystem.generated.h"

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnFactoryRoutesChanged, AFactoryBuildingBase*, SourceBuilding);

/** 직선 또는 원호 한 구간. 길이와 높이는 cm, 회전각은 라디안이다. */
struct FFactoryLaneSegment
{
	FVector Start;
	FVector Forward;
	double Radius = 0;
	double Angle = 0;
	double Rise = 0;
	double EndDistance = 0;
};

/** 한 번 출고한 화물이다. 출발 후에는 경로 수정과 독립적으로 이동한다. */
USTRUCT(BlueprintType)
struct PROJECT_FACTORY_API FFactoryShipment
{
	GENERATED_BODY()
	UPROPERTY(BlueprintReadOnly) FGuid ShipmentId;
	UPROPERTY(BlueprintReadOnly) FGuid RouteId;
	UPROPERTY(BlueprintReadOnly) TObjectPtr<AFactoryBuildingBase> SourceBuilding = nullptr;
	UPROPERTY(BlueprintReadOnly) TObjectPtr<AFactoryBuildingBase> DestinationBuilding = nullptr;
	UPROPERTY(BlueprintReadOnly) FName ItemId;
	UPROPERTY(BlueprintReadOnly) int32 Quantity = 0;
	UPROPERTY(BlueprintReadOnly) TArray<FIntPoint> Path;
	UPROPERTY(BlueprintReadOnly) float MoveSpeed = 0;
	UPROPERTY(BlueprintReadOnly) float Progress = 0;
	UPROPERTY(BlueprintReadOnly) bool bAwaitingReturn = false;
	FGuid ReservationId;
	// 정지 중에도 출발 당시 속도와 누적 거리(cm)를 유지한다.
	UPROPERTY(BlueprintReadOnly) double TraveledDistance = 0;
	UPROPERTY(BlueprintReadOnly) bool bPaused = false;
	// 이번 단계의 이동 한도 안에서 전진하고 끝에 도달했는지 반환한다.
	bool Advance(double DeltaSeconds, double TotalDistance, double AvailableDistance);
	// 출발 당시 도로 높이와 입출구 위치를 보존한다.
	TArray<FFactoryLaneSegment> LaneSegments;
	void BuildLanePath(TConstArrayView<FVector> Points, FVector EntryDirection, FVector ExitDirection);
	double GetLaneLength() const { return LaneSegments.IsEmpty() ? 0.0 : LaneSegments.Last().EndDistance; }
	/** 출발 시 저장한 셀과 입출구만으로 현재 우측 차선의 위치와 접선을 구한다. */
	FTransform GetLaneTransform() const;
	FTransform GetLaneTransformAt(double Distance) const;
	/** 수동 정지와 구분되는 도로 진입 대기 상태다. */
	UPROPERTY(BlueprintReadOnly) bool bWaitingForTraffic = false;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnFactoryShipmentStarted, const FFactoryShipment&, Shipment);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnFactoryShipmentFinished, const FFactoryShipment&, Shipment, bool, bDelivered);

/** 현재 월드의 운송 연결과 건물에서 출발 요청한 화물을 관리한다. */
UCLASS(BlueprintType)
class PROJECT_FACTORY_API UFactoryTransportSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()
public:
	/** 월드 전체 트럭에 적용할 메시다. 비우면 기본 도형을 사용한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	void SetTruckMesh(UStaticMesh* Mesh);
	/** 개별 화물을 정지하거나 재개한다. 입고 예약은 그대로 유지한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	bool SetShipmentPaused(FGuid ShipmentId, bool bPaused);
	/** 운송을 취소하고 입고 예약을 해제한 후 출발지로 반환한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	bool CancelShipment(FGuid ShipmentId);
	/** 현재 월드의 트럭 성능으로 선택한 경로에 화물 한 건을 발송한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	bool TryDispatchShipment(FGuid RouteId, FFactoryShipment& OutShipment, FText& OutFailureReason);

	UFUNCTION(BlueprintPure, Category = "Factory|Transport")
	int32 GetTruckCapacity() const { return TruckCapacity; }

	/** 현재 트럭 이동 속도이며 단위는 cm/s다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Transport")
	float GetTruckSpeed() const { return TruckSpeed; }

	/** 연구 효과를 포함한 최종 적재량과 속도를 설정한다. 이후 출발하는 화물부터 적용한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	bool SetTruckStats(int32 NewCapacity, float NewSpeed);

	UFUNCTION(BlueprintPure, Category = "Factory|Transport")
	TArray<FFactoryShipment> GetActiveShipments() const;

	/** 트럭 표시용 위치와 방향을 반환한다. 종료된 화물은 false다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Transport")
	bool GetShipmentTransform(FGuid ShipmentId, FTransform& OutTransform) const;

	UPROPERTY(BlueprintAssignable, Category = "Factory|Transport")
	FOnFactoryShipmentStarted OnShipmentStarted;
	UPROPERTY(BlueprintAssignable, Category = "Factory|Transport")
	FOnFactoryShipmentFinished OnShipmentFinished;

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	UPROPERTY(BlueprintAssignable, Category = "Factory|Transport")
	FOnFactoryRoutesChanged OnRoutesChanged;

	UFUNCTION(BlueprintPure, Category = "Factory|Transport", meta = (WorldContext = "WorldContextObject"))
	static UFactoryTransportSubsystem* GetFactoryTransportSubsystem(const UObject* WorldContextObject);

	/** 성공 시에만 ID를 발급한다. 동일 출발·품목·목적지 중복은 거부한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	bool TryRegisterRoute(AFactoryBuildingBase* SourceBuilding, FName ItemId, AFactoryBuildingBase* DestinationBuilding,
		FFactoryTransportRoute& OutRoute, FText& OutFailureReason);

	/** 출발 건물과 ID는 유지하며 품목·목적지를 수정한다. 실패하면 기존 연결을 유지한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	bool TryUpdateRoute(FGuid RouteId, FName ItemId, AFactoryBuildingBase* DestinationBuilding,
		FFactoryTransportRoute& OutRoute, FText& OutFailureReason);

	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	bool RemoveRoute(FGuid RouteId, FText& OutFailureReason);

	/** 상태를 재검사한 뒤 복사본을 반환한다. UI가 수정해도 원본에는 영향을 주지 않는다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	TArray<FFactoryTransportRoute> GetRoutesForSource(AFactoryBuildingBase* SourceBuilding);

	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	bool GetRoute(FGuid RouteId, FFactoryTransportRoute& OutRoute);

	/** 출구 앞부터 입구 앞까지의 최단 도로 셀 경로다. Ready일 때만 반환한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	bool GetRoutePath(FGuid RouteId, TArray<FIntPoint>& OutRoadCells);

	UFUNCTION(BlueprintCallable, Category = "Factory|Transport")
	void RefreshRoutes();

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
private:
	TSharedPtr<class FFactoryRoadTraffic> Traffic;
	UPROPERTY(Transient) TObjectPtr<UStaticMesh> TruckMesh;
	UPROPERTY(Transient) TObjectPtr<class AFactoryTruckRenderer> TruckRenderer;
	TArray<FTransform> TruckPoses;
	void RefreshTruckPoses();
	bool bRendererSpawnFailed = false;
	void PrepareTravelPoints(FFactoryShipment& Cargo);
	int32 TruckCapacity = 10;
	float TruckSpeed = 500.0f;
	UPROPERTY(Transient) TMap<FGuid, FFactoryShipment> Shipments;
	bool bProcessingShipment = false;
	void FinishShipment(FFactoryShipment Shipment, bool bCancelled = false);
	UPROPERTY(Transient) TMap<FGuid, FFactoryTransportRoute> Routes;
	TMap<FGuid, TArray<FIntPoint>> Paths;
	FTimerHandle RefreshTimer;
	bool bRefreshing = false;
	EFactoryTransportRouteStatus Evaluate(const FFactoryTransportRoute& Route, TConstArrayView<FIntPoint>& OutPath, FText& OutReason) const;
	bool ValidateRequest(const FFactoryTransportRoute& Route, FGuid IgnoredId, TArray<FIntPoint>& OutPath, FText& OutReason) const;
	bool Reject(const TCHAR* Operation, const FFactoryTransportRoute& Route, const FText& Reason) const;
};
