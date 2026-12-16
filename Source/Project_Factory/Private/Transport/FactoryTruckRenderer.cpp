#include "Transport/FactoryTruckRenderer.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "UObject/ConstructorHelpers.h"
#include "FactoryGameLog.h"

AFactoryTruckRenderer::AFactoryTruckRenderer()
{
	PrimaryActorTick.bCanEverTick = false;
	SetRootComponent(CreateDefaultSubobject<USceneComponent>(TEXT("TruckRoot")));
	SetActorEnableCollision(false);
	static ConstructorHelpers::FObjectFinder<UStaticMesh> Box(TEXT("/Engine/BasicShapes/Cube.Cube"));
	static ConstructorHelpers::FObjectFinder<UStaticMesh> Wheel(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	auto Batch = [this](FName Name, UStaticMesh* Shape)
	{
		auto* Mesh = CreateDefaultSubobject<UInstancedStaticMeshComponent>(Name);
		Mesh->SetupAttachment(RootComponent);
		Mesh->SetMobility(EComponentMobility::Movable);
		Mesh->SetStaticMesh(Shape);
		Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Mesh->SetCanEverAffectNavigation(false);
		Mesh->ComponentTags.Add(Name);
	};
	Batch(TEXT("CustomTruck"), nullptr);
	for (FName Paint : TArray<FName>{ TEXT("Dark"), TEXT("Ivory"), TEXT("Orange"), TEXT("Glass") })
		Batch(Paint, Box.Object);
	Batch(TEXT("Wheels"), Wheel.Object);
	auto Part = [this](FVector Center, FVector Size, FName Paint, bool bWheel = false)
	{
		Offsets.FindOrAdd(Paint).Emplace(FRotator(0, 0, bWheel ? 90 : 0), Center, Size / 100.0);
	};
	Part({0,0,39}, {300,124,25}, TEXT("Dark"));
	Part({-51,0,105}, {192,131,116}, TEXT("Ivory"));
	Part({99,0,83}, {90,130,81}, TEXT("Orange"));
	Part({98,0,116}, {95,132,39}, TEXT("Glass"));
	Part({98,0,140}, {98,135,10}, TEXT("Orange"));
	Part({149,0,43}, {12,136,15}, TEXT("Dark"));
	for (int32 Side : {-1, 1})
	{
		Part({145,Side*45.0,70}, {6,23,14}, TEXT("Ivory"));
		for (int32 Axle : {-105, -48, 98})
			Part({double(Axle),Side*62.0,25}, {50,50,19}, TEXT("Wheels"), true);
	}
}

void AFactoryTruckRenderer::PostInitializeComponents()
{
	Super::PostInitializeComponents();
	TMap<FName, UMaterialInstanceDynamic*> Paints;
	TInlineComponentArray<UStaticMeshComponent*> Parts(this);
	for (auto* Part : Parts)
	{
		if (Part->ComponentTags.IsEmpty()) continue;
		const FName Group = Part->ComponentTags[0];
		if (Group == TEXT("CustomTruck")) continue;
		const FName Paint = Group == TEXT("Wheels") ? FName(TEXT("Dark")) : Group;
		auto*& Material = Paints.FindOrAdd(Paint);
		if (!Material)
		{
			Material = Part->CreateDynamicMaterialInstance(0);
			if (!Material)
			{
				UE_LOG(LogFactoryGame, Warning, TEXT("Truck paint unavailable [Part=%s]"), *Part->GetName());
				continue;
			}
			const FLinearColor Color = Paint == TEXT("Orange") ? FLinearColor(1.f,.23f,.025f)
				: Paint == TEXT("Glass") ? FLinearColor(.025f,.14f,.23f)
				: Paint == TEXT("Dark") ? FLinearColor(.025f,.035f,.045f) : FLinearColor(.86f,.84f,.72f);
			Material->SetVectorParameterValue(TEXT("Color"), Color);
		}
		Part->SetMaterial(0, Material);
	}
}

void AFactoryTruckRenderer::UpdateTrucks(UStaticMesh* Mesh, const TArray<FTransform>& Poses)
{
	TInlineComponentArray<UInstancedStaticMeshComponent*> Groups(this);
	for (auto* Group : Groups)
	{
		if (Group->ComponentTags.IsEmpty()) continue;
		const FName Key = Group->ComponentTags[0];
		const bool bCustom = Key == TEXT("CustomTruck");
		if (bCustom && Group->GetStaticMesh() != Mesh) Group->SetStaticMesh(Mesh);
		if (Poses.IsEmpty() || bCustom != (Mesh != nullptr))
		{
			if (Group->GetInstanceCount()) Group->ClearInstances();
			continue;
		}
		if (!bCustom)
		{
			const auto& Parts = Offsets.FindChecked(Key);
			Scratch.Reset(Poses.Num() * Parts.Num());
			for (const auto& Pose : Poses)
				for (const auto& Part : Parts) Scratch.Add(Part * Pose);
		}
		// 인덱스는 한 프레임 안에서만 유효하다. 뒤에서만 줄이고 생존한 화물의 위치를 일괄 덮어쓴다.
		const auto& Transforms = bCustom ? Poses : Scratch;
		const int32 Count = Transforms.Num();
		const int32 Old = Group->GetInstanceCount();
		if (Old > Count)
		{
			TArray<int32> Removed;
			for (int32 I = Old - 1; I >= Count; --I) Removed.Add(I);
			Group->RemoveInstances(Removed, true);
		}
		if (Old < Count)
		{
			TArray<FTransform> Added(Transforms.GetData() + Old, Count - Old);
			Group->AddInstances(Added, false, true, false);
		}
		if (Old) Group->BatchUpdateInstancesTransforms(0, Transforms, true, true, true);
	}
}
