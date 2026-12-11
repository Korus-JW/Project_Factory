#pragma once

#include "CoreMinimal.h"
#include "FactoryGameLog.h"
#include "GameFramework/Actor.h"
#include "Terrain/TerrainChunkData.h"
#include "FactoryBuildingBase.generated.h"

class USceneComponent;
class UStaticMeshComponent;
class UFactoryInventoryComponent;
class UFactoryProductionComponent;
class UFactoryLogComponent;

/** 회전 전 점유 영역의 한 셀에 요구하는 지형이다. */
USTRUCT(BlueprintType)
struct PROJECT_FACTORY_API FFootprintTerrainRule
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Terrain")
	FIntPoint LocalCell = FIntPoint::ZeroValue;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Terrain")
	ETerrainType RequiredTerrain = ETerrainType::Land;
};

UENUM(BlueprintType)
enum class EBuildingPortDirection : uint8
{
	North UMETA(DisplayName = "North (+Y)"),
	East UMETA(DisplayName = "East (+X)"),
	South UMETA(DisplayName = "South (-Y)"),
	West UMETA(DisplayName = "West (-X)")
};

/** 회전 전 점유 영역 내부의 셀과 건물 바깥을 향하는 방향이다. */
USTRUCT(BlueprintType)
struct FBuildingRoadPort
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite) bool bEnabled = false;
	UPROPERTY(EditAnywhere, BlueprintReadWrite) FIntPoint LocalCell = FIntPoint::ZeroValue;
	UPROPERTY(EditAnywhere, BlueprintReadWrite) EBuildingPortDirection OutwardDirection = EBuildingPortDirection::South;
};

/** 건물의 외형과 공통 정보를 제공한다. 생성 위치와 셀 점유는 배치 시스템에서 관리한다. */
UCLASS(Blueprintable)
class PROJECT_FACTORY_API AFactoryBuildingBase : public AActor
{
	GENERATED_BODY()

public:
	AFactoryBuildingBase();

	/** 블루프린트에서 공통 로그와 반복 실패 기록을 사용한다. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Factory|Building|Components")
	TObjectPtr<UFactoryLogComponent> FactoryLog;

	/** 건물마다 독립된 입력 재료와 출력 상품을 보관한다. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Factory|Building|Components")
	TObjectPtr<UFactoryInventoryComponent> Inventory;

	/** 제작법에 따라 재료를 소비하고 상품을 생산한다. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Factory|Building|Components")
	TObjectPtr<UFactoryProductionComponent> Production;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building|Road")
	FBuildingRoadPort EntrancePort;
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building|Road")
	FBuildingRoadPort ExitPort;

	/** 배열이 비어 있으면 기존 EntrancePort를 사용한다. 원소별로 활성화 여부를 설정한다. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building|Road")
	TArray<FBuildingRoadPort> EntrancePorts;
	/** 배열이 비어 있으면 기존 ExitPort를 사용한다. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building|Road")
	TArray<FBuildingRoadPort> ExitPorts;

	/** 입구 또는 출구 앞 도로 셀과 도로에서 건물을 향하는 비트를 계산한다. 잘못된 경계 설정은 실패한다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Building|Road")
	bool GetRoadPort(bool bEntrance, FIntPoint AnchorGridCoordinate, int32 QuarterTurns,
		FIntPoint& OutRoadCell, int32& OutConnectionMask, int32 PortIndex = 0) const;

	/** 활성 연결점을 모두 반환한다. 잘못된 설정이 있으면 빈 배열과 false를 반환한다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Building|Road")
	bool GetRoadPorts(bool bEntrance, FIntPoint AnchorGridCoordinate, int32 QuarterTurns,
		TArray<FIntPoint>& OutRoadCells, TArray<int32>& OutConnectionMasks) const;

	/** 각 축을 1~1024로 보정한 기본 점유 크기다. 한 셀은 500cm다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Building")
	FIntPoint GetFootprintSize() const;

	/** 90도 회전 횟수가 홀수이면 가로와 세로 크기를 교환한다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Building|Placement")
	FIntPoint GetRotatedFootprintSize(int32 QuarterTurns = 0) const;

	/** 기준 좌표는 회전 후 점유 사각형의 최소 X/Y 셀이다. +X/+Y 방향의 모든 셀을 반환한다.
	 * 액터의 회전이나 위치는 바꾸지 않으며 실제 점유 등록도 수행하지 않는다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Building|Placement")
	TArray<FIntPoint> GetFootprintCells(FIntPoint AnchorGridCoordinate, int32 QuarterTurns = 0) const;

	/** 모든 점유 예정 셀이 생성된 지역에 있고 허용된 지형인지 검사한다.
	 * 자원 조건도 검사한다. 다른 건물의 점유와 비용은 별도 배치 시스템에서 검사한다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Building|Placement")
	bool CanPlaceOnTerrain(FIntPoint AnchorGridCoordinate, int32 QuarterTurns = 0, EFactoryLogLevel FailureLevel = EFactoryLogLevel::Verbose) const;

	/*건설 가능 여부를 업데이트 한다.*/
	UFUNCTION(BlueprintCallable, Category = "Factory|Building|Preview")
	void UpdateCanBuild(bool bInCanBuild);

	/** 단일 셀의 지형 조건만 검사한다. 자원, 점유, 비용 검사는 포함하지 않는다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Building")
	bool IsTerrainAllowed(ETerrainType TerrainType) const;

	/** 미리보기 중에는 액터 충돌을 끄고, 종료 시 진입 전 충돌 설정을 복원한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Building|Preview")
	void SetPlacementPreview(bool bPreview);

	UFUNCTION(BlueprintPure, Category = "Factory|Building|Preview")
	bool IsPlacementPreview() const { return bPlacementPreview; }

	UFUNCTION(BlueprintCallable, Category = "Factory|Building")
	void RotateBuilding();

	/** 실제 배치 액터에 미리보기의 회전 단계를 전달할 때도 사용한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Building")
	void SetRotationStep(int32 NewRotationStep);

	/** 메시의 수평 중심과 회전 후 점유 영역을 맞춘다. 메시 교체 후에도 호출할 수 있다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Building")
	void RefreshBuildingTransform();

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Factory|Building|Components")
	TObjectPtr<USceneComponent> BuildingRoot;

	/** 점유 영역의 중심에 위치하며 건물의 수평 회전을 담당한다. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Factory|Building|Components")
	TObjectPtr<USceneComponent> RotationRoot;

	/** 기존 건물의 중심 정렬을 유지한다. 비활성화한 건물만 BP의 상대 위치를 그대로 사용한다. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building")
	bool bAutoCenterBuildingMesh = true;

	/** 자동 중심 정렬 후 추가할 수평 보정값이다. 메시 높이는 기존 상대 Z를 유지한다. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building", meta = (EditCondition = "bAutoCenterBuildingMesh"))
	FVector2D MeshCenterOffset = FVector2D::ZeroVector;

	/** 자식 블루프린트에서 메시와 상대 위치를 설정한다. 루트는 격자 기준점으로 유지한다. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Factory|Building|Components")
	TObjectPtr<UStaticMeshComponent> BuildingMesh;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building")
	FName BuildingId = NAME_None;

	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category = "Factory|Building")
	FText BuildingName;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building")
	FIntPoint FootprintSize = FIntPoint(1, 1);

	/** 일반 건물은 땅만 허용한다. 항구 등은 자식 클래스에서 조건을 확장할 수 있다. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building")
	TArray<ETerrainType> AllowedTerrainTypes;

	/** 전체 허용 지형에 추가할 셀별 조건이다. 빈 배열이면 기존 검사만 적용한다.
	 * LocalCell은 회전 전 최소 X/Y 기준이며 회전 시 입구·출구와 같은 방식으로 이동한다. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building|Placement")
	TArray<FFootprintTerrainRule> FootprintTerrainRules;

	/** 일반 건물은 None, 벌목장은 Wood, 채석장은 Stone으로 설정한다.
	 * 자원 건물은 일치하는 자원이 최소 한 칸 필요하며 빈 땅은 함께 점유할 수 있다. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building|Placement")
	ECellResourceType RequiredResourceType = ECellResourceType::None;

	UPROPERTY(BlueprintReadOnly, Category = "Factory|Building")
	bool bCanBuild = false;

	/*건물의 회전 횟수 (0~3)*/
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Factory|Building")
	int32 RotationStep = 0;

	/*건설 비용*/
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Factory|Building")
	int32 BuildCost = 0;

protected:
	virtual void OnConstruction(const FTransform& Transform) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Destroyed() override;

	/** 자식 블루프린트에서 미리보기 재질 적용과 원래 재질 복원을 구현한다. */
	UFUNCTION(BlueprintImplementableEvent, Category = "Factory|Building|Preview")
	void OnPlacementPreviewChanged(bool bPreview);

	/** 자식 블루프린트에서 건설 가능 여부에 따라 미리보기 재질을 변경한다. */
	UFUNCTION(BlueprintImplementableEvent, Category = "Factory|Building|Preview")
	void OnCanBuildChanged(bool bChangedCanBuild);


private:
	friend class UFactoryTransportSubsystem;

	/** 이 건물이 출발지인 등록 경로 ID다. 운송 관리 시스템만 변경하며 상태가 무효여도 등록 중이면 유지한다. */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Transient, Category = "Factory|Building|Transport", meta = (AllowPrivateAccess = "true"))
	TArray<FGuid> TransportSourceRouteIds;

	/** 이 건물이 목적지인 등록 경로 ID다. 운송 관리 시스템만 변경하며 상태가 무효여도 등록 중이면 유지한다. */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Transient, Category = "Factory|Building|Transport", meta = (AllowPrivateAccess = "true"))
	TArray<FGuid> TransportDestinationRouteIds;
public:
	/** 현재 등록된 출발 경로 ID의 복사본을 반환한다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Building|Transport")
	TArray<FGuid> GetTransportSourceRouteIds() const { return TransportSourceRouteIds; }

	/** 현재 등록된 도착 경로 ID의 복사본을 반환한다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Building|Transport")
	TArray<FGuid> GetTransportDestinationRouteIds() const { return TransportDestinationRouteIds; }

private:
	UPROPERTY(Transient)
	bool bPlacementPreview = false;

	bool bCollisionEnabledBeforePreview = true;
};
