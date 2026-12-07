#pragma once

#include "CoreMinimal.h"
#include "FactoryTransportRoute.generated.h"

class AFactoryBuildingBase;

/** 운송 연결의 경로 준비 상태다. 실제 차량의 운행 상태와는 구분한다. */
UENUM(BlueprintType)
enum class EFactoryTransportRouteStatus : uint8
{
	Unregistered UMETA(DisplayName = "Unregistered"),
	PendingPath UMETA(DisplayName = "Pending Path"),
	Ready UMETA(DisplayName = "Ready"),
	NoPath UMETA(DisplayName = "No Path"),
	InvalidEndpoint UMETA(DisplayName = "Invalid Endpoint")
};

/**
 * 하나의 출발 건물에서 하나의 품목을 하나의 목적지로 보내는 운송 연결이다.
 * 같은 품목의 연결도 목적지별로 독립된 RouteId를 갖는다.
 * 현재 월드에서 사용하는 데이터이며, 저장 파일용 건물 식별자는 별도로 설계한다.
 */
USTRUCT(BlueprintType)
struct PROJECT_FACTORY_API FFactoryTransportRoute
{
	GENERATED_BODY()

	/** 등록 시스템이 유효성 검사 후 한 번만 생성한다. 기본값은 유효하지 않은 GUID다. 경로 재탐색 시 유지한다. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Factory|Transport")
	FGuid RouteId;

	/** 운송을 시작할 실제 건물 인스턴스다. 사용 전에 IsValid로 검사한다. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Factory|Transport")
	TObjectPtr<AFactoryBuildingBase> SourceBuilding = nullptr;

	/** 기존 품목 데이터와 재고 시스템에서 사용하는 품목 ID다. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Factory|Transport")
	FName ItemId = NAME_None;

	/** 품목을 받을 실제 건물 인스턴스다. 철거 후에는 유효하지 않을 수 있다. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Factory|Transport")
	TObjectPtr<AFactoryBuildingBase> DestinationBuilding = nullptr;

	/** 등록 전에는 Unregistered, 등록 후 길찾기를 기다리는 동안에는 PendingPath를 사용한다. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Factory|Transport")
	EFactoryTransportRouteStatus Status = EFactoryTransportRouteStatus::Unregistered;
};
