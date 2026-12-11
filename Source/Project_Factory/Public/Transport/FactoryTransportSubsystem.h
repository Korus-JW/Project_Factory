#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Transport/FactoryTransportRoute.h"
#include "FactoryTransportSubsystem.generated.h"

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnFactoryRoutesChanged, AFactoryBuildingBase*, SourceBuilding);

/** 현재 월드의 운송 연결 원본과 도로 경로를 관리한다. 영구 저장과 화물 이동은 담당하지 않는다. */
UCLASS(BlueprintType)
class PROJECT_FACTORY_API UFactoryTransportSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()
public:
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
	UPROPERTY(Transient) TMap<FGuid, FFactoryTransportRoute> Routes;
	TMap<FGuid, TArray<FIntPoint>> Paths;
	FTimerHandle RefreshTimer;
	bool bRefreshing = false;
	EFactoryTransportRouteStatus Evaluate(const FFactoryTransportRoute& Route, TArray<FIntPoint>& OutPath, FText& OutReason) const;
	bool ValidateRequest(const FFactoryTransportRoute& Route, FGuid IgnoredId, TArray<FIntPoint>& OutPath, FText& OutReason) const;
	bool Reject(const TCHAR* Operation, const FFactoryTransportRoute& Route, const FText& Reason) const;
};
