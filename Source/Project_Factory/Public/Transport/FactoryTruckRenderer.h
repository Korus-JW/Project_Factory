#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "FactoryTruckRenderer.generated.h"

/** 월드의 모든 트럭을 메시와 색상별로 묶어서 표시한다. */
UCLASS()
class PROJECT_FACTORY_API AFactoryTruckRenderer : public AActor
{
	GENERATED_BODY()
public:
	AFactoryTruckRenderer();
	virtual void PostInitializeComponents() override;
	void UpdateTrucks(UStaticMesh* Mesh, const TArray<FTransform>& Poses);
private:
	TMap<FName, TArray<FTransform>> Offsets;
	TArray<FTransform> Scratch;
};
