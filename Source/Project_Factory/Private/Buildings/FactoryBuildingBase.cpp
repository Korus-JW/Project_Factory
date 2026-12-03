#include "Buildings/FactoryBuildingBase.h"
#include "Logging/FactoryLogComponent.h"
#include "Inventory/FactoryInventoryComponent.h"
#include "Production/FactoryProductionComponent.h"

#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Terrain/TerrainWorldSubsystem.h"
#include "Terrain/TerrainDataLibrary.h"
#include "Engine/StaticMesh.h"

bool AFactoryBuildingBase::GetRoadPort(bool bEntrance, FIntPoint AnchorGridCoordinate,
	int32 QuarterTurns, FIntPoint& OutRoadCell, int32& OutConnectionMask, int32 PortIndex) const
{
	OutRoadCell = FIntPoint::ZeroValue;
	OutConnectionMask = 0;
	const TArray<FBuildingRoadPort>& Configs = bEntrance ? EntrancePorts : ExitPorts;
	if (PortIndex < 0 || (Configs.IsEmpty() ? PortIndex != 0 : !Configs.IsValidIndex(PortIndex)))
	{
		return FactoryLog->ReportFailure(TEXT("GetRoadPort"), TEXT("Port index is out of range."),
			FString::Printf(TEXT("Entrance=%d Index=%d"), bEntrance, PortIndex));
	}
	const FBuildingRoadPort& Port = Configs.IsEmpty() ? (bEntrance ? EntrancePort : ExitPort) : Configs[PortIndex];
	FIntPoint Size = GetFootprintSize();
	FIntPoint Cell = Port.LocalCell;
	int32 Direction = static_cast<int32>(Port.OutwardDirection);
	const FName Operation = bEntrance ? TEXT("GetEntranceRoadPort") : TEXT("GetExitRoadPort");
	if (!Port.bEnabled)
	{
		return FactoryLog->ReportFailure(Operation, TEXT("Road port is disabled."), FString(), EFactoryLogLevel::Verbose);
	}
	if (Direction > 3 || Cell.X < 0 || Cell.Y < 0 || Cell.X >= Size.X || Cell.Y >= Size.Y)
	{
		return FactoryLog->ReportFailure(Operation, TEXT("Port is disabled or its local cell/direction is invalid."),
			FString::Printf(TEXT("Cell=%s Direction=%d Size=%s"), *Cell.ToString(), Direction, *Size.ToString()));
	}
	const FIntPoint Steps[] = { FIntPoint(0,1), FIntPoint(1,0), FIntPoint(0,-1), FIntPoint(-1,0) };
	const FIntPoint Outside = Cell + Steps[Direction];
	// 내부를 향하는 연결점은 허용하지 않는다.
	if (Outside.X >= 0 && Outside.Y >= 0 && Outside.X < Size.X && Outside.Y < Size.Y)
	{
		return FactoryLog->ReportFailure(Operation, TEXT("Port must face outside the building footprint."), Cell.ToString());
	}
	const int32 Turns = (QuarterTurns % 4 + 4) % 4;
	for (int32 I = 0; I < Turns; ++I)
	{
		// 양의 Yaw로 회전한 뒤 새 점유 사각형의 최소 좌표를 원점으로 맞춘다.
		Cell = FIntPoint(Size.Y - 1 - Cell.Y, Cell.X);
		Size = FIntPoint(Size.Y, Size.X);
		Direction = (Direction + 3) % 4;
	}
	const int64 X = int64(AnchorGridCoordinate.X) + Cell.X + Steps[Direction].X;
	const int64 Y = int64(AnchorGridCoordinate.Y) + Cell.Y + Steps[Direction].Y;
	if (X < MIN_int32 || X > MAX_int32 || Y < MIN_int32 || Y > MAX_int32)
	{
		return FactoryLog->ReportFailure(Operation, TEXT("Road port coordinate exceeds int32 range."), AnchorGridCoordinate.ToString());
	}
	FactoryLog->ClearFailure(Operation);
	OutRoadCell = FIntPoint(int32(X), int32(Y));
	OutConnectionMask = 1 << ((Direction + 2) % 4);
	return true;
}

bool AFactoryBuildingBase::GetRoadPorts(bool bEntrance, FIntPoint AnchorGridCoordinate, int32 QuarterTurns,
	TArray<FIntPoint>& OutRoadCells, TArray<int32>& OutConnectionMasks) const
{
	OutRoadCells.Reset();
	OutConnectionMasks.Reset();
	const TArray<FBuildingRoadPort>& Configs = bEntrance ? EntrancePorts : ExitPorts;
	const int32 Count = Configs.IsEmpty() ? 1 : Configs.Num();
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const FBuildingRoadPort& Config = Configs.IsEmpty() ? (bEntrance ? EntrancePort : ExitPort) : Configs[Index];
		if (!Config.bEnabled) continue;
		FIntPoint Cell;
		int32 Mask;
		if (!GetRoadPort(bEntrance, AnchorGridCoordinate, QuarterTurns, Cell, Mask, Index))
		{
			OutRoadCells.Reset();
			OutConnectionMasks.Reset();
			return false;
		}
		// 같은 연결점을 중복 설정한 경우 등록 전에 합친다.
		const int32 Existing = OutRoadCells.IndexOfByKey(Cell);
		if (Existing != INDEX_NONE) OutConnectionMasks[Existing] |= Mask;
		else { OutRoadCells.Add(Cell); OutConnectionMasks.Add(Mask); }
	}
	return true;
}

void AFactoryBuildingBase::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (UTerrainWorldSubsystem* Terrain = UTerrainWorldSubsystem::GetTerrainWorldSubsystem(this))
	{
		Terrain->UnregisterBuilding(this);
	}
	Super::EndPlay(EndPlayReason);
}

void AFactoryBuildingBase::Destroyed()
{
	// 에디터에서 제거되는 경우에도 점유를 정리한다. 중복 해제 호출은 안전하다.
	if (UTerrainWorldSubsystem* Terrain = UTerrainWorldSubsystem::GetTerrainWorldSubsystem(this))
	{
		Terrain->UnregisterBuilding(this);
	}
	Super::Destroyed();
}

AFactoryBuildingBase::AFactoryBuildingBase()
{
	PrimaryActorTick.bCanEverTick = false;
	FactoryLog = CreateDefaultSubobject<UFactoryLogComponent>(TEXT("FactoryLog"));
	Inventory = CreateDefaultSubobject<UFactoryInventoryComponent>(TEXT("Inventory"));
	Production = CreateDefaultSubobject<UFactoryProductionComponent>(TEXT("Production"));

	BuildingRoot = CreateDefaultSubobject<USceneComponent>(TEXT("BuildingRoot"));
	SetRootComponent(BuildingRoot);

	RotationRoot = CreateDefaultSubobject<USceneComponent>(TEXT("RotationRoot"));
	RotationRoot->SetupAttachment(BuildingRoot);

	BuildingMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("BuildingMesh"));
	BuildingMesh->SetupAttachment(RotationRoot);
	BuildingMesh->SetCollisionProfileName(TEXT("BlockAllDynamic"));
	BuildingMesh->SetGenerateOverlapEvents(false);

	AllowedTerrainTypes.Add(ETerrainType::Land);
}

FIntPoint AFactoryBuildingBase::GetFootprintSize() const
{
	return FIntPoint(FMath::Clamp(FootprintSize.X, 1, 1024), FMath::Clamp(FootprintSize.Y, 1, 1024));
}

FIntPoint AFactoryBuildingBase::GetRotatedFootprintSize(int32 QuarterTurns) const
{
	const FIntPoint Size = GetFootprintSize();
	return QuarterTurns % 2 != 0 ? FIntPoint(Size.Y, Size.X) : Size;
}

TArray<FIntPoint> AFactoryBuildingBase::GetFootprintCells(FIntPoint AnchorGridCoordinate, int32 QuarterTurns) const
{
	const FIntPoint Size = GetRotatedFootprintSize(QuarterTurns);
	TArray<FIntPoint> Cells;
	// 좌표 덧셈으로 인한 정수 오버플로를 방지한다.
	if (static_cast<int64>(AnchorGridCoordinate.X) + Size.X - 1 > MAX_int32
		|| static_cast<int64>(AnchorGridCoordinate.Y) + Size.Y - 1 > MAX_int32)
	{
		FactoryLog->ReportFailure(TEXT("GetFootprintCells"), TEXT("Footprint coordinates exceed int32 range."), AnchorGridCoordinate.ToString());
		return Cells;
	}
	FactoryLog->ClearFailure(TEXT("GetFootprintCells"));
	Cells.Reserve(Size.X * Size.Y);
	for (int32 Y = 0; Y < Size.Y; ++Y)
	{
		for (int32 X = 0; X < Size.X; ++X)
		{
			Cells.Emplace(AnchorGridCoordinate.X + X, AnchorGridCoordinate.Y + Y);
		}
	}
	return Cells;
}

bool AFactoryBuildingBase::CanPlaceOnTerrain(FIntPoint AnchorGridCoordinate, int32 QuarterTurns, EFactoryLogLevel FailureLevel) const
{
	const UTerrainWorldSubsystem* Terrain = UTerrainWorldSubsystem::GetTerrainWorldSubsystem(this);
	if (!Terrain) return false;
	const TArray<FIntPoint> Cells = GetFootprintCells(AnchorGridCoordinate, QuarterTurns);
	if (Cells.IsEmpty()) return false;
	bool bFoundRequiredResource = RequiredResourceType == ECellResourceType::None;
	for (const FIntPoint& Coordinate : Cells)
	{
		FGridCellData Cell;
		if (!Terrain->GetCellAtGridCoordinate(Coordinate, Cell))
		{
			return FactoryLog->ReportFailure(TEXT("CanPlaceOnTerrain"), TEXT("Footprint cell has not been generated."), Coordinate.ToString(), FailureLevel);
		}
		if (!IsTerrainAllowed(Cell.TerrainType))
		{
			return FactoryLog->ReportFailure(TEXT("CanPlaceOnTerrain"), TEXT("Terrain type is not allowed."), Coordinate.ToString(), FailureLevel);
		}
		if (Cell.ResourceType != ECellResourceType::None)
		{
			if (Cell.TerrainType != ETerrainType::Land || Cell.ResourceType != RequiredResourceType)
			{
				return FactoryLog->ReportFailure(TEXT("CanPlaceOnTerrain"), TEXT("Cell resource is incompatible with the building."), Coordinate.ToString(), FailureLevel);
			}
			bFoundRequiredResource = true;
		}
	}
	if (!bFoundRequiredResource)
	{
		return FactoryLog->ReportFailure(TEXT("CanPlaceOnTerrain"), TEXT("Required resource is missing from the footprint."), AnchorGridCoordinate.ToString(), FailureLevel);
	}
	// 전체 점유 영역 검사 이후이므로 기준 좌표와 회전된 로컬 좌표의 합은 int32 범위 안이다.
	const FIntPoint BaseSize = GetFootprintSize();
	const int32 Turns = (QuarterTurns % 4 + 4) % 4;
	for (const FFootprintTerrainRule& Rule : FootprintTerrainRules)
	{
		FIntPoint LocalCell = Rule.LocalCell;
		if (LocalCell.X < 0 || LocalCell.Y < 0 || LocalCell.X >= BaseSize.X || LocalCell.Y >= BaseSize.Y)
		{
			return FactoryLog->ReportFailure(TEXT("CanPlaceOnTerrain"), TEXT("Terrain rule cell is outside the unrotated footprint."),
				FString::Printf(TEXT("LocalCell=%s Size=%s"), *LocalCell.ToString(), *BaseSize.ToString()), EFactoryLogLevel::Warning);
		}
		FIntPoint Size = BaseSize;
		for (int32 I = 0; I < Turns; ++I)
		{
			LocalCell = FIntPoint(Size.Y - 1 - LocalCell.Y, LocalCell.X);
			Size = FIntPoint(Size.Y, Size.X);
		}
		const FIntPoint Coordinate = AnchorGridCoordinate + LocalCell;
		FGridCellData Cell;
		if (!Terrain->GetCellAtGridCoordinate(Coordinate, Cell) || Cell.TerrainType != Rule.RequiredTerrain)
		{
			return FactoryLog->ReportFailure(TEXT("CanPlaceOnTerrain"), TEXT("Footprint terrain rule is not satisfied."),
				FString::Printf(TEXT("LocalCell=%s GridCell=%s RequiredTerrain=%d QuarterTurns=%d"),
					*Rule.LocalCell.ToString(), *Coordinate.ToString(), static_cast<int32>(Rule.RequiredTerrain), QuarterTurns), FailureLevel);
		}
	}
	FactoryLog->ClearFailure(TEXT("CanPlaceOnTerrain"));
	return true;
}

void AFactoryBuildingBase::UpdateCanBuild(bool bInCanBuild)
{
	bCanBuild = bInCanBuild;
	OnCanBuildChanged(bCanBuild);
}

bool AFactoryBuildingBase::IsTerrainAllowed(ETerrainType TerrainType) const
{
	return AllowedTerrainTypes.Contains(TerrainType);
}

void AFactoryBuildingBase::SetPlacementPreview(bool bPreview)
{
	if (bPlacementPreview == bPreview)
	{
		return;
	}

	if (bPreview)
	{
		bCollisionEnabledBeforePreview = GetActorEnableCollision();
		SetActorEnableCollision(false);
	}
	else
	{
		SetActorEnableCollision(bCollisionEnabledBeforePreview);
	}

	UE_LOG(LogFactoryGame, Verbose, TEXT("Placement preview changed [Building=%s Preview=%d]"), *GetPathName(), bPreview);
	bPlacementPreview = bPreview;
	OnPlacementPreviewChanged(bPreview);
}

void AFactoryBuildingBase::RotateBuilding()
{
	SetRotationStep((RotationStep % 4 + 1) % 4);
}

void AFactoryBuildingBase::SetRotationStep(int32 NewRotationStep)
{
	RotationStep = ((NewRotationStep % 4) + 4) % 4;
	RefreshBuildingTransform();
}

void AFactoryBuildingBase::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);
	RefreshBuildingTransform();
}

void AFactoryBuildingBase::RefreshBuildingTransform()
{
	RotationStep = ((RotationStep % 4) + 4) % 4;
	const FIntPoint Size = GetRotatedFootprintSize(RotationStep);
	const double HalfCell = UTerrainDataLibrary::CellSize * 0.5;
	RotationRoot->SetRelativeLocation(FVector(Size.X * HalfCell, Size.Y * HalfCell, 0.0));
	RotationRoot->SetRelativeRotation(FRotator(0.0, RotationStep * 90.0, 0.0));

	// 기존 블루프린트에 저장된 이전 부모 연결도 새 회전 중심으로 연결한다.
	if (BuildingMesh->GetAttachParent() != RotationRoot)
	{
		BuildingMesh->AttachToComponent(RotationRoot, FAttachmentTransformRules::KeepRelativeTransform);
	}
	// 수동 배치에서는 BP에서 설정한 상대 위치를 생성 및 회전 시에도 그대로 유지한다.
	if (!bAutoCenterBuildingMesh)
	{
		return;
	}
	// 비어 있는 BuildingMesh 아래에 조립한 건물도 전체 외형으로 중심을 계산한다.
	// 월드 축 경계를 사용하면 회전에 따라 중심이 달라지므로 회전 루트의 로컬 공간에서 합친다.
	TArray<USceneComponent*> VisualComponents;
	BuildingMesh->GetChildrenComponents(true, VisualComponents);
	VisualComponents.Add(BuildingMesh);
	FBox VisualBounds(ForceInit);
	const FMatrix WorldToVisual = RotationRoot->GetComponentTransform().ToInverseMatrixWithScale();
	for (USceneComponent* Component : VisualComponents)
	{
		const UStaticMeshComponent* MeshComponent = Cast<UStaticMeshComponent>(Component);
		if (MeshComponent && MeshComponent->GetStaticMesh())
		{
			const FMatrix MeshToVisual = MeshComponent->GetComponentTransform().ToMatrixWithScale() * WorldToVisual;
			VisualBounds += MeshComponent->GetStaticMesh()->GetBoundingBox().TransformBy(MeshToVisual);
		}
	}
	if (VisualBounds.IsValid)
	{
		const FVector Center = VisualBounds.GetCenter();
		const FVector Delta(MeshCenterOffset.X - Center.X, MeshCenterOffset.Y - Center.Y, 0.0);
		if (!Delta.IsNearlyZero())
		{
			// 부모만 이동해 자식 메시 간 배치와 각 메시의 높이·회전·크기를 보존한다.
			BuildingMesh->SetRelativeLocation(BuildingMesh->GetRelativeLocation() + Delta);
			UE_LOG(LogFactoryGame, Verbose, TEXT("Building visuals centered [Building=%s Delta=%s]"), *GetPathName(), *Delta.ToString());
		}
	}
}

